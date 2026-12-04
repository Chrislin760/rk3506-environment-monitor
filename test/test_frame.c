/* project/test/test_frame.c —— PC 端自测，gcc 编译
 * 不需要串口、不需要开发板、不需要 board.h */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "frame.h"
#include "crc.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond,msg)											\
	do {														\
		if(cond){												\
			++g_pass;											\
		}else{													\
			++g_fail;											\
			printf("	[FAIL]%s (第 %d 行)\n",msg,__LINE__);	   \
		}														\
	}while(0)

static void hexdump(const char *tag,const uint8_t *buf,size_t len)
{
	size_t i;
	printf("	%s:", tag);
	for(i = 0; i < len; ++i)
		printf(" %02X", buf[i]);
	printf("\n");
}

/* ---------- 用例 1：11 条样例帧 ---------- */
typedef struct{
	const char	*name;
	uint8_t		b[11];
	size_t		len;
	uint8_t		func;
	size_t		dlen;
}vector_t;

static const vector_t k_vectors[] = {
	 { "开启背光  ", {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82},				 8,	 0x01, 4 },
	{ "关闭背光	 ", {0x55,0xAA,0x01,0x00,0x00,0x00,0x00,0x94},				8,	0x01, 4 },
	{ "开启蜂鸣器", {0x55,0xAA,0x03,0x01,0x00,0x00,0x00,0x46},				 8,	 0x03, 4 },
	{ "关闭蜂鸣器", {0x55,0xAA,0x03,0x00,0x00,0x00,0x00,0x50},				 8,	 0x03, 4 },
	{ "背光 1 档 ", {0x55,0xAA,0x02,0x01,0x00,0x00,0x00,0x24},			   8,  0x02, 4 },
	{ "背光 2 档 ", {0x55,0xAA,0x02,0x02,0x00,0x00,0x00,0x1E},			   8,  0x02, 4 },
	{ "背光 3 档 ", {0x55,0xAA,0x02,0x03,0x00,0x00,0x00,0x08},			   8,  0x02, 4 },
	{ "背光 4 档 ", {0x55,0xAA,0x02,0x04,0x00,0x00,0x00,0x6A},			   8,  0x02, 4 },
	{ "背光 5 档 ", {0x55,0xAA,0x02,0x05,0x00,0x00,0x00,0x7C},			   8,  0x02, 4 },
	{ "校时帧 1	", {0x55,0xAA,0x04,0x07,0xEA,0x0A,0x18,0x0F,0x1D,0x17,0x64}, 11, 0x04, 7 },
	{ "校时帧 2	", {0x55,0xAA,0x04,0x07,0xEA,0x0A,0x18,0x0F,0x1D,0x19,0x4E}, 11, 0x04, 7 },
};

static void test_vectors(void)
{
	size_t i;
	printf("[1] 11 条样例帧\n");
	for(i = 0; i< sizeof(k_vectors) / sizeof(k_vectors[0]); ++i){
		const vector_t *v = &k_vectors[i];
		uint8_t func = 0;
		const uint8_t *data = NULL;
		size_t dlen = 0, consumed = 0;
		frame_result_t r = frame_parse_down(v->b,v->len,&func,&data,&dlen,&consumed);

		printf("	%s -> ", v->name);
		if(r != FRAME_OK){
			printf("解析失败 r=%d\n", (int)r);
			++g_fail;
			continue;
		}
		printf("func=0x%02X dlen=%u consumed=%u\n",
				(unsigned)func,(unsigned)dlen,(unsigned)consumed);
		CHECK(func == v->func,"功能码不对");
		CHECK(dlen == v->dlen,"数据区长度不对");
		CHECK(consumed == v->len, "consumed 应等于整帧长度");
	}
}

