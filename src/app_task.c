/* =========================================================================
 * app_task.c  ——  应用层业务：payload 填充 + 下行指令响应 + 上报调度
 * 责任人：成员丙（应用层与集成）
 *
 * 本文件对上遵守《RK3506 协议层交接文档》的硬约定：
 *   §5.1  payload 里【不再】自增 seq —— seq 归协议层独占
 *   §5.2  payload 长度恒为 UP_DATA_LEN(38)
 *   §5.3  下行回调只做硬件动作，不调 proto_send
 *   §5.4  proto_init 只调一次（在 main.c）
 *         上行字段位置与单位以已通过 PTU 验证的探针为准
 *   §6.4  校时帧 7 字节，注意 tm_year-1900、tm_mon-1
 * ========================================================================= */
/* settimeofday() 属 BSD/默认特性；构建时定义了 -D_XOPEN_SOURCE=600 会把它
 * 屏蔽掉，必须在任何系统头文件之前打开 _DEFAULT_SOURCE。 */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>

#include "app_task.h"
#include "app_payload.h"
#include "history.h"
#include "sysinfo.h"
#include "board.h"
#include "protocol.h"

/* ------------------------------------------------------------------ *
 * 编译期防线：payload 长度必须与协议层一致，否则 proto_send 会直接拒发
 * ------------------------------------------------------------------ */
#if UP_DATA_LEN != APP_UP_DATA_LEN
#error "UP_DATA_LEN 与 APP_UP_DATA_LEN 不一致：payload 布局必须正好 38 字节"
#endif

/* ------------------------------------------------------------------ *
 * 日志（应用层自带，不依赖协议层私有的 log.h；
 * 如果乙的 log.h 已经在别处定义过同名宏，这里不会重复定义）
 * ------------------------------------------------------------------ */
#ifndef APP_LOGI
#define APP_LOGI(...)   do { printf("[APP][I] " __VA_ARGS__);  printf("\n"); } while (0)
#endif
#ifndef APP_LOGW
#define APP_LOGW(...)   do { printf("[APP][W] " __VA_ARGS__);  printf("\n"); } while (0)
#endif
#ifndef APP_LOGE
#define APP_LOGE(...)   do { fprintf(stderr, "[APP][E] " __VA_ARGS__); fprintf(stderr, "\n"); } while (0)
#endif

/* ------------------------------------------------------------------ *
 * 全局状态缓存与互斥锁（唯一的定义处）
 * ------------------------------------------------------------------ */
g_status_t      g_status;
pthread_mutex_t g_status_lock = PTHREAD_MUTEX_INITIALIZER;

/* Serialize hardware commands from the PTU thread and the STM32 serial loop. */
static pthread_mutex_t control_lock = PTHREAD_MUTEX_INITIALIZER;

/* The main loop owns the environmental report schedule. */
#define ENV_REPORT_PHASE (TICKS_PER_STATUS / 2u)
static unsigned last_env_report_tick;
static int env_report_sent;
static int env_report_pending;

/* Access alarm state while holding control_lock. */
#define ALARM_TEMP  1u
#define ALARM_HUM   2u
#define ALARM_PERIOD_TICKS (2000u / BASE_TICK_MS)
#define ALARM_ON_TICKS      (300u / BASE_TICK_MS)
static int temperature_limit;
static int humidity_limit;
static unsigned alarm_flags;
static unsigned alarm_phase;
static int alarm_muted;
static int alarm_beep_on;

static int read_alarm_limit(const char *name, int min, int max, int fallback)
{
    const char *text = getenv(name);
    char *end;
    long value;

    if (text == NULL)
        return fallback;
    value = strtol(text, &end, 10);
    if (end == text || *end != '\0' || value < min || value > max) {
        APP_LOGW("Invalid %s; using %d", name, fallback);
        return fallback;
    }
    return (int)value;
}

/* ================================================================== *
 * 生命周期
 * ================================================================== */

