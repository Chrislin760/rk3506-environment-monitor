/* project/test/test_rx_path.c —— 接收路径单测，不碰串口、不碰开发板 */
#include <stdio.h>
#include <string.h>
#include "rx_path.h"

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

/* ---------- 回调捕获：记录每次派发的 func/数据/长度 ---------- */
#define CAP_MAX 8
typedef struct {
	int		count;
	uint8_t func[CAP_MAX];
	uint8_t data[CAP_MAX][8];
	size_t	dlen[CAP_MAX];
} capture_t;

static capture_t g_cap;

static void cap_clear(void)
{
	memset(&g_cap, 0, sizeof(g_cap));
}

static void on_cmd(uint8_t func, const uint8_t *data, size_t len)
{
	if (g_cap.count < CAP_MAX) {
		g_cap.func[g_cap.count] = func;
		g_cap.dlen[g_cap.count] = len;
		if (len <= sizeof(g_cap.data[0]))
			memcpy(g_cap.data[g_cap.count], data, len);
	}
	++g_cap.count;
}

/* ---------- 用例 1：一次 push 一整帧 ---------- */
static void test_single(void)
{
	const uint8_t f[] = {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82};	/* 开背光 */

	printf("[1] 单帧\n");
	rx_path_init();
	cap_clear();

	CHECK(rx_path_push(f, sizeof(f)) == sizeof(f), "push 应全部收下");
	CHECK(rx_path_poll(on_cmd) == 1, "应派发 1 帧");
	CHECK(g_cap.count == 1, "回调应被调用 1 次");
	CHECK(g_cap.func[0] == 0x01, "功能码应为 0x01");
	CHECK(g_cap.dlen[0] == 4, "数据区应为 4 字节");
	CHECK(g_cap.data[0][0] == 0x01, "数据首字节应为 1（开背光）");
	CHECK(rx_path_stat()->ok_cnt == 1u, "ok_cnt 应为 1");
	CHECK(rx_path_stat()->crc_err_cnt == 0u, "不应有 CRC 错");
}

/* ---------- 用例 2：三帧粘在一起 ---------- */
static void test_sticky3(void)
{
	const uint8_t a[] = {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82};	/* 开背光 */
	const uint8_t b[] = {0x55,0xAA,0x03,0x00,0x00,0x00,0x00,0x50};	/* 关蜂鸣器 */
	const uint8_t c[] = {0x55,0xAA,0x02,0x05,0x00,0x00,0x00,0x7C};	/* 背光 5 档 */
	uint8_t all[24];

	printf("[2] 三帧粘包\n");
	rx_path_init();
	cap_clear();

	memcpy(all, a, 8);
	memcpy(all + 8, b, 8);
	memcpy(all + 16, c, 8);

	CHECK(rx_path_push(all, sizeof(all)) == sizeof(all), "push 应全部收下");
	CHECK(rx_path_poll(on_cmd) == 3, "一次 poll 应派发 3 帧");
	CHECK(g_cap.count == 3, "回调应被调用 3 次");
	CHECK(g_cap.func[0] == 0x01 && g_cap.func[1] == 0x03 && g_cap.func[2] == 0x02,
		  "派发顺序应为 0x01 → 0x03 → 0x02");
	CHECK(g_cap.dlen[2] == 4, "第三帧数据区应为 4 字节");
}

/* ---------- 用例 3：半包分两次到达 ---------- */
static void test_half(void)
{
	const uint8_t f[] = {0x55,0xAA,0x02,0x03,0x00,0x00,0x00,0x08};	/* 背光 3 档 */

	printf("[3] 半包分两次\n");
	rx_path_init();
	cap_clear();

	CHECK(rx_path_push(f, 5) == 5, "先收 5 字节");
	CHECK(rx_path_poll(on_cmd) == 0, "半包不应派发");
	CHECK(g_cap.count == 0, "回调不应被调用");
	CHECK(rx_path_stat()->fmt_err_cnt == 0u, "半包不是错误，不能计错");

	CHECK(rx_path_push(f + 5, 3) == 3, "再收 3 字节");
	CHECK(rx_path_poll(on_cmd) == 1, "补齐后应派发 1 帧");
	CHECK(g_cap.func[0] == 0x02, "功能码应为 0x02");
}

