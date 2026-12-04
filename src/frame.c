/* project/src/frame.c —— 协议层私有：帧的解析与组装实现 */
#include <string.h>
#include "frame.h"
#include "crc.h"


/* 编译期布局断言：数组长度不能为负，条件为假时长度为 -1，编译立即失败。
 * 目的：万一 protocol.h 的宏被改动导致布局不自洽，在编译阶段就拦住，
 * 而不是上板后出现越界或 CRC 错位。 */
typedef char assert_frame_len [(UP_FRAME_LEN == 48) ? 1 : -1];
typedef char assert_data_len  [(UP_DATA_LEN == 38) ? 1 : -1];
typedef char assert_layout	  [(UP_DATA_POS + UP_DATA_LEN == UP_CRC16_POS) ? 1 : -1];
typedef char assert_crc_tail  [(UP_CRC16_POS + 2 == UP_FRAME_LEN) ? 1 : -1];



/* ============ 下行帧解析：五步判断 ============ */
frame_result_t frame_parse_down(const uint8_t *buf, size_t len,
								uint8_t *func, const uint8_t **data,
								size_t *dlen, size_t *consumed)
{
	size_t total; /* 本帧理论总长，由功能码决定 */
	uint8_t f;	  /* 功能码 */

	if (buf == NULL || func == NULL || data == NULL || dlen == NULL || consumed == NULL)
		return FRAME_ERR_FORMAT;
	*consumed = 0;

	/* 第 1 步：对齐帧头 55 AA。
	 * 不对就只吞 1 字节（保留可能是下一个 55 的字节），
	 * 靠调用方循环调用逐步滑动，永不死循环。 */
	if (len < 2)
		return FRAME_NEED_MORE;
	if (buf[0] != (uint8_t)(DOWN_HEAD >> 8) || buf[1] != (uint8_t)(DOWN_HEAD & 0xFF))
	{
		*consumed = 1;
		return FRAME_ERR_FORMAT;
	}

	/* 第 2 步：先读功能码，才能知道总长是 8 还是 11。
	 * 这正是短帧变长结构必须付出的代价。 */
	if (len < 3)
		return FRAME_NEED_MORE;
	f = buf[2];
	switch (f)
	{
	case FUNC_BL_POWER:
	case FUNC_BL_LEVEL:
	case FUNC_BEEP:
		total = DOWN_LEN_8;
		break;
	case FUNC_SET_TIME:
		total = DOWN_LEN_11;
		break;
	default:
		/* 帧头对、功能码不认识：这 2 字节当垃圾丢掉，
		 * 从第 3 字节重新找帧头，避免卡在这里出不去 */
		*consumed = 2;
		return FRAME_ERR_FORMAT;
	}

	/* 第 3 步：字节还不够一整帧，一个都别丢 */
	if (len < total)
		return FRAME_NEED_MORE;

	/* 第 4 步：校验。范围 0 ~ total-2（帧头到数据区末尾），
	 * CRC 本身在 total-1。短帧算 7 字节，校时帧算 10 字节。 */
	if (crc8(buf, total - 1) != buf[total - 1])
	{
		*consumed = total; /* 整帧丢弃，不能只丢一半 */
		return FRAME_ERR_CRC;
	}

	/* 第 5 步：交付字段。数据区 = 总长 - 帧头2 - 功能码1 - CRC1 */
	*func = f;
	*data = buf + DOWN_DATA_POS;
	*dlen = total - DOWN_DATA_POS - 1;
	*consumed = total;
	return FRAME_OK;
}

