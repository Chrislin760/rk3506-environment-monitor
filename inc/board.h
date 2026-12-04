/**
 * @file    board.h
 * @brief   RK3506 环境感知模块 —— 底层驱动统一接口
 * @note    接口版本 v1.1（成员：马玉林 / 驱动层）
 *          v1.1 只更新注释与实现路径说明，**函数签名与 v1.0 完全一致**，
 *          梁晋杰、邓佳豪按 v1.0 写的调用代码不需要改。
 *
 * 设计原则：
 *   1) 协议层与应用层**只看到本文件的函数**，不直接碰 sysfs / ioctl / 设备节点。
 *      驱动内部是写内核模块还是直接操作 /sys/class/pwm，上层不关心。
 *   2) 返回值统一：0 成功，负值为错误码。
 *   3) 每个函数都要能在“脱开协议层”的情况下自测：
 *      写个小程序调这几个接口，用万用表 / evtest / sysfs 观察结果即可。
 *
 * 本板（vanxoak-hd-rk3506g-hmi-nand-v1 / Linux 6.1.118）实际实现路径：
 *   背光  /sys/class/backlight/<name>/brightness   内核 pwm-backlight
 *   蜂鸣  /sys/class/gpio/gpio24/value             GPIO0_D0，高电平响
 *   触摸  /dev/tsc2046                             tsc2046_spi.ko（本组自写 SPI 驱动）
 *
 * 谁来实现它（本文件只有声明，不含一行可执行代码）：
 *   code/src/board.c            统一接口层：bd_init / bd_deinit / sysfs / 按键
 *   code/src/pwm_bl.c           PWM 背光
 *   code/src/beep.c             GPIO 蜂鸣器
 *   code/src/touch.c            SPI 触摸（读 /dev/tsc2046）
 *   code/kernel/tsc2046_spi.c   内核模块，产出 /dev/tsc2046
 *   code/kernel/key_input.c     内核模块，产出具 /dev/keypad 与 input 设备
 *   code/test/hwtest.c          自测程序
 *
 * 对应需求条目：
 *   背光   FR-PWM-001 ~ FR-PWM-004
 *   蜂鸣器 FR-GPIO-001 ~ FR-GPIO-003
 *   触摸   FR-SPI-001 ~ FR-SPI-004
 *   异常   EXP-005（触摸读取失败）、EXP-006（PWM/GPIO 调用失败）
 */

#ifndef BOARD_H
#define BOARD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 统一错误码 ---- */
#define BD_OK             0
#define BD_ERR_PARAM    (-1)   /* 参数超出范围 */
#define BD_ERR_IO       (-2)   /* 设备节点读写失败 */
#define BD_ERR_NOTSUP   (-3)   /* 平台不支持该操作 */
#define BD_ERR_NOINIT   (-4)   /* 未初始化 */

/* ---- 亮度档位：1~5 对应 20% / 40% / 60% / 80% / 100% ---- */
#define BD_BL_LEVEL_MIN   1
#define BD_BL_LEVEL_MAX   5

/* ---- 触摸返回值约定 ----
 *   BD_OK        ( 0) 有新坐标
 *   BD_TOUCH_NONE( 1) 自上次读取后无新触摸
 *   负值               错误码（BD_ERR_xxx）
 *
 * 无触摸用正数而非负数，是为了不与 BD_ERR_PARAM(-1) 撞值：
 * 调用方统一用“ret < 0 判错误、ret > 0 判无数据”来分流，逻辑不会含糊。
 */
#define BD_TOUCH_NONE   1
/* ---- 触摸坐标上限（协议规定 0~2047，不是屏幕像素分辨率）---- */
#define BD_TOUCH_MAX    2047

/**
 * @brief 驱动层初始化：定位背光设备、导出蜂鸣器 GPIO、打开触摸字符设备
 * @return BD_OK 或负值；某一路失败时其余接口仍可用，返回值只需记录
 * @note  上电默认状态：背光关闭、蜂鸣器关闭（对应 FR-GPIO-003）
 */
int bd_init(void);

/** @brief 反初始化，恢复到上电默认状态 */
void bd_deinit(void);

/* =====================================================================
 * 一、PWM 背光（FR-PWM-001 ~ 004）
 * ===================================================================== */

/**
 * @brief 背光开关
 * @param on  1 开启（恢复上次档位）, 0 关闭（占空比 0）
 * @note  关闭时 PWM 必须输出 0 占空比，而不是只关掉使能（FR-PWM-004）
 */
int bl_power(int on);

/**
 * @brief 设置亮度档位
 * @param level  1~5 → 20/40/60/80/100%
 * @note  设置档位会同时打开背光（档位隐含“亮着”）
 */
int bl_set_level(int level);

