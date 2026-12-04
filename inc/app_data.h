/* =========================================================================
 * app_data.h  ——  应用层全局状态缓存 + 组包工具
 * 责任人：成员丙（应用层与集成）
 *
 * 设计约束（来自《RK3506 协议层交接文档》）：
 *   1. §5.1  seq（生命信号）由协议层独占递增，本文件【不再】提供 seq_no 字段。
 *   2. §6.1  协议层 payload 是 2 字节整数 + 缩放系数，本缓存同样只存整数，
 *            不使用 float，避免类型不一致导致上位机显示乱码。
 *   3. 所有字段的主机字节序存储，组包时由 put_xxx_be() 统一转大端。
 *   4. 跨线程读写必须持 g_status_lock（sysinfo 写 / 收线程回调写 / 主线程读）。
 * ========================================================================= */
#pragma once

#ifndef __APP_DATA_H__
#define __APP_DATA_H__

#include <stdint.h>
#include <pthread.h>

/* ------------------------------------------------------------------ *
 * 枚举
 * ------------------------------------------------------------------ */

/* 背光亮度档位：0 = 关闭，1~5 对应 20%/40%/60%/80%/100% 占空比 */
typedef enum {
    BL_LEVEL_OFF = 0,
    BL_LEVEL_20  = 1,
    BL_LEVEL_40  = 2,
    BL_LEVEL_60  = 3,
    BL_LEVEL_80  = 4,
    BL_LEVEL_100 = 5
} bl_level_t;

/* 开关状态 */
typedef enum { SWITCH_OFF = 0, SWITCH_ON = 1 } switch_state_t;

/* 无触摸事件时坐标填充的预留值 */
#define TOUCH_COORD_INVALID   0xFFFFu

/* 背光“开启”时若当前档位为 0，默认点亮的档位（交接文档 §4.1 示例取 3 档） */
#define BL_LEVEL_DEFAULT      BL_LEVEL_60

/* ------------------------------------------------------------------ *
 * 调度参数（交接文档 §4.2：单一 100ms 基准节拍 + 计数分频）
 * ------------------------------------------------------------------ */
#define BASE_TICK_MS        100u    /* 主循环基准节拍            */
#define PERIOD_STATUS_MS    500u    /* 0x01 扩展坞状态报文周期   */
#define PERIOD_ENV_MS       1000u   /* 0x21 环境感知报文周期     */

#define TICKS_PER_STATUS    (PERIOD_STATUS_MS / BASE_TICK_MS)   /* 5  */
#define TICKS_PER_ENV       (PERIOD_ENV_MS / BASE_TICK_MS)      /* 10 */

/* ------------------------------------------------------------------ *
 * 全局状态缓存
 * ------------------------------------------------------------------ *
 * 说明：本结构体是“业务语义缓存”，字段与 payload 偏移不一一对应；
 *       真正的字节布局固化在 app_payload.h 里，由 app_task.c 负责搬运。
 * ------------------------------------------------------------------ */