/* ============ 上行帧组装：固定 48 字节 ============ */
size_t frame_build_up(uint8_t msg_id, uint32_t seq,
					  const uint8_t *payload, size_t len,
					  uint8_t out[UP_FRAME_LEN])
{
	uint16_t head;
	uint16_t crc;

	if (out == NULL || payload == NULL)
		return 0;
	if (len != UP_DATA_LEN) /* 防呆：必须正好 38 字节 */
		return 0;

	switch (msg_id)
	{
	case MSG_STATUS:
		head = UP_HEAD_STATUS;
		break; /* AA BB，500ms 需应答 */
	case MSG_ENV:
		head = UP_HEAD_ENV;
		break; /* EE FF，1000ms 不需应答 */
	default:
		return 0;
	}

	/* 头部 8 字节：帧头2 + 标识1 + 长度1 + 生命信号4 */
	out[0] = (uint8_t)(head >> 8);
	out[1] = (uint8_t)(head & 0xFF);
	out[2] = msg_id;
	out[3] = (uint8_t)UP_FRAME_LEN;
	out[4] = (uint8_t)(seq >> 24);
	out[5] = (uint8_t)(seq >> 16);
	out[6] = (uint8_t)(seq >> 8);
	out[7] = (uint8_t)(seq);

	/* 数据区 38 字节：原样拷贝，协议层不解释字段含义 */
	memcpy(out + UP_DATA_POS, payload, UP_DATA_LEN);

	/* CRC16 覆盖字节 0~45，PTU 实测尾部使用低字节在前。 */
	crc = crc16_modbus(out, UP_CRC16_POS);
	out[UP_CRC16_POS] = (uint8_t)(crc & 0xFF);
	out[UP_CRC16_POS + 1] = (uint8_t)(crc >> 8);

	return UP_FRAME_LEN;
}

/* ============ 应答帧组装：AA 55 + 回显功能码 + 结果 + CRC8 ============ */
size_t frame_build_ack(uint8_t func, int ok, uint8_t out[ACK_LEN_11])
{
	size_t total;
	size_t i;

	if(out == NULL)
		return 0;

	/* 长度规则与下行完全一致：校时 11 字节，其余 8 字节 */
	switch (func) {
		case FUNC_BL_POWER:
		case FUNC_BL_LEVEL:
		case FUNC_BEEP:
			total = ACK_LEN_8;
			break;
		case FUNC_SET_TIME:
			total = ACK_LEN_11;
			break;
		default:
			return 0;			 /* 不认识的功能码不回应答 */
	}

	/* 先把填充位清零，避免把栈上的垃圾发出去 */
	for(i =0; i < total; ++i)
		out[i] = 0x00;

	out[0] = (uint8_t)(ACK_HEAD >> 8);		/* 0xAA —— 方向与下行相反 */
	out[1] = (uint8_t)(ACK_HEAD & 0xFF);	/* 0x55 */
	out[2] = func;							/* 标识字：回显功能码 */
	out[3] = ok ? ACK_RESULT_OK : ACK_RESULT_FAIL;

	out[total - 1] = crc8(out, total - 1);	/* 范围 0 ~ total-2，含帧头 */

	return total;
}

/* ============ 应答帧解析：AA 55 + 标识字 + 结果 + CRC8 ============ */
frame_result_t frame_parse_ack(const uint8_t *buf, size_t len,
							   uint8_t *ident, int *ok, size_t *consumed)
{
	size_t	total;
	uint8_t id;

	if (buf == NULL || ident == NULL || ok == NULL || consumed == NULL)
		return FRAME_ERR_FORMAT;

	*consumed = 0;

	/* 帧头必须是 AA 55（方向与下行 55 AA 相反） */
	if (len < 2)
		return FRAME_NEED_MORE;
	if (buf[0] != (uint8_t)(ACK_HEAD >> 8)
		|| buf[1] != (uint8_t)(ACK_HEAD & 0xFF)) {
		*consumed = 1;
		return FRAME_ERR_FORMAT;
	}

	/* 标识字决定帧长，规则与下行一致 */
	if (len < 3)
		return FRAME_NEED_MORE;
	id = buf[2];
	switch (id) {
	case FUNC_BL_POWER:
	case FUNC_BL_LEVEL:
	case FUNC_BEEP:
		total = ACK_LEN_8;
		break;
	case FUNC_SET_TIME:
		total = ACK_LEN_11;
		break;
	default:
		*consumed = 2;
		return FRAME_ERR_FORMAT;
	}

	if (len < total)
		return FRAME_NEED_MORE;

	/* CRC8 在末尾，范围含帧头，参数与下行同一套 */
	if (crc8(buf, total - 1) != buf[total - 1]) {
		*consumed = total;
		return FRAME_ERR_CRC;
	}

	*ident	  = id;
	*ok		  = (buf[ACK_RESULT_POS] == ACK_RESULT_OK);
	*consumed = total;
	return FRAME_OK;
}