/**
 * @brief 读回当前状态，供 0x01 之外的查询使用
 * @param on     输出：0/1，可为 NULL
 * @param level  输出：1~5，可为 NULL
 */
int bl_get(uint8_t *on, uint8_t *level);

/* =====================================================================
 * 二、GPIO 蜂鸣器（FR-GPIO-001 ~ 003）
 * =====================================================================
 * 【待确认】下行协议 0x03 的功能说明写的是“蜂鸣器开关、呼吸灯”。
 *   如果确实要做呼吸灯效果，本接口要改成 PWM 渐变实现，
 *   工作量比 GPIO 高低电平大一个量级，开工前必须先跟老师确认。
 */
int beep_set(int on);
int beep_get(uint8_t *on);

/* =====================================================================
 * 三、SPI 触摸（FR-SPI-001 ~ 004）
 * =====================================================================
 * 【实现路径】不用内核自带的 ads7846，自己写 SPI 字符设备驱动：
 *   dts 里把 touchscreen@0 的 compatible 从 "ti,tsc2046" 改成 "mylab,tsc2046"，
 *   ads7846 就匹配不上，tsc2046_spi.ko 接管，生成 /dev/tsc2046。
 *   驱动内部：pen-down 下降沿中断触发采样，按下期间每 20ms 刷新一次，
 *   每次采样做两次 SPI 传输（PD=00 时第一次是唤醒，结果不可信）。
 *   返回的是**原始 12 位 AD 值 0~4095**，右移一位正好是 0~2047。
 */

/**
 * @brief 取最新一次触摸坐标
 * @param x  输出：X 坐标 0~2047，不可为 NULL
 * @param y  输出：Y 坐标 0~2047，不可为 NULL
 * @return  BD_OK (0)          有新坐标（每次新触摸只返回一次，避免重复上报）
 *          BD_TOUCH_NONE (1)  自上次读取后无新触摸，调用方保持上次值或填预留值
 *          负值               错误码；读取失败返回 BD_ERR_IO，坐标填 0
 * @note   内部以 O_NONBLOCK 方式 read() /dev/tsc2046 取一个 struct tsc_report，
 *         无数据时返回 -EAGAIN，这里翻译成 BD_TOUCH_NONE（不是错误）。
 * @note   换算：驱动给的是原始 12 位 AD 值 0~4095，协议要的是 0~2047，
 *         因此直接右移一位：x = raw >> 1。全程无除法、无浮点。
 * @note   坐标恒为非负，可直接赋给 app_env_t 的 x/y（uint16_t），不做符号判断。
 * @note   读取失败时持续返回 BD_ERR_IO，不得崩溃（EXP-005）。
 */
int touch_get(int16_t *x, int16_t *y);

/**
 * @brief 读取触摸采样源的上限，用于把原始值映射到协议的 0~2047
 * @param xmax 输出：X 方向最大原始值，可为 NULL
 * @param ymax 输出：Y 方向最大原始值，可为 NULL
 * @note  B 方案（本组自写 SPI 驱动直读 tsc2046）固定返回 4095 / 4095。
 *        若日后退回内核 ads7846 + evdev 方案，返回的是 dts 里
 *        ti,x-max / ti,y-max 配的 8000 / 4800。
 *        调用方按 target = raw * 2047 / max 换算，两种方案都通用；
 *        当前 4095 恰好满足 target = raw >> 1。
 */
int touch_get_range(int *xmax, int *ymax);

/* =====================================================================
 * 四、INPUT 子系统按键模拟（备选，SRS 第 3.1 节）
 * =====================================================================
 * 本板没有独立物理按键，内核也没开 CONFIG_INPUT_UINPUT，所以「模拟按键」
 * 的落地方式是：自写 kernel/key_input.ko 注册一个标准 input 设备
 * （名字 rk3506-keypad，能力位图里只有 KEY_5 和 KEY_F），用户态写
 * /dev/keypad 两个字节即可注入一次按下 / 松开。事件走的是内核 input
 * 子系统 → evdev → /dev/input/eventN，跟插一个真键盘完全等价。
 *
 * SRS 表 3-1 该行的要求是「模拟实现 KEY_5、KEY_F 定时按下、松开」，
 * 定时由 test/hwtest.c 的 key 子命令负责，本接口只做单次注入。
 */
#define BD_KEY_5   0
#define BD_KEY_F   1

/**
 * @brief 注入一次按键事件
 * @param key      BD_KEY_5 或 BD_KEY_F
 * @param pressed  1 按下，0 松开
 * @return BD_OK / BD_ERR_PARAM（键号非法）/ BD_ERR_NOTSUP（/dev/keypad 不存在，
 *         即 key_input.ko 未加载，属可选项缺失）/ BD_ERR_IO（写失败）
 */
int key_simulate(int key, int pressed);

#ifdef __cplusplus
}
#endif

#endif /* BOARD_H */
