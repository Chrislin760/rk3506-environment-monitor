/**
 * @file    pwm_bl.c
 * @brief   PWM 背光驱动（用户态，走 /sys/class/backlight）
 * @note    对应任务书 表3-1 驱动层交付物「pwm_bl.c」
 *          平台：vanxoak-hd-rk3506g-hmi-nand-v1，Linux 6.1.118
 *
 * 实现路径：
 *   /sys/class/backlight/<name>/brightness
 *   内核 pwm-backlight 驱动，pwm@ff932000 通道 0，周期 25000ns。
 *   dts 里 brightness-levels 改成 6 档后，写 0~5 就是 0/20/40/60/80/100%。
 *
 * 为什么不写死设备名：
 *   <name> 由 dts 里节点的 label 决定，换板子就会变，所以 bl_init()
 *   运行时在 /sys/class/backlight 下扫一遍，找第一个有 brightness 的。
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>

#include "board_internal.h"

#define BL_CLASS_DIR     "/sys/class/backlight"

/* ---------------- 内部状态 ---------------- */

static char g_bl_bright_path[128];      /* .../brightness      */
static char g_bl_max_path[128];         /* .../max_brightness  */
static int  g_bl_max      = 0;
static int  g_bl_level    = 5;          /* 上一次设定的档位，1~5 */
static int  g_bl_ready    = 0;

/* ---------------- 初始化 ---------------- */

/**
 * 在 /sys/class/backlight 下找第一个可用设备，拼出两个路径。
 *
 * 注意 readdir 返回的 d_name 指向目录流内部缓冲区，
 * closedir 之后就无效了，必须先拷出来再关。
 */
int bl_init(void)
{
	DIR *dir;
	struct dirent *de;
	char name[64];
	char p[128];
	int found = 0;

	dir = opendir(BL_CLASS_DIR);
	if (!dir) {
		fprintf(stderr, "[pwm_bl] 打不开 %s\n", BL_CLASS_DIR);
		return BD_ERR_NOTSUP;
	}

	while ((de = readdir(dir)) != NULL) {
		if (de->d_name[0] == '.')
			continue;

		snprintf(p, sizeof(p), BL_CLASS_DIR "/%s/brightness", de->d_name);
		if (access(p, F_OK) == 0) {
			snprintf(name, sizeof(name), "%s", de->d_name);  /* 先拷出来 */
			found = 1;
			break;
		}
	}
	closedir(dir);

	if (!found) {
		fprintf(stderr, "[pwm_bl] %s 下没有可用设备\n", BL_CLASS_DIR);
		return BD_ERR_NOTSUP;
	}

	snprintf(g_bl_bright_path, sizeof(g_bl_bright_path),
		 BL_CLASS_DIR "/%s/brightness", name);
	snprintf(g_bl_max_path, sizeof(g_bl_max_path),
		 BL_CLASS_DIR "/%s/max_brightness", name);

	if (sysfs_read_int(g_bl_max_path, &g_bl_max) != BD_OK) {
		fprintf(stderr, "[pwm_bl] 读 %s 失败\n", g_bl_max_path);
		return BD_ERR_IO;
	}

	if (g_bl_max != 5) {
		fprintf(stderr,
			"[pwm_bl] 警告：max_brightness=%d，不是预期的 5。\n"
			"[pwm_bl]       按 dts/rk3506-board-changes.dtsi 把 brightness-levels\n"
			"[pwm_bl]       改成 <0 51 102 153 204 255>，否则 20/40/60/80%% 只能取\n"
			"[pwm_bl]       最接近的档位，验收时占空比对不上。\n",
			g_bl_max);
	}

	g_bl_ready = 1;
	return BD_OK;
}

void bl_off(void)
{
	if (g_bl_ready)
		sysfs_write_int(g_bl_bright_path, 0);
}

/* ---------------- 对外接口 ---------------- */

/**
 * 把 1~5 档换算成 backlight 类能接受的值。
 *   max=5 ：dts 已改成 6 档，档位就是下标，直接返回 level（0/20/40/60/80/100%）
 *   max=7 ：老的 8 档表 <0 4 8 16 32 64 128 255>，只能取最接近的档
 *   其它   ：按比例映射，能亮就行
 */
static int bl_map_level(int level)
{
	static const int tbl8[8] = { 0, 4, 8, 16, 32, 64, 128, 255 };  /* 分母 255 */
	static const int pct[6]  = { 0, 20, 40, 60, 80, 100 };
	int i, best = 0, best_d = -1;

	if (g_bl_max == 5) {
		if (level < 0)
			level = 0;
		if (level > 5)
			level = 5;
		return level;
	}

	if (g_bl_max == 7) {
		for (i = 0; i < 8; i++) {
			int d = tbl8[i] * 100 / 255 - pct[level];
			if (d < 0)
				d = -d;
			if (best_d < 0 || d < best_d) {
				best_d = d;
				best = i;
			}
		}
		return best;
	}

	return (g_bl_max * level + 2) / 5;
}

int bl_power(int on)
{
	if (!g_bl_ready)
		return BD_ERR_NOINIT;

	return sysfs_write_int(g_bl_bright_path, on ? bl_map_level(g_bl_level) : 0);
}

int bl_set_level(int level)
{
	int ret;

	if (!g_bl_ready)
		return BD_ERR_NOINIT;
	if (level < BD_BL_LEVEL_MIN || level > BD_BL_LEVEL_MAX)
		return BD_ERR_PARAM;

	ret = sysfs_write_int(g_bl_bright_path, bl_map_level(level));
	if (ret != BD_OK)
		return ret;

	g_bl_level = level;      /* 设档位隐含「亮着」 */
	return BD_OK;
}

int bl_get(uint8_t *on, uint8_t *level)
{
	int v;

	if (!g_bl_ready)
		return BD_ERR_NOINIT;

	if (sysfs_read_int(g_bl_bright_path, &v) != BD_OK)
		return BD_ERR_IO;

	if (on)
		*on = (v > 0) ? 1 : 0;
	if (level)
		*level = (uint8_t)g_bl_level;

	return BD_OK;
}