/* ---------- 用例 2：CRC 被改坏 ---------- */
static void test_bad_crc(void)
{
	const uint8_t f[] = {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x83};
	uint8_t func = 0;
	const uint8_t *data = NULL;
	size_t dlen = 0,consumed = 0;
	frame_result_t r = frame_parse_down(f,sizeof(f),&func,&data,&dlen,&consumed);
	printf("[2] CRC 错帧\n");
	CHECK(r == FRAME_ERR_CRC, "应返回 FRAME_ERR_CRC");
	CHECK(consumed == 8, "整帧丢弃，consumed 应为 8");
	CHECK(func == 0, "校验失败的帧不允许带出功能码");
}

/* ---------- 用例 3：半包 ---------- */
static void test_partial(void)
{
	const uint8_t f[] = {0x55,0xAA,0x01,0x01,0x00};
	uint8_t func = 0;
	const uint8_t *data = NULL;
	size_t dlen = 0,consumed = 99;
	frame_result_t r = frame_parse_down(f,sizeof(f),&func,&data,&dlen,&consumed);
	printf("[3] 半包（只到 5 字节）\n");
	CHECK(r == FRAME_NEED_MORE, "应返回 FRAME_NEED_MORE");
	CHECK(consumed == 0, "半包一个字节都不能丢");
}

/* ---------- 用例 4：粘包 ---------- */
static void test_sticky(void)
{
	uint8_t buf[16];
	const uint8_t a[] = {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82};
	const uint8_t b[] = {0x55,0xAA,0x03,0x00,0x00,0x00,0x00,0x50};
	uint8_t func = 0;
	const uint8_t *data = NULL;
	size_t dlen = 0,consumed = 0,off = 0;
	frame_result_t r;
	memcpy(buf,a,8);
	memcpy(buf+8,b,8);

	printf("[4] 粘包（两帧连在一起）\n");
	r = frame_parse_down(buf,16,&func,&data,&dlen,&consumed);
	CHECK(r == FRAME_OK && func == 0x01 && consumed == 8,"第一帧应解析出 0x01 且吃掉 8 字节");
	off +=consumed;
	r = frame_parse_down(buf + off,16 - off,&func,&data,&dlen,&consumed);
	CHECK(r == FRAME_OK && func == 0x03 && consumed == 8, "从第 9 字节起应解析出第二帧 0x03");
}

/* ---------- 用例 5：前面有垃圾字节 ---------- */
static void test_garbage(void)
{
	const uint8_t buf[] = {0x00,0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82};
	uint8_t func = 0;
	const uint8_t *data = NULL;
	size_t dlen = 0,consumed = 0,off = 0;
	frame_result_t r = frame_parse_down(buf, sizeof(buf), &func, &data, &dlen, &consumed);

	printf("[5] 前导垃圾字节\n");
	CHECK(r == FRAME_ERR_FORMAT, "首字节不是 55，应报格式错");
	CHECK(consumed == 1, "只丢 1 字节，不能清空整个缓冲");
	off += consumed;

	r = frame_parse_down(buf + off, sizeof(buf) - off, &func, &data, &dlen, &consumed);
	CHECK(r == FRAME_OK && func == 0x01, "丢掉 00 之后应能解析出开背光帧");
}

/* ---------- 用例 6：功能码非法 ---------- */
static void test_bad_func(void)
{
	const uint8_t buf[] = {0x55,0xAA,0x09,0x00,0x00,0x00,0x00,0x00};
	uint8_t func = 0;
	const uint8_t *data = NULL;
	size_t dlen = 0,consumed = 0;
	frame_result_t r = frame_parse_down(buf, sizeof(buf), &func, &data, &dlen, &consumed);

	printf("[6] 功能码非法（0x09）\n");
	CHECK(r == FRAME_ERR_FORMAT, "未知功能码应报格式错");
	CHECK(consumed == 2, "吞掉帧头 2 字节重新找");
}

