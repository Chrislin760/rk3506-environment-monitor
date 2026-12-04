/* project/src/rx_path.c —— 接收路径实现（单线程使用，不加锁） */

/*回调里不要调 rx_path_push（会破坏 s_len 一致性），
回调里只做业务：调 board.h、记录状态。这条写进注释，联调时会救你。*/

#include <string.h>
#include "rx_path.h"
#include "frame.h"

static uint8_t		s_buf[RX_BUF_SIZE];
static size_t		s_len;
static rx_stat_t	s_stat;
static rx_ack_cb_t	s_ack_cb;		 /* 未注册时为 NULL */

int rx_path_init(void)
{
	s_len = 0;
	memset(&s_stat,0,sizeof(s_stat));
	/* 复位包含回调注册：调用后需重新 rx_path_set_ack_cb()，
	 * 避免上次会话遗留的指针悬空。protocol.c 里 init 之后
	 * 立刻注册应答回调，顺序不要颠倒。 */
	s_ack_cb = NULL;
	return 0;
}

void rx_path_reset(void)
{
	s_len = 0;
}

/* 串口每 read 到一段字节就调一次，返回真正收下的长度 */
size_t rx_path_push(const uint8_t *data,size_t len)
{
	size_t room;
	size_t n;

	if(data == NULL || len == 0){
		return 0;
	}

	room = RX_BUF_SIZE - s_len;		/* 还剩多少空间 */
	n = (len < room) ? len : room;	/* 收不下就截断 */

	if(n>0){
		memcpy(s_buf + s_len,data,n);
		s_len += n;
	}
	if(n < len){
		++s_stat.overflow_cnt;		/* 记录一次溢出，上层应尽快 poll */
	}

	return n;
}

/* 循环消费缓冲里所有能解析的完整帧 */
int rx_path_poll(proto_down_cb_t cb)
{
	int dispatched = 0;

	while(s_len > 0){
		uint8_t			func = 0;
		const  uint8_t	*data = NULL;
		size_t			dlen = 0;
		size_t			consumed = 0;
		frame_result_t r;

		/* ---- 帧头分流：AA 55 是应答帧，55 AA 是下行指令帧 ----
		 * 两者方向相反、长度规则相同，必须先按帧头分开，
		 * 否则应答帧会被下行解析当成垃圾逐字节滑掉，还污染 fmt_err_cnt。 */
		if (s_len >= 2 && s_buf[0] == 0xAA && s_buf[1] == 0x55) {
			uint8_t ident = 0;
			int		ok	  = -1;

			r = frame_parse_ack(s_buf, s_len, &ident, &ok, &consumed);
			if (r == FRAME_NEED_MORE || consumed == 0)
				break;					/* 半包，保留等下一批 */

			if (r == FRAME_OK) {
				++s_stat.ack_cnt;
				++dispatched;
				if (s_ack_cb != NULL)
					s_ack_cb(ident, ok);	/* 与下行回调同规矩：不持锁 */
			} else if (r == FRAME_ERR_CRC) {
				++s_stat.crc_err_cnt;
				s_stat.discard_bytes += (uint32_t)consumed;
			} else {
				++s_stat.fmt_err_cnt;
				s_stat.discard_bytes += (uint32_t)consumed;
			}

			s_len -= consumed;
			if (s_len > 0)
				memmove(s_buf, s_buf + consumed, s_len);
			continue;					/* 走完这条路就不再进下行解析 */
		}

		r = frame_parse_down(s_buf,s_len,&func, &data, &dlen, &consumed);

		if(r == FRAME_NEED_MORE)
			break;					/* 数据不够一整帧，留着等下一批 */

		if(consumed == 0)
			break;					/* 防死循环：绝不允许零消费 */

		if(r == FRAME_OK){
			++s_stat.ok_cnt;
			++dispatched;
			/* 必须在 memmove 之前调用：data 指向 s_buf 内部 */
			if(cb != NULL)
				cb(func,data,dlen);
		}else if(r == FRAME_ERR_CRC){
			++s_stat.crc_err_cnt;
			s_stat.discard_bytes += (uint32_t)consumed;
		}else{
			++s_stat.fmt_err_cnt;
			s_stat.discard_bytes += (uint32_t)consumed;
		}

		/* 消费掉这一帧 / 这一批垃圾 */
		s_len -=consumed;
		if(s_len > 0)
			memmove(s_buf,s_buf + consumed,s_len);
	}

	return dispatched;
}

const rx_stat_t *rx_path_stat(void)
{
	return &s_stat;
}

size_t rx_path_pending(void)
{
	return s_len;
}

void rx_path_set_ack_cb(rx_ack_cb_t cb)
{
	s_ack_cb = cb;
}
