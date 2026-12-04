/* =========================================================================
 * main.c  ——  程序入口与周期调度
 * 责任人：成员丙（应用层与集成）
 *
 * 严格按《RK3506 协议层交接文档》§4.1 / §4.2 / §5.5 组织：
 *   初始化顺序：bd_init -> proto_init -> proto_on_down_cmd -> 主循环
 *   退出顺序：  proto_deinit -> bd_deinit
 *   节拍：      单一 100ms 基准节拍 + 计数分频（5 -> 0x01，10 -> 0x21）
 *   绝对时间休眠，杜绝长期运行后的周期漂移（验收要求 ≤20ms 误差）
 *
 * 用法：
 *   ./rk3506_app                     # 默认 /dev/ttyS3 @ 9600，retry_max=0
 *   ./rk3506_app /dev/ttyS3 9600 /dev/ttyUSB0 /project/env_monitor.db # SQLite history
 *   ./rk3506_app /dev/ttyS3 9600 /dev/ttyUSB0 # 可选 DHT11 串口（115200）
 * ========================================================================= */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app_data.h"
#include "app_task.h"
#include "env_sensor.h"
#include "history.h"
#include "sysinfo.h"
#include "board.h"
#include "protocol.h"

/* ------------------------------------------------------------------ *
 * 可调参数（联调时只改这里）
 * ------------------------------------------------------------------ */
#define DEFAULT_UART_DEV      "/dev/ttyS3"
#define DEFAULT_UART_BAUD     9600
#define DEFAULT_ACK_TIMEOUT   300u   /* ms，交接文档 §3.1 默认值 */

/* 交接文档 §6.2：PTU 是否回应答尚未确认。
 * 联调初期必须为 0（发了不管理等应答）；确认 PTU 会回 AA 55 后再改 3，
 * 同时按 §8 第 5 步校验 ack_timeout × (retry_max + 1) ≤ 上报周期。 */
#define DEFAULT_RETRY_MAX     0u

/* ------------------------------------------------------------------ *
 * 退出标志：信号处理函数里只允许改 volatile sig_atomic_t
 * ------------------------------------------------------------------ */
static volatile sig_atomic_t g_running = 1;

static void on_signal(int sig)
{
    (void)sig;
    g_running = 0;
}

/* ------------------------------------------------------------------ *
 * 绝对时间基准推进：next += step，并处理纳秒进位
 * 返回 1 表示已超时过多（调用方应重置基准，避免突发补发）
 * ------------------------------------------------------------------ */
static int ts_advance(struct timespec *ts, long step_ms)
{
    ts->tv_nsec += step_ms * 1000000L;
    while (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec  += 1;
        ts->tv_nsec -= 1000000000L;
    }
    return 0;
}

static int ts_is_past(const struct timespec *now, const struct timespec *target)
{
    if (now->tv_sec > target->tv_sec) {
        return 1;
    }
    if (now->tv_sec == target->tv_sec && now->tv_nsec > target->tv_nsec) {
        return 1;
    }
    return 0;
}

int main(int argc, char *argv[])
{
    proto_config_t cfg;
    struct sigaction sa;
    struct timespec next;
    const char *dev;
    unsigned int tick;
    int baud;
    int rc;

    /* ================= 1. 信号：Ctrl+C / kill 优雅退出 ================= */
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGINT,  &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);

    /* ================= 2. 命令行参数 ================= */
    dev  = (argc >= 2) ? argv[1] : DEFAULT_UART_DEV;
    baud = DEFAULT_UART_BAUD;
    if (argc >= 3) {
        int v = atoi(argv[2]);
        if (v > 0) {
            baud = v;
        }
    }

    printf("=== RK3506 扩展坞应用层启动 ===\n");
    printf("串口: %s @ %d 8N1 | 节拍: %ums | 周期: %ums/%ums\n",
           dev, baud, (unsigned)BASE_TICK_MS,
           (unsigned)PERIOD_STATUS_MS, (unsigned)PERIOD_ENV_MS);

    /* ================= 3. 应用层缓存（必须先于任何 STATUS_LOCK） ========= */
    app_data_init();
    if (env_sensor_init(argc >= 4 ? argv[3] : NULL, dev) != 0) {
        fprintf(stderr, "[DHT11] use a separate serial device from PTU\n");
        return 1;
    }
    sysinfo_init();

    /* ================= 4. 硬件层（成员甲）：bd_init 由应用层调用 ========= */
    rc = bd_init();
    if (rc != BD_OK) {
        /* board.h 契约：某一路缺失不影响其它路，返回值只需记录，不能退出。
         * 否则触摸模块没加载时整机直接起不来。 */
        fprintf(stderr, "[APP][W] bd_init 返回 %d：部分硬件不可用，其余功能继续\n", rc);
    }

    /* ================= 5. 协议层（成员乙） ================= */
    memset(&cfg, 0, sizeof(cfg));
    cfg.dev            = dev;
    cfg.baud           = baud;
    cfg.ack_timeout_ms = (uint16_t)DEFAULT_ACK_TIMEOUT;
    cfg.retry_max      = (uint8_t)DEFAULT_RETRY_MAX;

    if (proto_init(&cfg) != 0) {
        fprintf(stderr, "[APP][E] proto_init 失败：%s（检查串口是否存在/权限）\n", dev);
        bd_deinit();
        return 1;
    }

    (void)history_open(argc >= 5 ? argv[4] : NULL);

    /* 必须在 proto_init 之后立刻注册，否则上电最初的指令会被静默丢弃 */
    if (proto_on_down_cmd(app_on_down_cmd) != 0) {
        fprintf(stderr, "[APP][E] proto_on_down_cmd 注册失败\n");
        (void)proto_deinit();
        history_close();
        bd_deinit();
        return 1;
    }

    /* ================= 6. 主循环：100ms 基准节拍 ================= */
    if (clock_gettime(CLOCK_MONOTONIC, &next) != 0) {
        fprintf(stderr, "[APP][E] clock_gettime 失败\n");
        (void)proto_deinit();
        history_close();
        bd_deinit();
        return 1;
    }

    tick = 0;
    while (g_running) {
        /* 业务：0x01 / 0x21 的填充与发送全部在 app_tick 里 */
        env_sensor_poll();
        app_tick(tick);
        tick++;

        /* 推进到下一个绝对时间点 */
        (void)ts_advance(&next, (long)BASE_TICK_MS);

        /* 若业务耗时导致基准已经落后，直接重置，不做突发补发 */
        {
            struct timespec now;
            if (clock_gettime(CLOCK_MONOTONIC, &now) == 0 && ts_is_past(&now, &next)) {
                next = now;
            }
        }

        /* 绝对时间休眠：被信号打断时若还要继续跑就接着睡 */
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR) {
            if (!g_running) {
                break;
            }
        }
    }

    /* ================= 7. 优雅退出 ================= */
    printf("\n[APP][I] 收到退出信号（tick=%u），正在停止...\n", tick);

    env_sensor_close();
    (void)proto_deinit();   /* 打印统计量：验收与排查都靠它 */
    history_close();
    bd_deinit();

    printf("[APP][I] 已退出\n");
    return 0;
}
