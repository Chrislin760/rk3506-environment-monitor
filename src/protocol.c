/* project/src/protocol.c —— 协议层对外实现
 * 第一步：生命周期 + 内部收线程 + 最小可用的 proto_send
 * 第二步补：应答登记、统计量
 * 第三步补：AA 55 应答帧解析、超时重传、断线完善
 * 第四步补：下行指令执行后回 AA 55 应答帧 + 写锁（计划书 2.1(二)4 / 表 2-1） */


#define _DEFAULT_SOURCE		/* usleep / nanosleep */


#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>


#include "protocol.h"
#include "frame.h"
#include "log.h"
#include "rx_path.h"
#include "uart.h"


#define READ_TIMEOUT_MS			100		/* 线程阻塞读上限，决定 deinit 的最长等待 */
#define RECONNECT_DELAY_MS		1000	/* 协议要求：断线 1s 内恢复 */
#define RECONNECT_STEP_MS		100		/* 分片等待，便于及时响应停止 */
#define DEFAULT_ACK_TIMEOUT_MS	300		/* 待 LoRa 实测 */
#define DEFAULT_RETRY_MAX		3
#define DEV_PATH_MAX			64
#define ACK_PAUSE_MS			5000	/* 重传用尽后的静默期：只停重传，不停上报 */


typedef struct {
	char			dev[DEV_PATH_MAX];	/*串口设备路径*/
	int				baud;				/*波特率*/
	uint16_t		ack_timeout_ms;		/*ACK应答超时时间，单位ms*/
	uint8_t			retry_max;			/*发送失败最大重传次数*/

	int				fd;					/*串口文件描述符*/
	volatile int	running;			/* 跨线程停止标志，必须 volatile */
	int				inited;				/*上下文是否已经初始化完成标志*/
	uint32_t		seq;				/* 生命信号，每发一帧 +1 */
	proto_down_cb_t cb;					/*下行数据回调函数，收到数据后触发*/

	pthread_t		tid;				/*接收/处理线程id*/

	/* ---- 第二步：应答登记与重传 ---- */
	int				ack_waiting;			/* 1 = 正在等某帧的应答 */
	uint32_t		ack_seq;				/* 在等的那一帧的 seq */
	uint8_t			ack_retry;				/* 已重传次数 */
	uint64_t		ack_deadline_ms;		/* 超过此空前时刻就重传 */
	uint64_t		pause_until_ms;			/* 静默期截止时刻 */
	size_t			ack_frame_len;			/* 缓存帧长度（0 = 无） */
	uint8_t			ack_frame[UP_FRAME_LEN];/* 原样缓存：重传必须逐字节相同 */

	/* 统计量：验收报告要用 */
	uint32_t		ack_ok_cnt;				/* 收到成功应答 */
	uint32_t		ack_fail_cnt;			/* 收到失败应答 */
	uint32_t		ack_timeout_cnt;		/* 重传用尽仍无应答 */
	uint32_t		ack_stale_cnt;			/* 收到无主的应答 */
	uint32_t		ack_paused_cnt;			/* 静默期内发出的帧（不等应答） */
	uint32_t		resend_cnt;				/* 累计重传次数 */

	pthread_mutex_t lock;				/* 只保护 fd 的关闭/重开与 seq 递增 */
	pthread_mutex_t wlock;				/* 只保护 uart_write：三个写点必须串行，
										 * 否则 48 字节上报帧会与 8 字节应答帧交错 */
} proto_ctx_t;

static proto_ctx_t s_proto;


static void sleep_ms(int ms)
{
	struct timespec ts;


	ts.tv_sec	= ms / 1000;
	ts.tv_nsec	= (long)(ms % 1000) * 1000000L;
	nanosleep(&ts, NULL);
}

/* 单调时钟，单位毫秒。不能用 gettimeofday：系统时间被校时（很常见）
 * 会导致 deadline 判断错乱，CLOCK_MONOTONIC 只走不回头。 */
static uint64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* 应答回调：由 rx_path 在收线程里调用，进来时没有持锁 */
static void proto_on_ack(uint8_t ident, int ok)
{
	int		 matched = 0;
	uint32_t seq	 = 0;

	pthread_mutex_lock(&s_proto.lock);
	if (s_proto.ack_waiting && ident == (uint8_t)MSG_STATUS) {
		matched = 1;
		seq		= s_proto.ack_seq;
		s_proto.ack_waiting = 0;
		if (ok)
			++s_proto.ack_ok_cnt;
		else
			++s_proto.ack_fail_cnt;
	} else {
		++s_proto.ack_stale_cnt;
	}
	pthread_mutex_unlock(&s_proto.lock);

	if (!matched)
		LOGD("收到无主应答 ident=0x%02X ok=%d（可能重复应答）",
			 (unsigned)ident, ok);
	else if (ok)
		LOGD("应答成功 seq=%u", (unsigned)seq);
	else
		LOGW("对方回失败应答 seq=%u，不重传", (unsigned)seq);
}