/* ---------- 用例 7：逐字节喂入（模拟串口一个个到达） ---------- */
static void test_stream(void)
{
	const uint8_t f[] = {0x55,0xAA,0x02,0x05,0x00,0x00,0x00,0x7C};
	uint8_t buf[16];
	size_t used = 0, i;
	uint8_t func = 0;
	const uint8_t *data = NULL;
	size_t dlen = 0, consumed = 0;
	int got = 0;

	printf("[7] 逐字节喂入\n");
	for (i = 0; i < sizeof(f); ++i) {
		buf[used++] = f[i];
		frame_parse_down(buf, used, &func, &data, &dlen, &consumed);
		if (consumed > 0) {
			memmove(buf, buf + consumed, used - consumed);
			used -= consumed;
		}
		if (used == 0 && i + 1 == sizeof(f) && func == 0x02) {
			got = 1;
			break;
		}
	}
	CHECK(got == 1, "逐字节到达时应能拼出背光 5 档帧");
	CHECK(dlen == 4, "数据区应为 4 字节");
}

/* ---------- 用例 8：组上行帧 ---------- */
static void test_build_up(void)
{
	uint8_t payload[38];
	uint8_t out[UP_FRAME_LEN];
	size_t n, i;

	printf("[8] 组上行帧\n");

	/* 8.1 状态报文：seq=0x00010203，payload 从 00 递增到 25 */
	for (i = 0; i < 38; ++i)
		payload[i] = (uint8_t)i;
	n = frame_build_up(MSG_STATUS, 0x00010203u, payload, 38, out);
	CHECK(n == 48, "返回长度应为 48");
	CHECK(out[0] == 0xAA && out[1] == 0xBB, "状态帧头应为 AA BB");
	CHECK(out[2] == 0x01, "报文标识应为 0x01");
	CHECK(out[3] == 0x30, "长度字段应为 0x30");
	CHECK(out[4] == 0x00 && out[5] == 0x01
		  && out[6] == 0x02 && out[7] == 0x03, "生命信号应为大端 00 01 02 03");
	CHECK(memcmp(out + 8, payload, 38) == 0, "数据区应原样拷贝");
	CHECK(out[46] == 0xEA && out[47] == 0x31, "CRC 应为 EA 31（低字节在前）");
	hexdump("48 字节", out, 48);

	 /* 8.2 环境报文：seq=0xFFFFFFFF，payload 全 0x11 */
	for (i = 0; i < 38; ++i)
		payload[i] = 0x11;
	n = frame_build_up(MSG_ENV, 0xFFFFFFFFu, payload, 38, out);
	CHECK(n == 48, "环境帧长度应为 48");
	CHECK(out[0] == 0xEE && out[1] == 0xFF, "环境帧头应为 EE FF");
	CHECK(out[2] == 0x21, "报文标识应为 0x21");
	CHECK(out[46] == 0x3D && out[47] == 0x08, "CRC 应为 3D 08");

	/* 8.3 全 0：seq=0，payload 全 0x00 */
	memset(payload, 0, sizeof(payload));
	n = frame_build_up(MSG_STATUS, 0, payload, 38, out);
	CHECK(out[46] == 0x78 && out[47] == 0xE0, "CRC 应为 78 E0");

	/* 8.4 参数非法必须拒绝 */
	CHECK(frame_build_up(MSG_STATUS, 0, payload, 37, out) == 0, "payload 长度不是 38 应返回 0");
	CHECK(frame_build_up(0x99, 0, payload, 38, out) == 0, "未知报文标识应返回 0");
}

