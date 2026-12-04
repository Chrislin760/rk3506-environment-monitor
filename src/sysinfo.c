/* =========================================================================
 * sysinfo.c  ——  Linux 系统状态采集
 * 责任人：成员丙
 *
 * 只用整数运算，不引入 float / math.h：
 *   · 避免 (uint8_t)负数 变成 255 这类溢出事故
 *   · 交叉编译时不需要额外链接 -lm
 *   · 百分比一律四舍五入到整数（+ 半步再除）
 * ========================================================================= */
#include "sysinfo.h"

/* ------------------------------------------------------------------ *
 * CPU 差值基线（文件内静态，不要放到头文件里，否则每个 .c 都会有一份）
 * ------------------------------------------------------------------ */
static unsigned long long s_last_total;   /* 上次采样：总时间片 */
static unsigned long long s_last_idle;    /* 上次采样：空闲时间片 */
static int                s_cpu_ready;    /* 是否已有基线          */

/* ------------------------------------------------------------------ *
 * 小工具
 * ------------------------------------------------------------------ */

/* 百分比四舍五入并限幅到 0~100 */
static uint8_t pct_round(unsigned long long part, unsigned long long whole)
{
    unsigned long long v;

    if (whole == 0ull) {
        return 0u;
    }
    if (part >= whole) {
        return 100u;
    }

    /* part/whole*100 四舍五入： (part*100 + whole/2) / whole */
    v = (part * 100ull + whole / 2ull) / whole;
    if (v > 100ull) {
        v = 100ull;
    }
    return (uint8_t)v;
}

static uint64_t now_monotonic_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000);
}

/* ------------------------------------------------------------------ *
 * 生命周期
 * ------------------------------------------------------------------ */
void sysinfo_init(void)
{
    s_last_total = 0ull;
    s_last_idle  = 0ull;
    s_cpu_ready  = 0;

    sysinfo_update();       /* 建立基线，第一帧 CPU 必然是 0% */
}

/* ------------------------------------------------------------------ *
 * 采集一次
 * ------------------------------------------------------------------ */
void sysinfo_update(void)
{
    time_t now;
    uint8_t  cpu_pct  = 0u;
    uint8_t  mem_pct  = 0u;
    uint8_t  disk_pct = 0u;

    /* ============ 1. CPU 利用率：/proc/stat ============ */
    {
        FILE *fp = fopen("/proc/stat", "r");

        if (fp != NULL) {
            unsigned long long user = 0, nice = 0, system = 0, idle = 0;
            unsigned long long iowait = 0, irq = 0, softirq = 0;

            if (fscanf(fp, "cpu %llu %llu %llu %llu %llu %llu %llu",
                       &user, &nice, &system, &idle, &iowait, &irq, &softirq) == 7) {

                unsigned long long total = user + nice + system + idle +
                                           iowait + irq + softirq;
                unsigned long long idle_total = idle + iowait;

                if (s_cpu_ready && total > s_last_total) {
                    unsigned long long d_total = total - s_last_total;
                    unsigned long long d_idle  = idle_total - s_last_idle;

                    if (d_idle > d_total) {
                        d_idle = d_total;       /* 计数回绕/异常保护 */
                    }
                    cpu_pct = pct_round(d_total - d_idle, d_total);  /* 忙时间占比 */
                }

                s_last_total = total;
                s_last_idle  = idle_total;
                s_cpu_ready  = 1;
            }
            fclose(fp);
        } else {
            /* 读不到就保持 0%，绝不上报垃圾值 */
        }
    }

    /* ============ 2. 内存使用率：/proc/meminfo ============ */
    {
        FILE *fp = fopen("/proc/meminfo", "r");

        if (fp != NULL) {
            char          line[128];
            unsigned long mem_total = 0;
            unsigned long mem_avail = 0;

            while (fgets(line, (int)sizeof(line), fp) != NULL) {
                if (sscanf(line, "MemTotal: %lu kB", &mem_total) == 1) {
                    continue;
                }
                if (sscanf(line, "MemAvailable: %lu kB", &mem_avail) == 1) {
                    break;
                }
            }
            fclose(fp);

            if (mem_total > 0ul && mem_total >= mem_avail) {
                mem_pct = pct_round((unsigned long long)(mem_total - mem_avail),
                                    (unsigned long long)mem_total);
            }
        }
    }

    /* ============ 3. 磁盘使用率：statvfs("/") ============ */
    {
        struct statvfs vfs;

        if (statvfs("/", &vfs) == 0) {
            unsigned long long total = (unsigned long long)vfs.f_blocks *
                                       (unsigned long long)vfs.f_frsize;
            unsigned long long avail = (unsigned long long)vfs.f_bavail *
                                       (unsigned long long)vfs.f_frsize;

            if (total > 0ull && total >= avail) {
                disk_pct = pct_round(total - avail, total);
            }
        }
    }

    /* ============ 4. 写回缓存 ============ */
    STATUS_LOCK();
    /* 每次上报都使用当前系统时间，包括 PTU 校时后的时间。 */
    now = time(NULL);
    if (now != (time_t)-1) {
        g_status.sys_time_sec = (uint32_t)now;
    }
    g_status.cpu_usage      = cpu_pct;
    g_status.mem_usage_pct  = mem_pct;
    g_status.disk_usage_pct = disk_pct;
    g_status.last_update_ms = now_monotonic_ms();
    STATUS_UNLOCK();
}