void app_data_init(void)
{
    last_env_report_tick = 0;
    env_report_sent = 0;
    env_report_pending = 0;
    temperature_limit = read_alarm_limit("RK3506_TEMP_LIMIT", 2, 50, 30);
    humidity_limit = read_alarm_limit("RK3506_HUM_LIMIT", 5, 100, 85);
    APP_LOGI("[ALARM] temperature >= %d C, humidity >= %d%% RH",
             temperature_limit, humidity_limit);

    STATUS_LOCK();
    memset(&g_status, 0, sizeof(g_status));

    g_status.sys_time_sec   = (uint32_t)time(NULL);
    g_status.heartbeat_sec  = 2;                 /* 与 PTU 联调探针的心跳字段一致 */
    g_status.bl_power       = SWITCH_OFF;
    g_status.bl_level       = BL_LEVEL_OFF;
    g_status.beep_on        = SWITCH_OFF;
    g_status.light_state    = 0;

    /* 尚无触摸样本时保留内部无效标记，组帧时转换为 0。 */
    g_status.touch_x        = TOUCH_COORD_INVALID;
    g_status.touch_y        = TOUCH_COORD_INVALID;

    /* 其余传感器本板未接入，保持 0 */
    STATUS_UNLOCK();
}

/* ================================================================== *
 * 下行指令：0x01 背光开关
 * ================================================================== */
static void handle_bl_power(const uint8_t *data, size_t len)
{
    int on;
    int need_default_level;

    if (data == NULL || len < 1u) {
        APP_LOGW("0x01 背光开关：数据区长度不足（len=%u）", (unsigned)len);
        return;
    }

    on = (data[0] != 0u) ? 1 : 0;

    /* 先动硬件：失败就绝不改缓存，否则会欺骗上位机 */
    if (bl_power(on) != 0) {
        APP_LOGW("0x01 背光%s失败，状态保持原值", on ? "开启" : "关闭");
        return;
    }

    STATUS_LOCK();
    /* 开背光但当前档位是 0（全暗），按默认档点亮（交接文档 §4.1 示例取 3 档） */
    need_default_level = (on && g_status.bl_level == BL_LEVEL_OFF);
    g_status.bl_power    = on ? SWITCH_ON : SWITCH_OFF;
    g_status.light_state = (uint8_t)g_status.bl_power;
    STATUS_UNLOCK();

    /* 硬件调用必须放在锁外，避免慢速 IO 阻塞其他线程 */
    if (need_default_level) {
        if (bl_set_level((int)BL_LEVEL_DEFAULT) == BD_OK) {
            STATUS_LOCK();
            g_status.bl_level = BL_LEVEL_DEFAULT;
            STATUS_UNLOCK();
        } else {
            APP_LOGW("0x01 恢复默认亮度档失败");
        }
    }

    APP_LOGI("0x01 背光 -> %s", on ? "开" : "关");
}

/* ================================================================== *
 * 下行指令：0x02 亮度调节
 * ================================================================== */
static void handle_bl_level(const uint8_t *data, size_t len)
{
    bl_level_t level;
    int was_off;

    if (data == NULL || len < 1u) {
        APP_LOGW("0x02 亮度调节：数据区长度不足（len=%u）", (unsigned)len);
        return;
    }

    level = (bl_level_t)data[0];
    if (level < BL_LEVEL_OFF || level > BL_LEVEL_100) {
        APP_LOGW("0x02 亮度档位非法：%u（合法 0~5）", (unsigned)data[0]);
        return;
    }

    STATUS_LOCK();
    was_off = (g_status.bl_power == SWITCH_OFF);
    STATUS_UNLOCK();

    /* board.h 的 bl_set_level() 只收 1~5 档，0 档（BL_LEVEL_OFF）走 bl_power(0) */
    {
        int rc = (level == BL_LEVEL_OFF) ? bl_power(0)
                                         : bl_set_level((int)level);
        if (rc != BD_OK) {
            APP_LOGW("0x02 设置亮度档 %u 失败，状态保持原值", (unsigned)level);
            return;
        }
    }

    /* 档位调到 1~5 视为开背光；调到 0 视为关背光 */
    if (level != BL_LEVEL_OFF && was_off) {
        if (bl_power(1) != 0) {
            APP_LOGW("0x02 隐式开背光失败");
        }
    }

    STATUS_LOCK();
    g_status.bl_level = level;
    if (level == BL_LEVEL_OFF) {
        g_status.bl_power    = SWITCH_OFF;
        g_status.light_state = 0;
    } else {
        g_status.bl_power    = SWITCH_ON;
        g_status.light_state = 1;
    }
    STATUS_UNLOCK();

    APP_LOGI("0x02 亮度档 -> %u", (unsigned)level);
}

