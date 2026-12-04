/**
 * @file    board.c
 * @brief   RK3506 环境感知模块 —— 驱动层统一接口（初始化 + sysfs 公共读写）
 * @note    接口版本 v1.1，与 board.h 配套
 *          平台：vanxoak-hd-rk3506g-hmi-nand-v1，Linux 6.1.118
 *
 * 本文件只做两件事，具体的三路硬件分别在三个文件里：
 *
 *   pwm_bl.c   PWM 背光    /sys/class/backlight/<name>/brightness
 *   beep.c     GPIO 蜂鸣器 /sys/class/gpio/gpio24/value
 *   touch.c    SPI 触摸    /dev/tsc2046（本组自写的 tsc2046_spi.ko）
 *
 *   这里剩下的是：
 *     1) board.h 里 bd_init / bd_deinit 的实现 —— 按顺序把三路拉起来，
 *        某一路失败不影响其它路，返回值只用于记录（应用层不因此退出）；
 *     2) sysfs 的公共读写 —— 三个 .c 都要用，所以实现放这里，
 *        声明在 src/board_internal.h（不进 inc/，因为不是对外接口）；
 *     3) key_simulate —— 写 /dev/keypad，由 kernel/key_input.ko 转成
 *        标准 input 事件（备选功能，SRS 第 3.1 节）。
 *
 * 关于 sysfs 的读写方式：
 *   sysfs 文件**不支持 pwrite/pread**（偏移语义和普通文件不同），
 *   所以这里一律「open → write → close」，不做 fd 缓存。
 *   背光和蜂鸣器的改动频率都很低，每次开一次文件的开销可以忽略。
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

#include "board_internal.h"

/* ---------------- 内部状态 ---------------- */

static int  g_inited = 0;

/* ---------------- sysfs 公共读写 ---------------- */

int sysfs_write_str(const char *path, const char *s)
{
	int fd;
	ssize_t n, len = (ssize_t)strlen(s);

	fd = open(path, O_WRONLY);
	if (fd < 0)
		return BD_ERR_IO;

	n = write(fd, s, (size_t)len);
	close(fd);

	return (n == len) ? BD_OK : BD_ERR_IO;
}

int sysfs_write_int(const char *path, int v)
{
	char buf[24];

	snprintf(buf, sizeof(buf), "%d", v);
	return sysfs_write_str(path, buf);
}

int sysfs_read_int(const char *path, int *out)
{
	int fd;
	char buf[32];
	ssize_t n;

	fd = open(path, O_RDONLY);
	if (fd < 0)
		return BD_ERR_IO;

	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);

	if (n <= 0)
		return BD_ERR_IO;

	buf[n] = '\0';
	*out = atoi(buf);
	return BD_OK;
}

/* ---------------- 按键模拟 ---------------- */

/* /dev/keypad 是 kernel/key_input.ko 注册的 misc 设备：
 *   写 2 字节 [键码, 值] → input_report_key() → evdev → /dev/input/eventN
 * 键码用 linux/input-event-codes.h 的数值，模块只放行下面这两个。 */
#define KEYPAD_DEV      "/dev/keypad"
#define KEYCODE_5       6      /* KEY_5 */
#define KEYCODE_F       33     /* KEY_F */

int key_simulate(int key, int pressed)
{
	unsigned char buf[2];
	int fd, n;

	if (key != BD_KEY_5 && key != BD_KEY_F)
		return BD_ERR_PARAM;

	buf[0] = (key == BD_KEY_5) ? KEYCODE_5 : KEYCODE_F;
	buf[1] = pressed ? 1 : 0;

	fd = open(KEYPAD_DEV, O_WRONLY);
	if (fd < 0) {
		/* 模块没加载。这属于「本平台当前不可用」，不是读写错误：
		 * 上层据此可以静默跳过按键功能，而不会以为硬件坏了。 */
		return BD_ERR_NOTSUP;
	}

	n = (int)write(fd, buf, sizeof(buf));
	close(fd);

	return (n == (int)sizeof(buf)) ? BD_OK : BD_ERR_IO;
}

/* ---------------- 初始化 / 反初始化 ---------------- */

int bd_init(void)
{
	int ret, err = BD_OK;

	if (g_inited)
		return BD_OK;

	/* 1. 背光 */
	ret = bl_init();
	if (ret != BD_OK && err == BD_OK)
		err = ret;

	/* 2. 蜂鸣器 */
	ret = beep_init();
	if (ret != BD_OK && err == BD_OK)
		err = ret;

	/* 3. 触摸 */
	ret = touch_init();
	if (ret != BD_OK && err == BD_OK)
		err = ret;

	g_inited = 1;

#if BD_DEFAULT_OFF
	/* FR-PWM-004 / FR-GPIO-003：上电默认背光与蜂鸣器都关闭 */
	bl_off();
	beep_off();
#endif

	/* 三路都失败才算彻底失败；只缺一路仍然返回失败，但其余接口可用 */
	return err;
}

void bd_deinit(void)
{
	if (!g_inited)
		return;

	/* 恢复到上电默认状态 */
	bl_off();
	beep_off();
	touch_close();

	g_inited = 0;
}