/* ---------- 用例 9：组应答帧 ---------- */
static void test_build_ack(void)
{
	const uint8_t ok01[]  = {0xAA,0x55,0x01,0x01,0x00,0x00,0x00,0x69};
	const uint8_t ng01[]  = {0xAA,0x55,0x01,0x00,0x00,0x00,0x00,0x7F};
	const uint8_t ok04[]  = {0xAA,0x55,0x04,0x01,0x00,0x00,0x00,
							 0x00,0x00,0x00,0xA0};
	uint8_t out[ACK_LEN_11];
	size_t	n;

	printf("[9] 组应答帧\n");

	n = frame_build_ack(FUNC_BL_POWER, 1, out);
	CHECK(n == ACK_LEN_8, "0x01 应答应为 8 字节");
	CHECK(n == ACK_LEN_8 && memcmp(out, ok01, ACK_LEN_8) == 0,
		  "0x01 成功应答应为 AA 55 01 01 00 00 00 69");

	n = frame_build_ack(FUNC_BL_POWER, 0, out);
	CHECK(n == ACK_LEN_8 && memcmp(out, ng01, ACK_LEN_8) == 0,
		  "0x01 失败应答应为 AA 55 01 00 00 00 00 7F");

	n = frame_build_ack(FUNC_SET_TIME, 1, out);
	CHECK(n == ACK_LEN_11, "校时应答应为 11 字节，不能是 8");
	CHECK(n == ACK_LEN_11 && memcmp(out, ok04, ACK_LEN_11) == 0,
		  "校时成功应答应为 AA 55 04 01 ... 00 A0");

	n = frame_build_ack(FUNC_SET_TIME, 0, out);
	CHECK(n == ACK_LEN_11 && out[ACK_RESULT_POS] == ACK_RESULT_FAIL
		  && out[ACK_LEN_11 - 1] == 0x7F, "校时失败应答 CRC 应为 0x7F");

	CHECK(frame_build_ack(0x09, 1, out) == 0, "未知功能码应返回 0");
	CHECK(frame_build_ack(FUNC_BL_POWER, 1, NULL) == 0, "out 为 NULL 应返回 0");
}

/* ---------- 用例 10：解析应答帧 ---------- */
static void test_parse_ack(void)
{
	static const struct {
		const char *name;
		uint8_t		b[11];
		size_t		len;
		uint8_t		ident;
		int			ok;
	} k[] = {
		{ "0x01 成功", {0xAA,0x55,0x01,0x01,0,0,0,0x69},		  8,  0x01, 1 },
		{ "0x01 失败", {0xAA,0x55,0x01,0x00,0,0,0,0x7F},		  8,  0x01, 0 },
		{ "0x02 成功", {0xAA,0x55,0x02,0x01,0,0,0,0xCF},		  8,  0x02, 1 },
		{ "0x02 失败", {0xAA,0x55,0x02,0x00,0,0,0,0xD9},		  8,  0x02, 0 },
		{ "0x03 成功", {0xAA,0x55,0x03,0x01,0,0,0,0xAD},		  8,  0x03, 1 },
		{ "0x03 失败", {0xAA,0x55,0x03,0x00,0,0,0,0xBB},		  8,  0x03, 0 },
		{ "0x04 成功", {0xAA,0x55,0x04,0x01,0,0,0,0,0,0,0xA0}, 11,  0x04, 1 },
		{ "0x04 失败", {0xAA,0x55,0x04,0x00,0,0,0,0,0,0,0x7F}, 11,  0x04, 0 },
	};
	size_t i;

	printf("[10] 解析应答帧\n");
	for (i = 0; i < sizeof(k) / sizeof(k[0]); ++i) {
		uint8_t ident = 0;
		int		ok = -1;
		size_t	consumed = 0;
		frame_result_t r = frame_parse_ack(k[i].b, k[i].len,
										   &ident, &ok, &consumed);
		printf("	%s -> r=%d ident=0x%02X ok=%d consumed=%u\n",
			   k[i].name, (int)r, (unsigned)ident, ok, (unsigned)consumed);
		CHECK(r == FRAME_OK, "应解析成功");
		CHECK(ident == k[i].ident, "标识字不对");
		CHECK(ok == k[i].ok, "结果字节不对");
		CHECK(consumed == k[i].len, "consumed 应等于整帧长度");
	}

	/* 10.2 CRC 错 */
	{
		const uint8_t bad[] = {0xAA,0x55,0x01,0x01,0,0,0,0x68};
		uint8_t ident = 0;
		int		ok = -1;
		size_t	consumed = 0;
		frame_result_t r = frame_parse_ack(bad, sizeof(bad), &ident, &ok, &consumed);
		CHECK(r == FRAME_ERR_CRC, "CRC 错应返回 FRAME_ERR_CRC");
		CHECK(consumed == 8, "整帧丢弃");
		CHECK(ok == -1, "校验失败不许带出结果");
	}

	/* 10.3 半包 */
	{
		const uint8_t half[] = {0xAA,0x55,0x04,0x01,0x00};
		uint8_t ident = 0;
		int		ok = -1;
		size_t	consumed = 99;
		frame_result_t r = frame_parse_ack(half, sizeof(half), &ident, &ok, &consumed);
		CHECK(r == FRAME_NEED_MORE, "11 字节只给 5 字节应 NEED_MORE");
		CHECK(consumed == 0, "半包一个字节都不能丢");
	}

	/* 10.4 帧头不对 */
	{
		const uint8_t wrong[] = {0x55,0xAA,0x01,0x01,0,0,0,0x82};
		uint8_t ident = 0;
		int		ok = -1;
		size_t	consumed = 0;
		frame_result_t r = frame_parse_ack(wrong, sizeof(wrong), &ident, &ok, &consumed);
		CHECK(r == FRAME_ERR_FORMAT, "55 AA 是下行帧头，不是应答");
		CHECK(consumed == 1, "只丢 1 字节重新找");
	}

	/* 10.5 标识字非法 */
	{
		const uint8_t badid[] = {0xAA,0x55,0x09,0x01,0,0,0,0};
		uint8_t ident = 0;
		int		ok = -1;
		size_t	consumed = 0;
		frame_result_t r = frame_parse_ack(badid, sizeof(badid), &ident, &ok, &consumed);
		CHECK(r == FRAME_ERR_FORMAT, "未知标识字应报格式错");
		CHECK(consumed == 2, "吞掉 AA 55 重新找");
	}
}