/* ================================================================== *
 * 下行指令：0x03 蜂鸣器
 * ================================================================== */
static int manual_beep_is_on(void)
{
    int on;

    STATUS_LOCK();
    on = g_status.beep_on == SWITCH_ON;
    STATUS_UNLOCK();
    return on;
}

static void alarm_set_output(int on)
{
    if (on != alarm_beep_on && beep_set(on || manual_beep_is_on()) == BD_OK)
        alarm_beep_on = on;
}

static void alarm_tick(void)
{
    pthread_mutex_lock(&control_lock);
    if (alarm_flags && !alarm_muted) {
        alarm_set_output(alarm_phase < ALARM_ON_TICKS);
        alarm_phase = (alarm_phase + 1u) % ALARM_PERIOD_TICKS;
    } else {
        alarm_set_output(0);
    }
    pthread_mutex_unlock(&control_lock);
}

void app_on_env_sample(int temperature_c, int humidity_pct)
{
    unsigned previous;
    unsigned next = 0;

    pthread_mutex_lock(&control_lock);
    previous = alarm_flags;
    if ((previous & ALARM_TEMP) ? temperature_c > temperature_limit - 2
                               : temperature_c >= temperature_limit)
        next |= ALARM_TEMP;
    if ((previous & ALARM_HUM) ? humidity_pct > humidity_limit - 5
                              : humidity_pct >= humidity_limit)
        next |= ALARM_HUM;

    if ((previous ^ next) & ALARM_TEMP) {
        int active = (next & ALARM_TEMP) != 0;
        history_operation("SYSTEM", active ? "alarm_temp_on" : "alarm_temp_off", temperature_c);
        APP_LOGI("[ALARM] temperature %s: %d C (limit %d C)",
                 active ? "high" : "recovered", temperature_c, temperature_limit);
    }
    if ((previous ^ next) & ALARM_HUM) {
        int active = (next & ALARM_HUM) != 0;
        history_operation("SYSTEM", active ? "alarm_hum_on" : "alarm_hum_off", humidity_pct);
        APP_LOGI("[ALARM] humidity %s: %d%% RH (limit %d%% RH)",
                 active ? "high" : "recovered", humidity_pct, humidity_limit);
    }
    alarm_flags = next;
    if (!previous || !next) {
        alarm_muted = 0;
        alarm_phase = 0;
    }
    pthread_mutex_unlock(&control_lock);
}

void app_on_env_unavailable(void)
{
    pthread_mutex_lock(&control_lock);
    alarm_flags = 0;
    alarm_muted = 0;
    alarm_phase = 0;
    alarm_set_output(0);
    pthread_mutex_unlock(&control_lock);
}

static void handle_beep(const uint8_t *data, size_t len)
{
    int on;

    if (data == NULL || len < 1u) {
        APP_LOGW("0x03 蜂鸣器：数据区长度不足（len=%u）", (unsigned)len);
        return;
    }

    on = (data[0] != 0u) ? 1 : 0;

    if (beep_set(on || alarm_beep_on) != 0) {
        APP_LOGW("0x03 蜂鸣器%s失败，状态保持原值", on ? "开启" : "关闭");
        return;
    }

    STATUS_LOCK();
    g_status.beep_on = on ? SWITCH_ON : SWITCH_OFF;
    STATUS_UNLOCK();

    APP_LOGI("0x03 蜂鸣器 -> %s", on ? "开" : "关");
}

/* ================================================================== *
 * 下行指令：0x04 同步校时
 * 数据区 7 字节：年(2,大端) 月 日 时 分 秒
 * 例：07 EA 0A 18 0F 1D 17 -> 2026-10-24 15:29:23
 * ================================================================== */