/* ---------- 用例 4：中间夹一个坏帧 ---------- */
static void test_bad_middle(void)
{
	const uint8_t a[] = {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82};	/* 好 */
	const uint8_t bad[] = {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x83}; /* CRC 错 */
	const uint8_t c[] = {0x55,0xAA,0x03,0x00,0x00,0x00,0x00,0x50};	/* 好 */
	uint8_t all[24];

	printf("[4] 坏帧夹在中间\n");
	rx_path_init();
	cap_clear();

	memcpy(all, a, 8);
	memcpy(all + 8, bad, 8);
	memcpy(all + 16, c, 8);

	CHECK(rx_path_push(all, sizeof(all)) == sizeof(all), "push 应全部收下");
	CHECK(rx_path_poll(on_cmd) == 2, "两好一坏，应派发 2 帧");
	CHECK(rx_path_stat()->ok_cnt == 2u, "ok_cnt 应为 2");
	CHECK(rx_path_stat()->crc_err_cnt == 1u, "CRC 错应为 1 次");
	CHECK(g_cap.func[1] == 0x03, "坏帧之后的帧必须还能正常派发");
}

/* ---------- 用例 5：前导垃圾字节 ---------- */
static void test_garbage(void)
{
	const uint8_t g[] = {0x00,0x00,0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82};

	printf("[5] 前导垃圾\n");
	rx_path_init();
	cap_clear();

	CHECK(rx_path_push(g, sizeof(g)) == sizeof(g), "push 应全部收下");
	CHECK(rx_path_poll(on_cmd) == 1, "应派发 1 帧");
	CHECK(rx_path_stat()->fmt_err_cnt == 2u, "两个垃圾字节应计 2 次格式错");
	CHECK(rx_path_stat()->discard_bytes == 2u, "只丢了 2 字节");
	CHECK(g_cap.func[0] == 0x01, "功能码应为 0x01");
}

/* ---------- 用例 6：缓冲打满 ---------- */
static void test_overflow(void)
{
	uint8_t big[300];
	const uint8_t f[] = {0x55,0xAA,0x01,0x00,0x00,0x00,0x00,0x94};

	printf("[6] 缓冲溢出\n");
	rx_path_init();
	cap_clear();

	memset(big, 0x00, sizeof(big));
	CHECK(rx_path_push(big, sizeof(big)) == RX_BUF_SIZE, "只能收下 RX_BUF_SIZE 字节");
	CHECK(rx_path_stat()->overflow_cnt == 1u, "应记录 1 次溢出");
	CHECK(rx_path_poll(on_cmd) == 0, "全是垃圾，不派发");
	CHECK(rx_path_stat()->fmt_err_cnt == (uint32_t)(RX_BUF_SIZE - 1),
		  "吃掉 255 字节，最后 1 字节因不足帧头而保留");
	CHECK(rx_path_pending() == 1u, "应保留最后 1 个无法判定的字节");


	/* 关键：垃圾必须被清干净，通道不能被堵死 */
	CHECK(rx_path_push(f, sizeof(f)) == sizeof(f), "清空后应能继续收");
	CHECK(rx_path_poll(on_cmd) == 1, "后续正常帧仍应派发");
}

/* ---------- 用例 7：回调传 NULL ---------- */
static void test_null_cb(void)
{
	const uint8_t f[] = {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82};

	printf("[7] 回调为 NULL\n");
	rx_path_init();

	CHECK(rx_path_push(f, sizeof(f)) == sizeof(f), "push 应全部收下");
	CHECK(rx_path_poll(NULL) == 1, "仍应统计到 1 帧，且不崩溃");
	CHECK(rx_path_stat()->ok_cnt == 1u, "ok_cnt 应为 1");
}

/* ---------- 用例 8：孤立的 0x55 不会堵死缓冲 ---------- */
static void test_lone_head(void)
{
	const uint8_t half[] = {0x55};
	const uint8_t f[] = {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82};

	printf("[8] 孤立帧头字节\n");
	rx_path_init();
	cap_clear();

	CHECK(rx_path_push(half, 1) == 1, "1 字节应能收下");
	CHECK(rx_path_poll(on_cmd) == 0, "单字节 55 不足以判定，不应派发");
	CHECK(rx_path_pending() == 1u, "应保留这 1 字节");

	CHECK(rx_path_push(f, sizeof(f)) == sizeof(f), "后续整帧应能收下");
	CHECK(rx_path_poll(on_cmd) == 1, "残留的 55 被丢弃后应能派发整帧");
	CHECK(rx_path_pending() == 0u, "处理完应无残留");
}

/* ---------- 用例 9：应答帧分流 ---------- */
#define ACK_MAX 4
static struct {
	int		count;
	uint8_t ident[ACK_MAX];
	int		ok[ACK_MAX];
} g_ack;

