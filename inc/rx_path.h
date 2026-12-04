/* project/src/rx_path.h —— 协议层私有：接收路径
 * 职责：把串口读到的字节攒起来 → 循环切出完整帧 → 派发给回调
 * 不碰串口、不碰硬件，可脱离 uart.c 单独测试 */

#ifndef RX_PATH_H
#define RX_PATH_H

#include <stdint.h>
#include <stddef.h>
#include "protocol.h"

/* 缓冲容量：至少能装 5 个 48 字节长帧，用来对抗 LoRa 的突发 */
#define RX_BUF_SIZE		256

/* 统计量：断线排查和验收报告都要用 */
typedef struct {
	uint32_t ok_cnt;			/* 成功解析并派发的帧数 */
	uint32_t ack_cnt;			/* 成功解析的应答帧数*/
	uint32_t crc_err_cnt;		/* 校验失败被丢弃的帧数（对应 EXP-002） */
	uint32_t fmt_err_cnt;		/* 帧头错 / 功能码非法的次数 */
	uint32_t discard_bytes;		/* 上述两类错误共丢掉多少字节 */
	uint32_t overflow_cnt;		/* 缓冲满、push 只收下部分的次数 */
}rx_stat_t;

int		rx_path_init(void);			/* 清空缓冲与统计 */
size_t	rx_path_push(const uint8_t *data,size_t len);	/* 返回实际收下的字节数 */
int		rx_path_poll(proto_down_cb_t cb);				/* 循环解析，返回派发帧数 */
const rx_stat_t *rx_path_stat(void);
size_t	rx_path_pending(void);	  /* 缓冲里还没消费的字节数，排查半包问题时看它 */
void	rx_path_reset(void);	  /* 只清缓冲，不清统计 */
/* 应答帧回调：ident = 标识字(0x01~0x04)，ok = 1 成功 / 0 失败。
 * 与下行回调同规矩：在消费缓冲之前调用，回调内不得再调 rx_path_*。
 * 传 NULL 表示只统计不上报。 */
typedef void (*rx_ack_cb_t)(uint8_t ident, int ok);

void rx_path_set_ack_cb(rx_ack_cb_t cb);

#endif