/* 应答超时检查：由收线程每轮调用一次（无数据时也要调） */
static void proto_check_ack(void)
{
	uint8_t	 frame[UP_FRAME_LEN];
	size_t	 flen = 0;
	uint64_t now;
	uint32_t seq;
	uint8_t	 retry;
	int		 fd;

	pthread_mutex_lock(&s_proto.lock);

	if (!s_proto.ack_waiting) {
		pthread_mutex_unlock(&s_proto.lock);
		return;
	}

	now = now_ms();
	if (now < s_proto.ack_deadline_ms) {
		pthread_mutex_unlock(&s_proto.lock);
		return;
	}

	fd = s_proto.fd;
	if (fd < 0) {						/* 断线中：不消耗重传次数，等重连 */
		pthread_mutex_unlock(&s_proto.lock);
		return;
	}

	if (s_proto.ack_retry < s_proto.retry_max) {
		/* 还有额度：原样重发缓存帧，seq 保持不变 */
		++s_proto.ack_retry;
		retry = s_proto.ack_retry;
		seq	  = s_proto.ack_seq;
		flen  = s_proto.ack_frame_len;
		memcpy(frame, s_proto.ack_frame, flen);
		++s_proto.resend_cnt;
		s_proto.ack_deadline_ms = now + s_proto.ack_timeout_ms;
		pthread_mutex_unlock(&s_proto.lock);

		pthread_mutex_lock(&s_proto.wlock);
		if (uart_write(fd, frame, flen) == (int)flen)
			LOGW("重传第 %u/%u 次 seq=%u", (unsigned)retry,
				 (unsigned)s_proto.retry_max, (unsigned)seq);
		else
			LOGE("重传写入失败 seq=%u", (unsigned)seq);
		pthread_mutex_unlock(&s_proto.wlock);
		return;
	}

	/* 额度用尽：放弃这一帧，进入静默期 */
	s_proto.ack_waiting		= 0;
	s_proto.ack_frame_len	= 0;
	++s_proto.ack_timeout_cnt;
	s_proto.pause_until_ms	= now + ACK_PAUSE_MS;
	seq = s_proto.ack_seq;
	pthread_mutex_unlock(&s_proto.lock);

	LOGE("应答超时：seq=%u 重传 %u 次仍无回应，暂停重传 %dms（上报照常）",
		 (unsigned)seq, (unsigned)s_proto.retry_max, ACK_PAUSE_MS);
}


/* 等待 1s 后重开串口；分片 sleep 以便 deinit 能尽快返回 */
static void proto_reconnect(void)
{
	int waited = 0;

	while (s_proto.running && waited < RECONNECT_DELAY_MS) {
		sleep_ms(RECONNECT_STEP_MS);
		waited += RECONNECT_STEP_MS;
	}
	if (!s_proto.running)
		return;

	pthread_mutex_lock(&s_proto.lock);
	s_proto.fd = uart_open(s_proto.dev, s_proto.baud);
	pthread_mutex_unlock(&s_proto.lock);

	if(s_proto.fd >= 0) {
		rx_path_reset();		/* 断线期间的残帧全部作废 */
		LOGI("串口重连成功 %s", s_proto.dev);
	}else {
		LOGW("串口重连失败，1s 后重试");
	}
}

/* 派发包装：先把指令交给业务，执行完再回 AA 55 应答帧。
 * 计划书 2.1(二)4「控制指令执行完成后回复应答帧」、
 * 表 2-1 下行行「CRC8，执行后应答」——就是这个函数在兑现。
 * 结果位默认回成功：背光/蜂鸣器/校时这类寄存器操作没有可观测的失败面；
 * 将来若某条指令可能失败，再对外开 proto_reply_ack(func, ok)。 */
static void proto_dispatch(uint8_t func, const uint8_t *data, size_t len)
{
	uint8_t ack[ACK_LEN_11];
	size_t	alen;
	int		fd;

	/* 1. 业务先跑完，才谈得上"执行结果"。回调里绝不能持任何锁 */
	if (s_proto.cb != NULL)
		s_proto.cb(func, data, len);

	/* 2. 组应答帧。功能码不认识时返回 0，此时不回应答（协议未定义） */
	alen = frame_build_ack(func, 1, ack);
	if (alen == 0)
		return;

	/* 收线程独占写 fd，这里取快照无需持 lock */
	fd = s_proto.fd;
	if (fd < 0)
		return;

	pthread_mutex_lock(&s_proto.wlock);
	if (uart_write(fd, ack, alen) != (int)alen)
		LOGW("回应答失败 func=0x%02X", (unsigned)func);
	pthread_mutex_unlock(&s_proto.wlock);
}