typedef struct {

    /* ============ 0x01 扩展坞状态 ============ */

    /* 系统时间缓存（Unix 秒）。上报时拆成年、月、日、时、分、秒。 */
    uint32_t sys_time_sec;

    /* CPU 利用率：0~100 百分比整数 */
    uint8_t  cpu_usage;

    /* 内存使用率：0~100 百分比整数 */
    uint8_t  mem_usage_pct;

    /* 磁盘使用率：0~100 百分比整数 */
    uint8_t  disk_usage_pct;

    /* 心跳阈值：单位秒（上位机界面“心跳阈值：1秒”） */
    uint16_t heartbeat_sec;

    /* 背光开关状态回读（0 关 / 1 开） */
    switch_state_t bl_power;

    /* 背光亮度档位回读（0~5） */
    bl_level_t     bl_level;

    /* 蜂鸣器开关状态回读（0 关 / 1 开） */
    switch_state_t beep_on;

    /* 按键状态：本板无独立按键硬件，固定填 0（0 松开 / 1 按下） */
    uint8_t  key5_pressed;
    uint8_t  keyf_pressed;

    /* 电池余量百分比：本板无电量计，固定填 0 */
    uint8_t  battery_pct;

    /* 灯光状态（0 关 / 1 开）：跟随背光 */
    uint8_t  light_state;

    /* ============ 0x21 环境感知 ============ *
     * 本板实际只有 tsc2046 触摸，其余传感器未接入，保持 0。
     * 全部按“协议缩放后的整数”存，不用 float（交接文档 §6.1）。 */

    int16_t  temp_x256;     /* 温度：℃ × 256        */
    uint16_t humi_x256;     /* 湿度：%RH × 256       */
    uint16_t press_x10;     /* 大气压强：hPa × 10    */
    int16_t  alti_x10;      /* 海拔高度：m × 10      */
    uint16_t o2_x10;        /* 氧气浓度：%VOL × 10   */
    uint16_t co_x10;        /* 一氧化碳：ppm × 10    */
    uint16_t h2s_x10;       /* 硫化氢：ppm × 10      */
    uint16_t ch4_x10;       /* 甲烷：%LEL × 10       */

    /* 触摸坐标：0 ~ 屏宽-1；无触摸时为 TOUCH_COORD_INVALID */
    uint16_t touch_x;
    uint16_t touch_y;

    /* 罗盘航向角：度 × 10；comp_valid：0 无效 / 1 有效 */
    int16_t  comp_x10;
    uint8_t  comp_valid;

    /* 照明灯 / 声光报警器状态（0 关 / 1 开）：本板无此硬件，保持 0 */
    uint8_t  illum_on;
    uint8_t  alarm_red;
    uint8_t  alarm_yellow;
    uint8_t  alarm_green;
    uint8_t  alarm_buzzer;

    /* ============ 内部管理（不参与组包） ============ */

    /* 最近一次更新的单调时钟毫秒值，仅用于调试与超时判断 */
    uint64_t last_update_ms;

} g_status_t;

/* 全局唯一实例与互斥锁（定义在 app_task.c） */
extern g_status_t g_status;
extern pthread_mutex_t g_status_lock;

#define STATUS_LOCK()    pthread_mutex_lock(&g_status_lock)
#define STATUS_UNLOCK()  pthread_mutex_unlock(&g_status_lock)

/* ------------------------------------------------------------------ *
 * 大端组包工具（只允许应用层组包时使用，协议层不感知业务字段）
 * 返回值均为“写入后的下一个位置”，便于链式填充。
 * ------------------------------------------------------------------ */
static inline uint8_t *put_u8(uint8_t *p, uint8_t v)
{
    *p = v;
    return p + 1;
}

static inline uint8_t *put_u16_be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v);
    return p + 2;
}

static inline uint8_t *put_u32_be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
    return p + 4;
}

static inline uint8_t *put_i16_be(uint8_t *p, int16_t v)
{
    return put_u16_be(p, (uint16_t)v);
}

/* 按固定偏移写入（payload 布局固化后用这个，最不容易写错） */
static inline void put_u16_at(uint8_t *buf, uint16_t off, uint16_t v)
{
    buf[off]     = (uint8_t)(v >> 8);
    buf[off + 1] = (uint8_t)(v);
}

static inline void put_u32_at(uint8_t *buf, uint16_t off, uint32_t v)
{
    buf[off]     = (uint8_t)(v >> 24);
    buf[off + 1] = (uint8_t)(v >> 16);
    buf[off + 2] = (uint8_t)(v >> 8);
    buf[off + 3] = (uint8_t)(v);
}

static inline void put_u8_at(uint8_t *buf, uint16_t off, uint8_t v)
{
    buf[off] = v;
}

#endif /* __APP_DATA_H__ */
