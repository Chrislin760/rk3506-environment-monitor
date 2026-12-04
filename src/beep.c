/**
 * @file    beep.c
 * @brief   GPIO 蜂鸣器驱动（用户态，走 /sys/class/gpio）
 * @note    对应任务书 表3-1 驱动层交付物「beep.c」
 *          平台：vanxoak-hd-rk3506g-hmi-nand-v1，Linux 6.1.118
 *
 * 实现路径：
 *   /sys/class/gpio/gpio24/value
 *   GPIO0_D0 = bank0*32 + (D-'A')*8 + 0 = 24，高电平响。
 *
 * 为什么用 GPIO0_D0：
 *   dts 里原本有个 gpio-leds 节点占着这一脚，已在阶段 A 关掉，
 *   否则 export 会失败（-EBUSY）。详见 dts/rk3506-board-changes.dtsi。
 *
 * 为什么 export 之后要 usleep：
 *   export 只是让内核去建 gpio24/ 目录，节点是异步出现的，
 *   立刻 access 会有概率看不到。
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "board_internal.h"

#define GPIO_DIR         "/sys/class/gpio"

#define BEEP_GPIO_PIN    24             /* GPIO0_D0 */
#define BEEP_ACTIVE_HIGH 1              /* 高电平响 */

/* ---------------- 内部状态 ---------------- */

static char g_beep_value_path[64];
static int  g_beep_ready  = 0;

/* ---------------- 初始化 ---------------- */

int beep_init(void)
{
	char dir_path[64];
	char p[80];

	snprintf(dir_path, sizeof(dir_path), GPIO_DIR "/gpio%d", BEEP_GPIO_PIN);

	if (access(dir_path, F_OK) != 0) {
		if (sysfs_write_int(GPIO_DIR "/export", BEEP_GPIO_PIN) != BD_OK) {
			fprintf(stderr,
				"[beep] export gpio%d 失败，通常是被别的节点占着"
				"（查 dts 里的 gpio-leds）\n", BEEP_GPIO_PIN);
			return BD_ERR_IO;
		}

		/* export 之后节点是内核异步建的，给它 100ms */
		usleep(100 * 1000);
		if (access(dir_path, F_OK) != 0) {
			fprintf(stderr, "[beep] export 后仍看不到 %s\n", dir_path);
			return BD_ERR_IO;
		}
	}

	snprintf(p, sizeof(p), "%s/direction", dir_path);
	if (sysfs_write_str(p, "out") != BD_OK) {
		fprintf(stderr, "[beep] 写 %s 失败\n", p);
		return BD_ERR_IO;
	}

	snprintf(g_beep_value_path, sizeof(g_beep_value_path), "%s/value", dir_path);
	if (access(g_beep_value_path, W_OK) != 0) {
		fprintf(stderr, "[beep] %s 不可写\n", g_beep_value_path);
		return BD_ERR_IO;
	}

	g_beep_ready = 1;
	return BD_OK;
}

void beep_off(void)
{
	if (g_beep_ready)
		beep_set(0);
}

/* ---------------- 对外接口 ---------------- */

int beep_set(int on)
{
	if (!g_beep_ready)
		return BD_ERR_NOINIT;

	return sysfs_write_int(g_beep_value_path, on ? BEEP_ACTIVE_HIGH : !BEEP_ACTIVE_HIGH);
}

int beep_get(uint8_t *on)
{
	int v;

	if (!g_beep_ready)
		return BD_ERR_NOINIT;

	if (sysfs_read_int(g_beep_value_path, &v) != BD_OK)
		return BD_ERR_IO;

	if (on)
		*on = (v == BEEP_ACTIVE_HIGH) ? 1 : 0;

	return BD_OK;
}
