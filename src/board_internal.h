/**
 * @file    board_internal.h
 * @brief   board.c 与 pwm_bl.c / beep.c / touch.c 之间的内部约定
 *
 * 为什么放在 src/ 而不是 inc/：
 *   inc/ 只放**对外接口**（board.h 给应用层、tsc2046_uapi.h 给内核与用户态）。
 *   这个头文件里的东西只有驱动层自己用，对外一概不暴露。
 *
 * 拆分依据（任务书 表3-1 驱动层交付物）：
 *   pwm_bl.c   PWM 背光驱动
 *   beep.c     GPIO 蜂鸣器驱动
 *   touch.c    SPI 触摸采集
 *   board.c    统一接口层：bd_init / bd_deinit + sysfs 公共读写
 */

#ifndef BOARD_INTERNAL_H
#define BOARD_INTERNAL_H

#include <stdint.h>

#include "board.h"

/* 初始化时是否按需求把背光和蜂鸣器都置为关闭（FR-PWM-004 / FR-GPIO-003）。
 * 调驱动时嫌黑屏碍事，把这个改成 0 即可。 */
#define BD_DEFAULT_OFF   1

/* ---- 三路各自的初始化 / 收尾，只由 board.c 的 bd_init、bd_deinit 调用 ---- */

int  bl_init(void);       /* pwm_bl.c：在 /sys/class/backlight 下定位设备 */
void bl_off(void);        /* pwm_bl.c：亮度写 0 */
int  beep_init(void);     /* beep.c  ：export GPIO 并设成输出 */
void beep_off(void);      /* beep.c  ：蜂鸣器关 */
int  touch_init(void);    /* touch.c ：打开 /dev/tsc2046 */
void touch_close(void);   /* touch.c ：关闭设备 */

/* ---- sysfs 公共读写（实现在 board.c，三路共用）----
 *
 * 为什么统一走这三个函数：sysfs 文件**不支持 pwrite/pread**（偏移语义和
 * 普通文件不同），所以一律「open → write → close」，不做 fd 缓存。
 * 背光和蜂鸣器的改动频率都很低，每次开一次文件的开销可以忽略。 */

int sysfs_write_str(const char *path, const char *s);
int sysfs_write_int(const char *path, int v);
int sysfs_read_int(const char *path, int *out);

#endif /* BOARD_INTERNAL_H */
