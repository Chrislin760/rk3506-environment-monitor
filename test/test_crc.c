/* project/test/test_crc.c —— CRC 全范围交叉对拍
 *
 * 计划书 3.3.2 第 4 条要求：CRC8 与 CRC16 的实现结果与独立脚本逐组比对，
 * 覆盖全部字节取值范围，避免「自算自校」的假通过。
 *
 * 数据来源：tools/ref_crc.py --emit 生成的 crc_vectors.h，
 * 参考值由 Python 另写一遍算法算出，与 src/crc.c 不共享任何代码。
 * 若 C 实现与参考实现同时算错，才会「假通过」——两套独立代码同错一处的概率可忽略。
 */
#include <stdio.h>
#include "crc.h"
#include "crc_vectors.h"

static int g_pass = 0;
static int g_fail = 0;

int main(void)
{
	size_t	 i;
	unsigned bad8 = 0;
	unsigned bad16 = 0;

	printf("[1] 全范围对拍（%u 组向量）\n", (unsigned)VEC_N);

	for (i = 0; i < VEC_N; ++i) {
		uint8_t	 c8	 = crc8(VEC_PTR(i), VEC[i].n);
		uint16_t c16 = crc16_modbus(VEC_PTR(i), VEC[i].n);

		if (c8 == VEC[i].c8) {
			++g_pass;
		} else {
			++g_fail;
			++bad8;
			if (bad8 <= 5)		/* 只打前 5 条，避免刷屏 */
				printf("	[FAIL] #%u len=%u crc8	期望 0x%02X 实得 0x%02X\n",
					   (unsigned)i, VEC[i].n, (unsigned)VEC[i].c8, (unsigned)c8);
		}

		if (c16 == VEC[i].c16) {
			++g_pass;
		} else {
			++g_fail;
			++bad16;
			if (bad16 <= 5)
				printf("	[FAIL] #%u len=%u crc16 期望 0x%04X 实得 0x%04X\n",
					   (unsigned)i, VEC[i].n, (unsigned)VEC[i].c16, (unsigned)c16);
		}
	}

	/* 覆盖度自证：单字节 256 种必须全在向量里 */
	printf("[2] 覆盖度\n");
	{
		unsigned seen = 0;
		unsigned b;

		for (b = 0; b < 256; ++b) {
			for (i = 0; i < VEC_N; ++i) {
				if (VEC[i].n == 1 && VEC_DATA[VEC[i].off] == (unsigned char)b) {
					++seen;
					break;
				}
			}
		}
		if (seen == 256)
			++g_pass;
		else {
			++g_fail;
			printf("	[FAIL] 单字节向量只覆盖了 %u/256 个取值\n", seen);
		}
		printf("	单字节取值覆盖 %u/256，向量总数 %u 组\n", seen, (unsigned)VEC_N);
	}

	printf("\n===== PASS %d / FAIL %d =====\n", g_pass, g_fail);
	return g_fail == 0 ? 0 : 1;
}