static void handle_set_time(const uint8_t *data, size_t len)
{
    struct tm  tm_buf;
    struct timeval tv;
    time_t     ts;
    int        year;

    if (data == NULL || len < 7u) {
        APP_LOGW("0x04 校时：数据区长度不足（需要 7 字节，实际 %u）", (unsigned)len);
        return;
    }

    year = ((int)data[0] << 8) | (int)data[1];
    if (year < 1970 || year > 2200) {
        APP_LOGW("0x04 校时：年份非法 %d", year);
        return;
    }

    memset(&tm_buf, 0, sizeof(tm_buf));
    tm_buf.tm_year  = year - 1900;      /* 坑1：必须 -1900 */
    tm_buf.tm_mon   = (int)data[2] - 1; /* 坑2：必须 -1     */
    tm_buf.tm_mday  = (int)data[3];
    tm_buf.tm_hour  = (int)data[4];
    tm_buf.tm_min   = (int)data[5];
    tm_buf.tm_sec   = (int)data[6];
    tm_buf.tm_isdst = -1;               /* 由系统判断夏令时 */

    if (tm_buf.tm_mon  < 0 || tm_buf.tm_mon  > 11 ||
        tm_buf.tm_mday < 1 || tm_buf.tm_mday > 31 ||
        tm_buf.tm_hour < 0 || tm_buf.tm_hour > 23 ||
        tm_buf.tm_min  < 0 || tm_buf.tm_min  > 59 ||
        tm_buf.tm_sec  < 0 || tm_buf.tm_sec  > 60) {
        APP_LOGW("0x04 校时：时间字段越界 %02u-%02u %02u:%02u:%02u",
                 (unsigned)data[2], (unsigned)data[3],
                 (unsigned)data[4], (unsigned)data[5], (unsigned)data[6]);
        return;
    }

    ts = mktime(&tm_buf);
    if (ts == (time_t)-1) {
        APP_LOGW("0x04 校时：mktime 转换失败");
        return;
    }

    /* 校时只更新 Linux 系统时钟。状态采集继续从系统时钟读取。 */
    tv.tv_sec  = ts;
    tv.tv_usec = 0;
    if (settimeofday(&tv, NULL) != 0) {
        APP_LOGW("0x04 settimeofday 失败：%s", strerror(errno));
        return;
    }

    APP_LOGI("0x04 校时 -> %04d-%02d-%02d %02d:%02d:%02d (ts=%ld)",
             year, (int)data[2], (int)data[3],
             (int)data[4], (int)data[5], (int)data[6], (long)ts);
}

/* ================================================================== *
 * 下行指令总入口（注册给协议层）
 * ================================================================== */
void app_on_down_cmd(uint8_t func, const uint8_t *data, size_t len)
{
    /* 原版 PTU 的“立即停止”实测下发 55 AA 01 00 02 00 00 42。 */
    static const uint8_t ptu_stop_payload[] = { 0x00, 0x02, 0x00, 0x00 };

    pthread_mutex_lock(&control_lock);
    switch (func) {
    case FUNC_BL_POWER:
        if (data != NULL && len == sizeof(ptu_stop_payload) &&
            memcmp(data, ptu_stop_payload, sizeof(ptu_stop_payload)) == 0) {
            history_operation("PTU", "stop", 0);
            alarm_muted = alarm_flags != 0;
            alarm_beep_on = 0;
            handle_beep(data, len);
        } else if (data != NULL && len >= 1u) {
            history_operation("PTU", "backlight_power", data[0]);
        }
        handle_bl_power(data, len);
        break;
    case FUNC_BL_LEVEL:
        if (data != NULL && len >= 1u)
            history_operation("PTU", "brightness", data[0]);
        handle_bl_level(data, len);
        break;
    case FUNC_BEEP:
        if (data != NULL && len >= 1u)
            history_operation("PTU", "buzzer", data[0]);
        handle_beep(data, len);
        break;
    case FUNC_SET_TIME:
        handle_set_time(data, len);
        if (data != NULL && len >= 7u)
            history_operation("PTU", "sync_clock", func);
        break;
    default:
        APP_LOGW("未知下行功能码 0x%02X，已忽略", (unsigned)func);
        break;
    }
    pthread_mutex_unlock(&control_lock);
}

static void ir_key_tap(int key, const char *name)
{
    int rc = key_simulate(key, 1);
    if (rc == BD_OK)
        rc = key_simulate(key, 0);

    if (rc == BD_OK)
        APP_LOGI("[IR] %s press/release", name);
    else
        APP_LOGW("[IR] %s failed (%d); check /dev/keypad", name, rc);
}

