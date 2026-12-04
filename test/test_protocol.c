/* project/test/test_protocol.c —— 协议层集成测试（进程内 pty，不需要开发板）
 * 依赖 protocol.c 的线程：所有断言都要"等"，不能直接判 */
#define _XOPEN_SOURCE	600
#define _DEFAULT_SOURCE

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "protocol.h"
#include "crc.h"
#include "uart.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg)											 \
	do {															 \
		if (cond) {													 \
			++g_pass;												 \
		} else {													 \
			++g_fail;												 \
			printf("	[FAIL] %s  (第 %d 行)\n", msg, __LINE__);		\
		}															 \
	} while (0)

/* ---------- 跨线程捕获：回调在协议线程执行，主线程读，必须加锁 ---------- */
#define CAP_MAX 8
typedef struct {
	int		count;
	uint8_t func[CAP_MAX];
	uint8_t data[CAP_MAX][8];
	size_t	dlen[CAP_MAX];
} capture_t;

static capture_t	   g_cap;
static capture_t	   g_snap;		/* 主线程用的快照 */
static pthread_mutex_t g_cap_lock = PTHREAD_MUTEX_INITIALIZER;

static void on_cmd(uint8_t func, const uint8_t *data, size_t len)
{
	pthread_mutex_lock(&g_cap_lock);
	if (g_cap.count < CAP_MAX) {
		g_cap.func[g_cap.count] = func;
		g_cap.dlen[g_cap.count] = len;
		if (len <= sizeof(g_cap.data[0]))
			memcpy(g_cap.data[g_cap.count], data, len);
	}
	++g_cap.count;
	pthread_mutex_unlock(&g_cap_lock);
}

static void cap_reset(void)
{
	pthread_mutex_lock(&g_cap_lock);
	memset(&g_cap, 0, sizeof(g_cap));
	memset(&g_snap, 0, sizeof(g_snap));
	pthread_mutex_unlock(&g_cap_lock);
}

static void cap_snapshot(void)
{
	pthread_mutex_lock(&g_cap_lock);
	g_snap = g_cap;
	pthread_mutex_unlock(&g_cap_lock);
}

/* 轮询等待累计派发数达到 want，超时返回实际数量 */
static int wait_count(int want, int timeout_ms)
{
	int waited = 0;

	while (waited < timeout_ms) {
		cap_snapshot();
		if (g_snap.count >= want)
			break;
		usleep(10 * 1000);
		waited += 10;
	}
	cap_snapshot();
	return g_snap.count;
}

/* ---------- pty 工具 ---------- */
static int pty_pair(int *master, char *path, size_t path_len)
{
	const char *name;
	int			mfd;

	mfd = posix_openpt(O_RDWR | O_NOCTTY);
	if (mfd < 0)
		return -1;
	if (grantpt(mfd) != 0 || unlockpt(mfd) != 0) {
		close(mfd);
		return -1;
	}
	name = ptsname(mfd);
	if (name == NULL) {
		close(mfd);
		return -1;
	}
	snprintf(path, path_len, "%s", name);
	*master = mfd;
	return 0;
}

static void set_raw(int fd)
{
	struct termios tio;

	if (tcgetattr(fd, &tio) != 0)
		return;
	cfmakeraw(&tio);
	tcsetattr(fd, TCSANOW, &tio);
}