static void *proto_thread(void *arg)
{
	uint8_t buf[128];

	(void)arg;

	while (s_proto.running) {
		int fd = s_proto.fd;		/* 快照：读操作不放锁内，避免阻塞 send */
		int n;

		if (fd < 0) {
			proto_reconnect();
			proto_check_ack();		/* 断线期间也走一遍，避免状态卡住 */
			continue;
		}

		n = uart_read(fd, buf, sizeof(buf), READ_TIMEOUT_MS);
		if (n > 0) {
			if (rx_path_push(buf, (size_t)n) < (size_t)n)
				LOGW("接收缓冲溢出，本次丢失字节");
			/* poll 内部会调下行回调与应答回调，此处绝不能持锁。
			 * 传包装函数而非 s_proto.cb：包装里先执行业务、再回 AA 55 应答帧。 */
			rx_path_poll(proto_dispatch);
		} else if (n < 0) {
			LOGW("串口断线，准备重连");
			pthread_mutex_lock(&s_proto.lock);
			if (s_proto.fd == fd) {
				uart_close(fd);
				s_proto.fd = -1;
			}
			pthread_mutex_unlock(&s_proto.lock);
		}

		/* 关键：不管这一轮有没有数据，都要检查应答超时。
		 * 重传完全靠这一行驱动，漏了就是"永远不重传"。 */
		proto_check_ack();
	}

	LOGD("收线程退出");
	return NULL;
}

int proto_init(const proto_config_t *cfg)
{
	if (cfg == NULL || cfg->dev == NULL)
		return -1;
	if (cfg->baud <= 0)
		return -1;

	memset(&s_proto, 0, sizeof(s_proto));
	snprintf(s_proto.dev, sizeof(s_proto.dev), "%s", cfg->dev);
	s_proto.baud			= cfg->baud;
	s_proto.ack_timeout_ms	= (cfg->ack_timeout_ms > 0)
								? cfg->ack_timeout_ms : DEFAULT_ACK_TIMEOUT_MS;
	/* retry_max = 0 表示"发了就不管"：不登记待应答、不重传。
	 * 这正是 PTU 不回应答时的降级手段，所以绝不能用默认值覆盖 0。 */
	s_proto.retry_max		= cfg->retry_max;
	s_proto.fd				= -1;

	if (pthread_mutex_init(&s_proto.lock, NULL) != 0)
		return -1;
	if (pthread_mutex_init(&s_proto.wlock, NULL) != 0) {
		pthread_mutex_destroy(&s_proto.lock);
		return -1;
	}

	if (rx_path_init() != 0) {
		pthread_mutex_destroy(&s_proto.wlock);
		pthread_mutex_destroy(&s_proto.lock);
		return -1;
	}
	rx_path_set_ack_cb(proto_on_ack);

	s_proto.fd = uart_open(s_proto.dev, s_proto.baud);
	if (s_proto.fd < 0){
		LOGE("打开串口失败 dev=%s baud=%d", s_proto.dev, s_proto.baud);
		pthread_mutex_destroy(&s_proto.wlock);
		pthread_mutex_destroy(&s_proto.lock);
		return -1;
	}

	s_proto.running = 1;
	s_proto.inited	= 1;

	if (pthread_create(&s_proto.tid, NULL, proto_thread, NULL) != 0) {
		LOGE("创建收线程失败");
		uart_close(s_proto.fd);
		s_proto.fd		= -1;
		s_proto.running = 0;
		s_proto.inited	= 0;
		pthread_mutex_destroy(&s_proto.wlock);
		pthread_mutex_destroy(&s_proto.lock);
		return -1;
	}

	LOGI("协议层启动 dev=%s baud=%d ack=%ums retry=%u",
		 s_proto.dev, s_proto.baud,
		 (unsigned)s_proto.ack_timeout_ms, (unsigned)s_proto.retry_max);
	return 0;
}

int proto_on_down_cmd(proto_down_cb_t cb)
{
	if(!s_proto.inited)
		return -1;

	/* 指针单次读写本身是原子的，不加锁；调用方在启动阶段注册一次 */
	s_proto.cb = cb;
	LOGI("下行指令回调已登记");
	return 0;
}