void app_on_ir_key(uint8_t code)
{
    uint8_t on, level, value;
    int rc = BD_OK;

    pthread_mutex_lock(&control_lock);
    switch (code) {
    case 0xA2: /* Power */
        history_operation("IR", "backlight_toggle", code);
        rc = bl_get(&on, NULL);
        if (rc == BD_OK) {
            value = !on;
            handle_bl_power(&value, sizeof(value));
        }
        break;
    case 0x02: /* + */
    case 0x98: /* - */
        history_operation("IR", code == 0x02 ? "brightness_up" : "brightness_down", code);
        rc = bl_get(&on, &level);
        if (rc != BD_OK)
            break;
        if (code == 0x02 && (!on || level < BL_LEVEL_100)) {
            value = on ? (uint8_t)(level + 1) : BL_LEVEL_20;
            handle_bl_level(&value, sizeof(value));
        } else if (code == 0x98 && on && level > BL_LEVEL_20) {
            value = (uint8_t)(level - 1);
            handle_bl_level(&value, sizeof(value));
        }
        break;
    case 0xA8: /* Play */
        history_operation("IR", "buzzer_toggle", code);
        value = !manual_beep_is_on();
        handle_beep(&value, sizeof(value));
        break;
    case 0xB0: /* C: silence this alarm episode. */
        if (alarm_flags && !alarm_muted) {
            alarm_muted = 1;
            alarm_set_output(0);
            history_operation("IR", "alarm_mute", code);
            APP_LOGI("[ALARM] silenced by remote");
        }
        break;
    case 0x38: /* 5 */
        history_operation("IR", "KEY_5", code);
        ir_key_tap(BD_KEY_5, "KEY_5");
        break;
    case 0xE2: /* Menu */
        history_operation("IR", "KEY_F", code);
        ir_key_tap(BD_KEY_F, "KEY_F");
        break;
    default:
        break;
    }
    if (rc != BD_OK)
        APP_LOGW("[IR] key %02X could not read hardware state (%d)", (unsigned)code, rc);
    pthread_mutex_unlock(&control_lock);
}

/* ================================================================== *
 * payload 填充：0x01 扩展坞状态（38 字节）
 * ================================================================== */
static uint8_t status_percent(int value)
{
    if (value < 1)
        return 1;
    if (value > 99)
        return 99;
    return (uint8_t)value;
}

void app_fill_status(uint8_t *payload)
{
    time_t now;
    struct tm time_fields;
    uint8_t cpu, mem_used, disk, heartbeat;

    if (payload == NULL)
        return;

    STATUS_LOCK();
    now = (time_t)g_status.sys_time_sec;
    cpu = g_status.cpu_usage;
    mem_used = g_status.mem_usage_pct;
    disk = g_status.disk_usage_pct;
    heartbeat = (uint8_t)g_status.heartbeat_sec;
    STATUS_UNLOCK();

    memset(payload, 0, APP_UP_DATA_LEN);
    if (localtime_r(&now, &time_fields) != NULL) {
        put_u16_at(payload, P01_OFF_YEAR, (uint16_t)(time_fields.tm_year + 1900));
        put_u8_at(payload, P01_OFF_MONTH, (uint8_t)(time_fields.tm_mon + 1));
        put_u8_at(payload, P01_OFF_DAY, (uint8_t)time_fields.tm_mday);
        put_u8_at(payload, P01_OFF_HOUR, (uint8_t)time_fields.tm_hour);
        put_u8_at(payload, P01_OFF_MINUTE, (uint8_t)time_fields.tm_min);
        put_u8_at(payload, P01_OFF_SECOND, (uint8_t)time_fields.tm_sec);
    }
    put_u8_at(payload, P01_OFF_CPU, status_percent(cpu));
    put_u8_at(payload, P01_OFF_MEM_IDLE, status_percent(100 - (int)mem_used));
    put_u8_at(payload, P01_OFF_DISK, status_percent(disk));
    put_u8_at(payload, P01_OFF_HEARTBEAT, heartbeat);
}

/* 温湿度缓存沿用 ×256，发送前四舍五入到十分之一单位。 */
static int16_t env_tenths_from_x256(int32_t value)
{
    int32_t scaled = value * 10;
    return (int16_t)((scaled + (scaled < 0 ? -128 : 128)) / 256);
}