int main(void)
{
	const uint8_t f_bl_on[]	 = {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82};
	const uint8_t f_beep_off[]= {0x55,0xAA,0x03,0x00,0x00,0x00,0x00,0x50};
	const uint8_t f_level5[] = {0x55,0xAA,0x02,0x05,0x00,0x00,0x00,0x7C};
	const uint8_t f_bad_crc[]= {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x83};
	proto_config_t cfg;
	char	slave[64];
	uint8_t payload[UP_DATA_LEN];
	uint8_t out[64];
	uint8_t three[24];
	int		master = -1;
	int		n;
	uint16_t crc;

	/* ---------- 用例 0：未初始化时调用 ---------- */
	printf("[0] 未初始化\n");
	memset(payload, 0x11, sizeof(payload));
	CHECK(proto_send(MSG_STATUS, payload, UP_DATA_LEN) == -1,
		  "未 init 时 send 应返回 -1");
	CHECK(proto_deinit() == -1, "未 init 时 deinit 应返回 -1");

	/* ---------- 用例 1：建 pty 并启动 ---------- */
	printf("[1] 启动\n");
	CHECK(pty_pair(&master, slave, sizeof(slave)) == 0, "创建 pty 失败");
	if (master < 0)
		return 1;
	printf("	slave = %s\n", slave);
	set_raw(master);

	memset(&cfg, 0, sizeof(cfg));
	cfg.dev			   = slave;
	cfg.baud		   = 115200;
	cfg.ack_timeout_ms = 300;
	cfg.retry_max	   = 3;

	CHECK(proto_init(&cfg) == 0, "proto_init 应成功");
	CHECK(proto_on_down_cmd(on_cmd) == 0, "注册回调应成功");
	cap_reset();

	/* ---------- 用例 2：单帧派发 ---------- */
	printf("[2] 单帧派发\n");
	CHECK(uart_write(master, f_bl_on, sizeof(f_bl_on)) == (int)sizeof(f_bl_on),
		  "主端写入应成功");
	CHECK(wait_count(1, 500) == 1, "500ms 内应派发 1 帧");
	CHECK(g_snap.count == 1, "回调应被调用 1 次");
	CHECK(g_snap.func[0] == FUNC_BL_POWER, "功能码应为 0x01");
	CHECK(g_snap.dlen[0] == 4, "数据区应为 4 字节");
	CHECK(g_snap.data[0][0] == 0x01, "数据首字节应为 1");

	/* 计划书 2.1(二)4 / 表 2-1：控制指令执行完成后必须回 AA 55 应答帧。
	 * 0x01~0x03 的应答帧固定 8 字节（0x04 才是 11 字节）。 */
	n = uart_read(master, out, sizeof(out), 300);
	CHECK(n == 8,							   "单帧指令后应回应答帧 8 字节");
	CHECK(n == 8 && out[0] == 0xAA && out[1] == 0x55, "应答帧头应为 AA 55");
	CHECK(n == 8 && out[2] == FUNC_BL_POWER,   "应答应回显功能码 0x01");
	CHECK(n == 8 && out[3] == 0x01,			   "结果位应为成功 0x01");

	/* ---------- 用例 3：三帧粘包 ---------- */
	printf("[3] 三帧粘包\n");
	memcpy(three,	   f_bl_on,	   8);
	memcpy(three + 8,  f_beep_off, 8);
	memcpy(three + 16, f_level5,   8);
	CHECK(uart_write(master, three, sizeof(three)) == (int)sizeof(three),
		  "主端写入 24 字节应成功");
	CHECK(wait_count(4, 500) == 4, "累计应派发 4 帧");
	CHECK(g_snap.func[1] == FUNC_BL_POWER, "第 2 帧应为 0x01");
	CHECK(g_snap.func[2] == FUNC_BEEP,	   "第 3 帧应为 0x03");
	CHECK(g_snap.func[3] == FUNC_BL_LEVEL, "第 4 帧应为 0x02");

	/* 三条指令 → 三个应答帧（每个 8 字节，共 24 字节），功能码顺序与指令一致。
	 * 不能用「每次 uart_read(…, 8, …)」：tty 上的一次 read 会把当前已到达的
	 * 字节全部返回，三条 ACK 会合并成一次 24 字节读出，n == 8 必然失败。
	 * 正确做法是先把 24 字节攒够，再按 8 字节一段切分校验。 */
	{
		static const uint8_t want[3] = {FUNC_BL_POWER, FUNC_BEEP, FUNC_BL_LEVEL};
		uint8_t ackbuf[24];
		size_t	have = 0;
		int		k;

		while (have < sizeof(ackbuf)) {
			n = uart_read(master, ackbuf + have,
						  sizeof(ackbuf) - have, 300);
			if (n <= 0)
				break;
			have += (size_t)n;
		}

		CHECK(have == sizeof(ackbuf), "三条指令的应答共应 24 字节");

		for (k = 0; k < 3; ++k) {
			const uint8_t *p = ackbuf + (size_t)k * 8;

			CHECK(have == sizeof(ackbuf) && p[0] == 0xAA && p[1] == 0x55,
				  "粘包里每条指令都应回应答");
			CHECK(have == sizeof(ackbuf) && p[2] == want[k],
				  "应答功能码应与指令一一对应");
		}
	}

	/* ---------- 用例 4：坏帧不进回调 ---------- */
	printf("[4] 坏 CRC 帧\n");
	CHECK(uart_write(master, f_bad_crc, sizeof(f_bad_crc)) == (int)sizeof(f_bad_crc),
		  "写入坏帧应成功");
	usleep(200 * 1000);
	cap_snapshot();
	CHECK(g_snap.count == 4, "坏帧不应触发回调");

	/* 计划书 2.2.3：非法帧直接丢弃、不执行任何硬件动作 —— 自然也不该回应答 */
	n = uart_read(master, out, sizeof(out), 300);
	CHECK(n == 0, "坏 CRC 帧不能回应答帧");

	/* ---------- 用例 5：发送 48 字节帧 ---------- */
	printf("[5] 发送上行帧\n");
	CHECK(proto_send(MSG_STATUS, payload, UP_DATA_LEN) == 0, "状态报文应发送成功");
	n = uart_read(master, out, sizeof(out), 500);
	CHECK(n == (int)UP_FRAME_LEN, "对端应读到 48 字节");
	CHECK(n == 48 && out[0] == 0xAA && out[1] == 0xBB, "状态帧头应为 AA BB");
	CHECK(n == 48 && out[2] == MSG_STATUS, "报文标识应为 0x01");
	CHECK(n == 48 && out[3] == 0x30, "长度字段应为 0x30");
	CHECK(n == 48 && out[4] == 0 && out[5] == 0 && out[6] == 0 && out[7] == 0,
		  "首帧生命信号应为 0");
	CHECK(n == 48 && memcmp(out + UP_DATA_POS, payload, UP_DATA_LEN) == 0,
		  "数据区应原样透传");
	crc = crc16_modbus(out, UP_CRC16_POS);
	CHECK(n == 48 && out[46] == (uint8_t)(crc & 0xFF) && out[47] == (uint8_t)(crc >> 8),
		  "CRC 应为低字节在前");

	/* 立刻回一个成功应答：否则 300ms 后会自动重传，
	 * 重传帧会插到下面那次 uart_read 的流里，把断言打乱 */
	const uint8_t ack01[] = {0xAA,0x55,0x01,0x01,0x00,0x00,0x00,0x69};
	CHECK(uart_write(master, ack01, sizeof(ack01)) == (int)sizeof(ack01),
			"对端回应答应成功");
	usleep(120 * 1000);		/* 等收线程处理完应答 */

	CHECK(proto_send(MSG_ENV, payload, UP_DATA_LEN) == 0, "环境报文应发送成功");
	n = uart_read(master, out, sizeof(out), 500);
	CHECK(n == 48 && out[0] == 0xEE && out[1] == 0xFF, "环境帧头应为 EE FF");
	CHECK(n == 48 && out[2] == MSG_ENV, "报文标识应为 0x21");
	CHECK(n == 48 && out[7] == 1, "生命信号应递增到 1");

	/* ---------- 用例 6：非法参数 ---------- */
	printf("[6] 非法参数\n");
	CHECK(proto_send(MSG_STATUS, payload, UP_DATA_LEN - 1) == -1,
		  "payload 长度不是 38 应拒绝");
	CHECK(proto_send(0x99, payload, UP_DATA_LEN) == -1,
		  "未知报文标识应拒绝");
	CHECK(proto_send(MSG_STATUS, NULL, UP_DATA_LEN) == -1,
		  "payload 为 NULL 应拒绝");

	/* ---------- 用例 7：应答到达后不再重传 ---------- */
	printf("[7] 应答到达即停止重传\n");
	{
		const uint8_t ack01[] = {0xAA,0x55,0x01,0x01,0x00,0x00,0x00,0x69};
		uint8_t pl[UP_DATA_LEN];

		memset(pl, 0x33, sizeof(pl));
		CHECK(proto_send(MSG_STATUS, pl, UP_DATA_LEN) == 0, "状态报文应发送成功");
		n = uart_read(master, out, sizeof(out), 500);
		CHECK(n == (int)UP_FRAME_LEN, "应收到首帧 48 字节");

		CHECK(uart_write(master, ack01, sizeof(ack01)) == (int)sizeof(ack01),
			  "回应答应成功");
		usleep(150 * 1000);

		/* ack_timeout 是 300ms，再等 450ms 不该有重传 */
		n = uart_read(master, out, sizeof(out), 450);
		CHECK(n == 0, "应答已到，不能在超时后重传");
	}

	/* ---------- 用例 8：无应答 → 重传 3 次 → 静默 5s ---------- */
	printf("[8] 无应答重传与静默\n");
	{
		uint8_t pl[UP_DATA_LEN];
		uint8_t first[UP_FRAME_LEN];
		uint8_t again[UP_FRAME_LEN];
		int		i;
		int		got = 0;

		memset(pl, 0x44, sizeof(pl));
		CHECK(proto_send(MSG_STATUS, pl, UP_DATA_LEN) == 0, "状态报文应发送成功");

		for (i = 0; i < 4; ++i) {			/* 首发 + 3 次重传 */
			n = uart_read(master, again, sizeof(again), 600);
			if (n != (int)UP_FRAME_LEN)
				break;
			if (i == 0)
				memcpy(first, again, UP_FRAME_LEN);
			else
				CHECK(memcmp(first, again, UP_FRAME_LEN) == 0,
					  "重传必须逐字节相同，seq 不许递增");
			++got;
		}
		CHECK(got == 4, "应收到首发 + 3 次重传，共 4 帧");

		/* 额度用尽后进入静默：不该有第 5 帧 */
		n = uart_read(master, again, sizeof(again), 600);
		CHECK(n == 0, "重传用尽后必须停手");

		/* 静默期内上报照常：能发，但不重传 */
		memset(pl, 0x55, sizeof(pl));
		CHECK(proto_send(MSG_STATUS, pl, UP_DATA_LEN) == 0, "静默期内 send 仍应成功");
		n = uart_read(master, again, sizeof(again), 500);
		CHECK(n == (int)UP_FRAME_LEN, "静默期只停重传，不能停上报");
		CHECK(n == (int)UP_FRAME_LEN && again[7] != first[7],
			  "新帧 seq 应与被放弃的帧不同");
		n = uart_read(master, again, sizeof(again), 500);
		CHECK(n == 0, "静默期内新帧也不重传");
	}


	/* ---------- 用例 9：串口断线（计划书 2.5.3 要求断线后能恢复） ---------- */
	printf("[9] 断线\n");
	close(master);
	master = -1;
	usleep(400 * 1000);			/* 给收线程发现 POLLHUP 的时间 */

	/* 断线后必须优雅失败：线程不许崩、不许卡死，send 返回 -1 */
	CHECK(proto_send(MSG_STATUS, payload, UP_DATA_LEN) == -1,
		  "断线后 send 应返回 -1");

	/* 再等一个重连周期：重连会失败（pty 主端已关），但线程必须还活着 */
	usleep(1200 * 1000);
	n = proto_send(MSG_STATUS, payload, UP_DATA_LEN);
	CHECK(n == 0 || n == -1, "重连失败期间 send 只能成功或优雅失败，不能崩溃");

	/* ---------- 用例 10：停止 ---------- */
	printf("[10] 停止\n");
	CHECK(proto_deinit() == 0, "deinit 应成功");
	CHECK(proto_deinit() == -1, "重复 deinit 应返回 -1");


	printf("\n===== PASS %d / FAIL %d =====\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}