/* ---------- 用例 11：性能实测（计划书 2.5.2） ---------- */
static double ms_now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void test_perf(void)
{
	const size_t	N = 10000;
	uint8_t			frame[11] = {0x55,0xAA,0x04,0x07,0xEA,0x0A,0x18,0x0F,0x1D,0x17,0x64};
	uint8_t			big[UP_FRAME_LEN];
	uint8_t			func = 0;
	const uint8_t  *data = NULL;
	size_t			dlen = 0;
	size_t			consumed = 0;
	size_t			i;
	double			t0;
	double			t_parse;
	double			t_crc;
	volatile uint16_t sink = 0;		/* 防止编译器把循环优化掉 */

	printf("[11] 性能（2.5.2 要求：单帧解析 <1ms，CRC16 <0.5ms）\n");

	/* 取 11 字节校时帧：最长的那条路径，测出来是上限 */
	t0 = ms_now();
	for(i = 0; i < N; ++i)
		frame_parse_down(frame, sizeof(frame), &func, &data, &dlen, &consumed);
	t_parse = (ms_now() - t0) / (double)N;

	for(i = 0; i < UP_FRAME_LEN; ++i)
		big[i] = (uint8_t)i;

	t0 = ms_now();
	for(i = 0; i < N; ++i)
		sink ^= crc16_modbus(big, UP_CRC16_POS);
	t_crc = (ms_now() - t0) / (double)N;

	printf("	单帧解析  %.6f ms/次\n", t_parse);
	printf("	CRC16(46) %.6f ms/次\n", t_crc);

	CHECK(t_parse < 1.0, "单帧解析应小于 1ms");
	CHECK(t_crc < 0.5,	 "CRC16 应小于 0.5ms");

	(void)sink;
}


int main(void)
{
	test_vectors();
	test_bad_crc();
	test_partial();
	test_sticky();
	test_garbage();
	test_bad_func();
	test_stream();
	test_build_up();
	test_build_ack();
	test_parse_ack();
	test_perf();

	printf("\n===== PASS %d / FAIL %d =====\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}