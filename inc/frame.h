/* project/src/frame.h —— 协议层私有：帧解析与组装的对外形状
 * 不进 protocol.h，不给邓佳豪看；纯函数，不依赖串口和硬件 */
#ifndef	 FRAME_H
#define FRAME_H
#include <stdint.h>
#include <stddef.h>
#include "protocol.h"

/* 下行帧数据区起始偏移：帧头 2 字节 + 功能码 1 字节 = 3 */
#define DOWN_DATA_POS	3
typedef enum{
	FRAME_OK = 0,		/* 解析出一整条合法帧 */
	FRAME_NEED_MORE,	/* 字节不够，缓冲区里的数据要留着下次拼 */
	FRAME_ERR_CRC,		/* 校验失败，整帧丢弃 */
	FRAME_ERR_FORMAT	/* 帧头 / 功能码非法，丢字节重新找帧头 */
}frame_result_t;

/* 从 buf[0..len) 解析一条下行帧。
 * 成功时：*func=功能码，*data 指向数据区，*dlen=数据长度；
 * 不管成功失败，*consumed 告诉调用方"这次从缓冲区头部吃掉了几个字节"。 */

frame_result_t frame_parse_down(const uint8_t *buf,size_t len,
								uint8_t *func,const uint8_t **data,
								size_t *dlen,size_t *consumed);

/* 组一条 48 字节上行帧，返回实际长度(48)；失败返回 0。
 * payload 长度必须正好等于 UP_DATA_LEN(38)，seq 由调用方维护。 */
size_t frame_build_up(uint8_t msg_id,uint32_t seq,
					  const uint8_t *payload,size_t len,
					  uint8_t out[UP_FRAME_LEN]);

/* 应答帧（RK3506 -> PTU）长度：0x01~0x03 为 8，0x04 为 11
 * 布局：AA 55 | 标识字(回显功能码) | 结果 | 0 填充 | CRC8 */
#define ACK_LEN_8		8
#define ACK_LEN_11		11
#define ACK_RESULT_POS	3
#define ACK_RESULT_OK	0x01
#define ACK_RESULT_FAIL 0x00

/* 组应答帧，成功返回帧长（8 或 11），功能码非法返回 0。
 * ok 非 0 表示成功。out 至少要能容纳 ACK_LEN_11 字节。 */
size_t frame_build_ack(uint8_t func, int ok, uint8_t out[ACK_LEN_11]);

/* 应答帧解析（PTU -> RK3506，帧头 AA 55）
 * 结构与下行完全镜像：8 字节（0x01~0x03）或 11 字节（0x04）。
 * 【待联调确认】PTU 对上行 0x01 状态报文的应答是否同此格式；
 * 参数只在本文件和 frame.c 内部，确认后改这里即可，不动 protocol.h。 */
frame_result_t frame_parse_ack(const uint8_t *buf, size_t len,
							   uint8_t *ident, int *ok, size_t *consumed);


#endif