void app_fill_env(uint8_t *payload)
{
    int16_t sample_x = 0, sample_y = 0;
    int16_t temp, altitude, compass;
    uint16_t humidity, pressure, o2, co, h2s, ch4, x, y;
    int rc;

    if (payload == NULL)
        return;

    /* 读取可能阻塞，放在状态锁外。暂无新样本时保留最近一次坐标。 */
    rc = touch_get(&sample_x, &sample_y);
    if (rc < 0)
        APP_LOGW("触摸读取失败 ret=%d，本次填 0", rc);

    STATUS_LOCK();
    if (rc == BD_OK) {
        g_status.touch_x = (uint16_t)sample_x;
        g_status.touch_y = (uint16_t)sample_y;
    } else if (rc < 0) {
        g_status.touch_x = TOUCH_COORD_INVALID;
        g_status.touch_y = TOUCH_COORD_INVALID;
    }
    temp = g_status.temp_x256;
    humidity = g_status.humi_x256;
    pressure = g_status.press_x10;
    altitude = g_status.alti_x10;
    o2 = g_status.o2_x10;
    co = g_status.co_x10;
    h2s = g_status.h2s_x10;
    ch4 = g_status.ch4_x10;
    compass = g_status.comp_x10;
    x = g_status.touch_x;
    y = g_status.touch_y;
    STATUS_UNLOCK();

    memset(payload, 0, APP_UP_DATA_LEN);
    put_u16_at(payload, P21_OFF_TEMP, (uint16_t)env_tenths_from_x256(temp));
    put_u16_at(payload, P21_OFF_HUMI, (uint16_t)env_tenths_from_x256(humidity));
    put_u16_at(payload, P21_OFF_PRESS, pressure);
    put_u16_at(payload, P21_OFF_ALTI, (uint16_t)altitude);
    put_u16_at(payload, P21_OFF_O2, o2);
    put_u16_at(payload, P21_OFF_CO, co);
    put_u16_at(payload, P21_OFF_H2S, h2s);
    put_u16_at(payload, P21_OFF_CH4, ch4);
    put_u16_at(payload, P21_OFF_COMPASS, (uint16_t)compass);
    put_u16_at(payload, P21_OFF_TOUCH_X, x <= BD_TOUCH_MAX ? x : 0);
    put_u16_at(payload, P21_OFF_TOUCH_Y, y <= BD_TOUCH_MAX ? y : 0);
}

/* ================================================================== *
 * 上报封装
 * ================================================================== */
int app_send_status(void)
{
    uint8_t buf[APP_UP_DATA_LEN];

    app_fill_status(buf);
    return proto_send(MSG_STATUS, buf, (size_t)APP_UP_DATA_LEN);
}

void app_request_env_report(void)
{
    env_report_pending = 1;
}

int app_send_env(void)
{
    uint8_t buf[APP_UP_DATA_LEN];
    int rc;

    app_fill_env(buf);
    rc = proto_send(MSG_ENV, buf, (size_t)APP_UP_DATA_LEN);
    if (rc == 0 && env_report_pending) {
        int temp_tenths = (int16_t)(((unsigned)buf[P21_OFF_TEMP] << 8) | buf[P21_OFF_TEMP + 1]);
        unsigned humidity_tenths = ((unsigned)buf[P21_OFF_HUMI] << 8) | buf[P21_OFF_HUMI + 1];
        APP_LOGI("[PTU][TX] 0x21 temperature=%.1f C humidity=%.1f%%RH",
                 temp_tenths / 10.0, humidity_tenths / 10.0);
        fflush(stdout);
    }
    return rc;
}

/* ================================================================== *
 * 100ms 节拍处理（交接文档 §4.2：单节拍 + 计数分频）
 * ================================================================== */
void app_tick(unsigned int tick)
{
    unsigned phase = tick % TICKS_PER_STATUS;

    alarm_tick();
    if (phase == 0u) {
        sysinfo_update();
        if (app_send_status() != 0) {
            APP_LOGW("0x01 状态报文发送失败（串口断线或参数非法）");
        }
    }

    /* Use a slot between heartbeats, including retries of the latest reading. */
    if (phase == ENV_REPORT_PHASE &&
        (env_report_pending || !env_report_sent ||
         tick - last_env_report_tick >= TICKS_PER_ENV)) {
        if (app_send_env() == 0) {
            last_env_report_tick = tick;
            env_report_sent = 1;
            env_report_pending = 0;
        } else {
            APP_LOGW("0x21 环境报文发送失败");
        }
    }
}