static void on_ack(uint8_t ident, int ok)
{
	if (g_ack.count < ACK_MAX) {
		g_ack.ident[g_ack.count] = ident;
		g_ack.ok[g_ack.count]	 = ok;
	}
	++g_ack.count;
}

/* 每个用例开头都调它：把「缓冲 + 统计 + 回调注册」一次性重建，
 * 不吃上一个用例的剩饭（rx_path_init 会把回调注册清成 NULL） */
static void ack_reset(void)
{
	rx_path_init();
	memset(&g_ack, 0, sizeof(g_ack));
	rx_path_set_ack_cb(on_ack);
}

static void test_ack_path(void)
{
	const uint8_t ack01[] = {0xAA,0x55,0x01,0x01,0x00,0x00,0x00,0x69};
	const uint8_t ack04[] = {0xAA,0x55,0x04,0x00,0x00,0x00,0x00,
							 0x00,0x00,0x00,0x7F};
	const uint8_t ackbad[] = {0xAA,0x55,0x01,0x01,0x00,0x00,0x00,0x68};
	const uint8_t down[]   = {0x55,0xAA,0x01,0x01,0x00,0x00,0x00,0x82};
	uint8_t mix[16];

	printf("[9] 应答帧分流\n");

	/* 9.1 单条 8 字节应答 */
	ack_reset();
	cap_clear();		/* 需要检查下行回调的用例才留这一行 */

	CHECK(rx_path_push(ack01, sizeof(ack01)) == sizeof(ack01), "push 应全部收下");
	CHECK(rx_path_poll(on_cmd) == 1, "应派发 1 帧");
	CHECK(g_ack.count == 1, "应答回调应被调用 1 次");
	CHECK(g_ack.ident[0] == 0x01 && g_ack.ok[0] == 1, "应为 0x01 成功");
	CHECK(g_cap.count == 0, "应答帧不应进下行回调");
	CHECK(rx_path_stat()->ack_cnt == 1u, "ack_cnt 应为 1");
	CHECK(rx_path_stat()->ok_cnt == 0u, "ok_cnt 不应增加");
	CHECK(rx_path_stat()->fmt_err_cnt == 0u, "不能把应答帧当垃圾");

	/* 9.2 11 字节校时应答，结果为失败 */
	ack_reset();
	CHECK(rx_path_push(ack04, sizeof(ack04)) == sizeof(ack04), "push 应全部收下");
	CHECK(rx_path_poll(on_cmd) == 1, "应派发 1 帧");
	CHECK(g_ack.ident[0] == 0x04 && g_ack.ok[0] == 0, "应为 0x04 失败");

	/* 9.3 下行帧与应答帧混在一起 */
	ack_reset();
	cap_clear();		/* 需要检查下行回调的用例才留这一行 */
	memcpy(mix, down, 8);
	memcpy(mix + 8, ack01, 8);
	CHECK(rx_path_push(mix, sizeof(mix)) == sizeof(mix), "push 应全部收下");
	CHECK(rx_path_poll(on_cmd) == 2, "两帧都应派发");
	CHECK(g_cap.count == 1 && g_cap.func[0] == 0x01, "下行回调应收到 1 帧");
	CHECK(g_ack.count == 1 && g_ack.ident[0] == 0x01, "应答回调应收到 1 帧");
	CHECK(rx_path_stat()->ok_cnt == 1u && rx_path_stat()->ack_cnt == 1u,
		  "两类统计各 1");

	/* 9.4 CRC 错的应答不进回调 */
	ack_reset();
	CHECK(rx_path_push(ackbad, sizeof(ackbad)) == sizeof(ackbad), "push 应全部收下");
	CHECK(rx_path_poll(on_cmd) == 0, "坏帧不派发");
	CHECK(g_ack.count == 0, "坏应答不得清待应答");
	CHECK(rx_path_stat()->crc_err_cnt == 1u, "CRC 错应计 1 次");

	/* 9.5 未注册应答回调也不能崩 */
	rx_path_init();
	memset(&g_ack, 0, sizeof(g_ack));
	rx_path_set_ack_cb(NULL);
	CHECK(rx_path_push(ack01, sizeof(ack01)) == sizeof(ack01), "push 应全部收下");
	CHECK(rx_path_poll(on_cmd) == 1, "未注册应答回调仍应统计");
	CHECK(rx_path_stat()->ack_cnt == 1u, "ack_cnt 仍应加 1");
}


int main(void)
{
	test_single();
	test_sticky3();
	test_half();
	test_bad_middle();
	test_garbage();
	test_overflow();
	test_null_cb();
	test_lone_head();
	test_ack_path();

	printf("\n===== PASS %d / FAIL %d =====\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}
