#ifndef PROTOCOL_H
#define PROTOCOL_H
#include <stdint.h>
#include <stddef.h>
/* 基线：3506开发板通信协议 V01 / PTU上位机串口通信协议 / 开发计划书 V1.0
 * 冻结后只改实现(.c)，不改本文件；需求变更须三人确认并升级本注释。 */

/* 稳定不变量，来自协议文档 */
#define DOWN_HEAD		0x55AA
#define ACK_HEAD		0xAA55
#define DOWN_LEN_8		8
#define DOWN_LEN_11		11
#define UP_HEAD_STATUS	0xAABB
#define UP_HEAD_ENV		0xEEFF
#define UP_FRAME_LEN	0x30	/* 48 */
#define UP_DATA_POS		8
#define UP_DATA_LEN		38
#define UP_CRC16_POS	46

enum down_func	{	FUNC_BL_POWER=0x01,FUNC_BL_LEVEL=0x02,
					FUNC_BEEP=0x03,FUNC_SET_TIME=0x04	};
enum up_msg		{	MSG_STATUS=0x01,MSG_ENV=0x21	};

/* 易变项全部走配置：LoRa 实测后只调实参，不碰头文件 */
typedef struct	{
	const char	*dev;				/* "/dev/ttyS5" */
	int			baud;				/* 9600 / 115200, 8N1, 无流控 */
	uint16_t	ack_timeout_ms;		/* 待实测 */
	uint8_t		retry_max;			/* 默认 3 */
} proto_config_t;

typedef void (*proto_down_cb_t)(uint8_t func,const uint8_t *data,size_t len);

int proto_init(const proto_config_t *cfg);
int proto_send(uint8_t msg_id,const uint8_t *payload,size_t len);
int proto_on_down_cmd(proto_down_cb_t cb);
int proto_deinit(void);

#endif