int proto_send(uint8_t msg_id, const uint8_t *payload, size_t len)
{
	uint8_t		frame[UP_FRAME_LEN];
	uint32_t	seq;
	size_t		n;
	int			fd;
	int			ret;

	if(!s_proto.inited)
		return -1;
	if (payload == NULL || len != UP_DATA_LEN)
	{
		LOGE("proto_send: 参数非法 payload=%p len=%u",
			 (const void *)payload, (unsigned)len);
		return -1;
	}

	pthread_mutex_lock(&s_proto.lock);
	fd	= s_proto.fd;
	seq = s_proto.seq;
	n	= 0;
	ret = -1;

	if (fd >= 0) {
		n = frame_build_up(msg_id, seq, payload, len, frame);
		if (n > 0) {
			/* 锁序固定为 lock -> wlock，任何持 wlock 的地方不得再拿 lock */
			pthread_mutex_lock(&s_proto.wlock);
			ret = uart_write(fd, frame, n);
			pthread_mutex_unlock(&s_proto.wlock);
			if (ret >= 0 && (size_t)ret == n)
				s_proto.seq = seq + 1;		/* 写成功才消耗 seq */
		}else {
			LOGE("组帧失败 msg=0x%02X（检查 msg_id 或 payload 长度）",
				 (unsigned)msg_id);
		}
	}

	/* 只有写成功、且是需要应答的 0x01，才登记等待 */
	if (ret >= 0 && n > 0 && (size_t)ret == n
		&& msg_id == MSG_STATUS && s_proto.retry_max > 0) {
		uint64_t now = now_ms();

		if (now < s_proto.pause_until_ms) {
			/* 静默期：照常发，但不等待、不重传 */
			++s_proto.ack_paused_cnt;
			LOGD("静默期内发送，不登记应答 seq=%u", (unsigned)seq);
		} else {
			if (s_proto.ack_waiting) {
				/* 上一帧还没等到就被新帧顶替：上一帧算超时丢弃 */
				++s_proto.ack_timeout_cnt;
				LOGW("上一帧 seq=%u 未应答即被新帧顶替",
					 (unsigned)s_proto.ack_seq);
			}
			memcpy(s_proto.ack_frame, frame, n);
			s_proto.ack_frame_len	= n;
			s_proto.ack_seq			= seq;
			s_proto.ack_retry		= 0;
			s_proto.ack_waiting		= 1;
			s_proto.ack_deadline_ms = now + s_proto.ack_timeout_ms;
		}
	}
	pthread_mutex_unlock(&s_proto.lock);


	if (fd < 0) {
		LOGW("串口未就绪，丢弃 msg=0x%02X", (unsigned)msg_id);
		return -1;
	}
	if (ret != (int)n) {
		LOGE("发送不完整 msg=0x%02X %d/%u", (unsigned)msg_id, ret, (unsigned)n);
		return -1;
	}

	LOGD("发送 msg=0x%02X seq=%u", (unsigned)msg_id, (unsigned)seq);
	return 0;
}

int proto_deinit(void)
{
	const rx_stat_t *st;

	if (!s_proto.inited)
		return -1;

	s_proto.running = 0;
	pthread_join(s_proto.tid, NULL);	/* 等收线程真正退出 */

	pthread_mutex_lock(&s_proto.lock);
	if(s_proto.fd >= 0) {
		uart_close(s_proto.fd);
		s_proto.fd = -1;
	}
	pthread_mutex_unlock(&s_proto.lock);

	pthread_mutex_destroy(&s_proto.wlock);
	pthread_mutex_destroy(&s_proto.lock);
	s_proto.inited = 0;

	st = rx_path_stat();

	LOGI("统计 应答:成功=%u 失败=%u 超时=%u 无主=%u 静默=%u 重传=%u",
		 (unsigned)s_proto.ack_ok_cnt, (unsigned)s_proto.ack_fail_cnt,
		 (unsigned)s_proto.ack_timeout_cnt, (unsigned)s_proto.ack_stale_cnt,
		 (unsigned)s_proto.ack_paused_cnt, (unsigned)s_proto.resend_cnt);
	LOGI("统计 帧:下行=%u 应答=%u CRC错=%u 格式错=%u 丢字节=%u 溢出=%u",
		 (unsigned)st->ok_cnt, (unsigned)st->ack_cnt,
		 (unsigned)st->crc_err_cnt, (unsigned)st->fmt_err_cnt,
		 (unsigned)st->discard_bytes, (unsigned)st->overflow_cnt);

	LOGI("协议层已停止");
	return 0;
}