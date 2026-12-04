/* =========================================================================
 * app_task.h  ——  应用层业务接口（成员丙对外提供）
 *
 * 职责边界：
 *   · 本模块负责“38 字节 payload 的字段填充”与“下行指令的业务响应”
 *   · 不负责串口收发（乙）、不负责硬件寄存器（甲）
 * ========================================================================= */
#pragma once

#ifndef __APP_TASK_H__
#define __APP_TASK_H__

#include <stddef.h>
#include <stdint.h>

#include "app_data.h"

/* ------------------------------------------------------------------ *
 * 生命周期
 * ------------------------------------------------------------------ */

/* 初始化全局缓存与互斥锁（必须先于任何 STATUS_LOCK / payload 填充调用） */
void app_data_init(void);

/* ------------------------------------------------------------------ *
 * 下行指令回调（注册给协议层：proto_on_down_cmd(app_on_down_cmd)）
 *
 * 签名必须与 protocol.h 的 proto_down_cb_t 完全一致：
 *   void (*)(uint8_t func, const uint8_t *data, size_t len)
 *
 * 约束（交接文档 §5.3）：
 *   · 回调里只做硬件动作 + 更新缓存，【不要】调用 proto_send
 *   · data 只在回调期间有效，需要留存请自己拷贝
 *   · 不要 sleep / 不要做长耗时 IO
 * ------------------------------------------------------------------ */
void app_on_down_cmd(uint8_t func, const uint8_t *data, size_t len);

/* Handle a complete remote-control key frame from the STM32. */
void app_on_ir_key(uint8_t code);
void app_on_env_sample(int temperature_c, int humidity_pct);
void app_on_env_unavailable(void);
/* Called by the main loop after updating the environmental reading. */
void app_request_env_report(void);

/* ------------------------------------------------------------------ *
 * payload 填充（各填正好 APP_UP_DATA_LEN = 38 字节）
 * 调用方必须保证 buf 至少有 38 字节空间
 * ------------------------------------------------------------------ */
void app_fill_status(uint8_t *payload);   /* 0x01 扩展坞状态 */
void app_fill_env(uint8_t *payload);      /* 0x21 环境感知   */

/* ------------------------------------------------------------------ *
 * 上报（内部完成填充 + 调 proto_send，返回 proto_send 的返回值）
 * ------------------------------------------------------------------ */
int app_send_status(void);                /* 发送 MSG_STATUS(0x01) */
int app_send_env(void);                   /* 发送 MSG_ENV(0x21)    */

/* ------------------------------------------------------------------ *
 * 定时节拍处理：由 main 的主循环按 100ms 节拍调用。
 *   tick % 5  == 0 -> 刷新 sysinfo + 发 0x01
 *   0x21 与心跳错开。读数变化时优先上报，平稳时每秒发送一次。
 * ------------------------------------------------------------------ */
void app_tick(unsigned int tick);

#endif /* __APP_TASK_H__ */
