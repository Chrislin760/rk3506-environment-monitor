/* STM32 温湿度扩展。USART1 发送 DHT11,<摄氏度>,<相对湿度>。 */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "app_task.h"
#include "env_sensor.h"
#include "history.h"
#include "uart.h"

#define SENSOR_BAUD 115200
#define REOPEN_TICKS (1000u / BASE_TICK_MS)
#define STALE_TICKS  (6000u / BASE_TICK_MS)

static const char *device;
static int fd = -1;
static unsigned retry_ticks;
static unsigned age_ticks;
enum sensor_state { SENSOR_WAITING, SENSOR_ONLINE, SENSOR_OFFLINE };
static enum sensor_state state;
static char line[24];
static size_t used;
static int discard;

static void set_reading(int temperature, int humidity)
{
    int16_t temp_x256 = (int16_t)(temperature * 256);
    uint16_t humi_x256 = (uint16_t)(humidity * 256);
    int changed;

    STATUS_LOCK();
    changed = g_status.temp_x256 != temp_x256 || g_status.humi_x256 != humi_x256;
    g_status.temp_x256 = temp_x256;
    g_status.humi_x256 = humi_x256;
    STATUS_UNLOCK();

    if (changed)
        app_request_env_report();
}

static void parse_line(void)
{
    static const char prefix[] = "DHT11,";
    char *end;
    const char *p;
    long temperature, humidity;

    if (used && line[used - 1u] == '\r')
        --used;
    line[used] = '\0';
    if (used == 5u && memcmp(line, "IR,", 3u) == 0 &&
        isxdigit((unsigned char)line[3]) && isxdigit((unsigned char)line[4])) {
        app_on_ir_key((uint8_t)strtoul(line + 3, NULL, 16));
        return;
    }
    if (strncmp(line, prefix, sizeof(prefix) - 1u) != 0)
        return;

    p = line + sizeof(prefix) - 1u;
    if (*p < '0' || *p > '9')
        return;
    temperature = strtol(p, &end, 10);
    if (*end != ',' || temperature > 50)
        return;

    p = end + 1;
    if (*p < '0' || *p > '9')
        return;
    humidity = strtol(p, &end, 10);
    if (*end != '\0' || humidity > 100)
        return;

    if (state != SENSOR_ONLINE) {
        fprintf(stderr, state == SENSOR_OFFLINE
                ? "[DHT11] online again: sample received\n"
                : "[DHT11] sample received\n");
        history_operation("SYSTEM", "sensor_online", 0);
    }
    set_reading((int)temperature, (int)humidity);
    history_sample((int)temperature, (int)humidity);
    app_on_env_sample((int)temperature, (int)humidity);
    age_ticks = 0;
    state = SENSOR_ONLINE;
}

int env_sensor_init(const char *sensor_dev, const char *ptu_dev)
{
    struct stat sensor_stat, ptu_stat;

    if (sensor_dev == NULL)
        return 0;
    if (*sensor_dev == '\0' || strcmp(sensor_dev, ptu_dev) == 0)
        return -1;
    if (stat(sensor_dev, &sensor_stat) == 0 && stat(ptu_dev, &ptu_stat) == 0 &&
        S_ISCHR(sensor_stat.st_mode) && S_ISCHR(ptu_stat.st_mode) &&
        sensor_stat.st_rdev == ptu_stat.st_rdev)
        return -1;

    device = sensor_dev;
    fprintf(stderr, "[DHT11] %s @ %d 8N1\n", device, SENSOR_BAUD);
    return 0;
}

static void poll_serial(void)
{
    uint8_t bytes[128];
    int count, i;

    if (fd < 0) {
        if (retry_ticks > 0 && --retry_ticks > 0)
            return;
        fd = uart_open(device, SENSOR_BAUD);
        if (fd < 0) {
            retry_ticks = REOPEN_TICKS;
            return;
        }
    }

    count = uart_read(fd, bytes, sizeof(bytes), 0);
    if (count < 0) {
        uart_close(fd);
        fd = -1;
        retry_ticks = REOPEN_TICKS;
        used = 0;
        discard = 0;
        return;
    }

    for (i = 0; i < count; ++i) {
        if (bytes[i] == '\n') {
            if (!discard)
                parse_line();
            used = 0;
            discard = 0;
        } else if (!discard) {
            if (bytes[i] == '\0' || used == sizeof(line) - 1u)
                discard = 1;
            else
                line[used++] = (char)bytes[i];
        }
    }
}

void env_sensor_poll(void)
{
    if (device == NULL)
        return;

    poll_serial();
    if (state != SENSOR_OFFLINE && age_ticks++ >= STALE_TICKS) {
        state = SENSOR_OFFLINE;
        set_reading(0, 0);
        app_on_env_unavailable();
        fprintf(stderr, "[DHT11] offline: no valid samples for 6 s\n");
        history_operation("SYSTEM", "sensor_offline", 0);
    }
}

void env_sensor_close(void)
{
    if (fd >= 0)
        uart_close(fd);
    fd = -1;
    device = NULL;
    used = 0;
    discard = 0;
    retry_ticks = 0;
    age_ticks = 0;
    if (state == SENSOR_ONLINE) {
        set_reading(0, 0);
        app_on_env_unavailable();
    }
    state = SENSOR_WAITING;
}
