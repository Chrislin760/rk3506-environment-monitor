#include "history.h"

#include <pthread.h>
#include <sqlite3.h>
#include <stdio.h>
#include <time.h>

#define QUEUE_CAPACITY 128u

typedef struct {
    time_t timestamp;
    const char *source;
    const char *action;
    int value;
    int temperature_c;
    int humidity_pct;
} history_record;

static sqlite3 *database;
static sqlite3_stmt *sample_insert;
static sqlite3_stmt *operation_insert;
static pthread_t worker;
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t record_ready = PTHREAD_COND_INITIALIZER;
static history_record queue[QUEUE_CAPACITY];
static unsigned queue_head, queue_count;
static int recording;
static int queue_full_reported;

/* The same translation is used for migrated and newly received operations. */
#define OPERATION_COLUMNS \
    "CASE source WHEN 'IR' THEN '红外遥控器' WHEN 'PTU' THEN '电脑上位机' WHEN 'SYSTEM' THEN '系统' ELSE source END, " \
    "CASE action WHEN 'backlight_power' THEN '设置背光' " \
    "            WHEN 'backlight_toggle' THEN '切换背光' " \
    "            WHEN 'brightness' THEN '设置亮度' " \
    "            WHEN 'brightness_up' THEN '提高亮度' " \
    "            WHEN 'brightness_down' THEN '降低亮度' " \
    "            WHEN 'buzzer' THEN '设置蜂鸣器' " \
    "            WHEN 'buzzer_toggle' THEN '切换蜂鸣器' " \
    "            WHEN 'KEY_5' THEN '触发按键 5' " \
    "            WHEN 'KEY_F' THEN '触发按键 F' " \
    "            WHEN 'alarm_mute' THEN '报警消音' " \
    "            WHEN 'alarm_temp_on' THEN '温度超限' " \
    "            WHEN 'alarm_temp_off' THEN '温度恢复' " \
    "            WHEN 'alarm_hum_on' THEN '湿度超限' " \
    "            WHEN 'alarm_hum_off' THEN '湿度恢复' " \
    "            WHEN 'sensor_online' THEN '温湿度传感器在线' " \
    "            WHEN 'sensor_offline' THEN '温湿度传感器离线' " \
    "            WHEN 'sync_clock' THEN '同步校时' " \
    "            WHEN 'stop' THEN '立即停止' " \
    "            ELSE action END, " \
    "CASE " \
    "    WHEN source = 'IR' THEN " \
    "        CASE value WHEN 162 THEN '电源键' " \
    "                   WHEN 2 THEN '加号键' " \
    "                   WHEN 152 THEN '减号键' " \
    "                   WHEN 168 THEN '播放键' " \
    "                   WHEN 176 THEN '清除键 C' " \
    "                   WHEN 56 THEN '数字 5 键' " \
    "                   WHEN 226 THEN '菜单键' " \
    "                   ELSE printf('0x%02X', value) END " \
    "    WHEN action IN ('backlight_power', 'buzzer') THEN " \
    "        CASE WHEN value = 0 THEN '关闭' ELSE '开启' END " \
    "    WHEN action = 'brightness' AND value BETWEEN 0 AND 5 THEN " \
    "        CASE WHEN value = 0 THEN '关闭' ELSE printf('%d%%', value * 20) END " \
    "    WHEN action IN ('stop', 'sync_clock') THEN '—' " \
    "    WHEN action IN ('sensor_online', 'sensor_offline') THEN '—' " \
    "    WHEN action IN ('alarm_temp_on', 'alarm_temp_off') THEN printf('%d ℃', value) " \
    "    WHEN action IN ('alarm_hum_on', 'alarm_hum_off') THEN printf('%d%%RH', value) " \
    "    ELSE CAST(value AS TEXT) " \
    "END, value "

static const char migrate_schema[] =
    "CREATE TABLE IF NOT EXISTS samples ( "
    "    id INTEGER PRIMARY KEY, recorded_at TEXT NOT NULL, epoch_seconds INTEGER NOT NULL, "
    "    temperature_c INTEGER NOT NULL, humidity_pct INTEGER NOT NULL); "
    "CREATE TABLE IF NOT EXISTS operations ( "
    "    id INTEGER PRIMARY KEY, recorded_at TEXT NOT NULL, epoch_seconds INTEGER NOT NULL, "
    "    source TEXT NOT NULL, action TEXT NOT NULL, value INTEGER NOT NULL); "
    "DROP VIEW IF EXISTS \"温湿度记录\"; "
    "DROP VIEW IF EXISTS \"操作记录\"; "
    "CREATE TABLE \"温湿度记录\" ( "
    "    \"编号\" INTEGER PRIMARY KEY, \"采样时间\" TEXT NOT NULL, \"时间戳（秒）\" INTEGER NOT NULL, "
    "    \"温度（℃）\" INTEGER NOT NULL, \"湿度（%RH）\" INTEGER NOT NULL); "
    "CREATE TABLE \"操作记录\" ( "
    "    \"编号\" INTEGER PRIMARY KEY, \"操作时间\" TEXT NOT NULL, \"时间戳（秒）\" INTEGER NOT NULL, "
    "    \"来源\" TEXT NOT NULL, \"操作\" TEXT NOT NULL, \"按键或参数\" TEXT NOT NULL, "
    "    \"原始指令值\" INTEGER NOT NULL); "
    "INSERT INTO \"温湿度记录\" (\"编号\", \"采样时间\", \"时间戳（秒）\", \"温度（℃）\", \"湿度（%RH）\") "
    "SELECT id, recorded_at, epoch_seconds, temperature_c, humidity_pct FROM samples; "
    "INSERT INTO \"操作记录\" (\"编号\", \"操作时间\", \"时间戳（秒）\", \"来源\", \"操作\", \"按键或参数\", \"原始指令值\") "
    "SELECT id, recorded_at, epoch_seconds, "
    OPERATION_COLUMNS
    "FROM operations; "
    "DROP TABLE samples; "
    "DROP TABLE operations; "
    "PRAGMA user_version = 1; ";

static const char sample_sql[] =
    "INSERT INTO \"温湿度记录\" (\"采样时间\", \"时间戳（秒）\", \"温度（℃）\", \"湿度（%RH）\") "
    "VALUES (datetime(?1,'unixepoch','localtime'), ?1, ?2, ?3); ";

static const char operation_sql[] =
    "WITH command(source, action, value) AS (VALUES (?2, ?3, ?4)) "
    "INSERT INTO \"操作记录\" (\"操作时间\", \"时间戳（秒）\", \"来源\", \"操作\", \"按键或参数\", \"原始指令值\") "
    "SELECT datetime(?1,'unixepoch','localtime'), ?1, "
    OPERATION_COLUMNS
    " FROM command;";

#undef OPERATION_COLUMNS

static int initialize_schema(void)
{
    sqlite3_stmt *stmt = NULL;
    int version = -1;
    int rc = sqlite3_exec(database, "BEGIN IMMEDIATE", NULL, NULL, NULL);

    if (rc != SQLITE_OK)
        return rc;

    rc = sqlite3_prepare_v2(database, "PRAGMA user_version", -1, &stmt, NULL);
    if (rc == SQLITE_OK) {
        rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            version = sqlite3_column_int(stmt, 0);
            rc = SQLITE_OK;
        }
    }
    sqlite3_finalize(stmt);

    if (rc == SQLITE_OK && version == 0)
        rc = sqlite3_exec(database, migrate_schema, NULL, NULL, NULL);
    else if (rc == SQLITE_OK && version != 1) {
        fprintf(stderr, "[DB] unsupported schema version: %d\n", version);
        rc = SQLITE_ERROR;
    }

    if (rc == SQLITE_OK)
        rc = sqlite3_exec(database, "COMMIT", NULL, NULL, NULL);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "[DB] schema initialization failed: %s\n", sqlite3_errmsg(database));
        sqlite3_exec(database, "ROLLBACK", NULL, NULL, NULL);
    }
    return rc;
}

static int write_record(const history_record *record)
{
    sqlite3_stmt *stmt = record->source ? operation_insert : sample_insert;
    int rc = sqlite3_bind_int64(stmt, 1, (sqlite3_int64)record->timestamp);
    if (rc == SQLITE_OK && record->source) {
        rc = sqlite3_bind_text(stmt, 2, record->source, -1, SQLITE_STATIC);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_text(stmt, 3, record->action, -1, SQLITE_STATIC);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_int(stmt, 4, record->value);
    } else if (rc == SQLITE_OK) {
        rc = sqlite3_bind_int(stmt, 2, record->temperature_c);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_int(stmt, 3, record->humidity_pct);
    }
    if (rc == SQLITE_OK)
        rc = sqlite3_step(stmt);
    sqlite3_reset(stmt);
    return rc;
}

static void *write_history(void *unused)
{
    int write_error = 0;

    (void)unused;
    for (;;) {
        history_record record;
        int rc;

        pthread_mutex_lock(&queue_lock);
        while (recording && queue_count == 0)
            pthread_cond_wait(&record_ready, &queue_lock);
        if (queue_count == 0) {
            pthread_mutex_unlock(&queue_lock);
            break;
        }
        record = queue[queue_head];
        queue_head = (queue_head + 1u) % QUEUE_CAPACITY;
        --queue_count;
        queue_full_reported = 0;
        pthread_mutex_unlock(&queue_lock);

        rc = write_record(&record);
        if (rc != SQLITE_DONE && !write_error)
            fprintf(stderr, "[DB] insert failed: %s\n", sqlite3_errstr(rc));
        write_error = rc != SQLITE_DONE;
    }
    return NULL;
}

static void close_database(void)
{
    sqlite3_finalize(sample_insert);
    sqlite3_finalize(operation_insert);
    sqlite3_close(database);
    sample_insert = NULL;
    operation_insert = NULL;
    database = NULL;
}

int history_open(const char *path)
{
    int rc;

    if (path == NULL)
        return 0;

    rc = sqlite3_open_v2(path, &database, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
    if (rc == SQLITE_OK)
        rc = sqlite3_busy_timeout(database, 1000);
    if (rc == SQLITE_OK)
        rc = initialize_schema();
    if (rc == SQLITE_OK)
        rc = sqlite3_prepare_v2(database, sample_sql, -1, &sample_insert, NULL);
    if (rc == SQLITE_OK)
        rc = sqlite3_prepare_v2(database, operation_sql, -1, &operation_insert, NULL);
    if (rc != SQLITE_OK) {
        fprintf(stderr, "[DB] %s: %s\n", path,
                database ? sqlite3_errmsg(database) : sqlite3_errstr(rc));
        close_database();
        return -1;
    }

    pthread_mutex_lock(&queue_lock);
    recording = 1;
    rc = pthread_create(&worker, NULL, write_history, NULL);
    if (rc != 0)
        recording = 0;
    pthread_mutex_unlock(&queue_lock);
    if (rc != 0) {
        fprintf(stderr, "[DB] could not start writer (%d)\n", rc);
        close_database();
        return -1;
    }

    fprintf(stderr, "[DB] recording to %s\n", path);
    return 0;
}

static void enqueue(history_record record)
{
    int report = 0;

    pthread_mutex_lock(&queue_lock);
    if (recording) {
        if (queue_count < QUEUE_CAPACITY) {
            queue[(queue_head + queue_count) % QUEUE_CAPACITY] = record;
            ++queue_count;
            pthread_cond_signal(&record_ready);
        } else if (!queue_full_reported) {
            queue_full_reported = 1;
            report = 1;
        }
    }
    pthread_mutex_unlock(&queue_lock);

    if (report)
        fprintf(stderr, "[DB] write queue full, dropping records\n");
}

void history_sample(int temperature_c, int humidity_pct)
{
    enqueue((history_record){
        .timestamp = time(NULL),
        .temperature_c = temperature_c,
        .humidity_pct = humidity_pct,
    });
}

void history_operation(const char *source, const char *action, int value)
{
    enqueue((history_record){
        .timestamp = time(NULL),
        .source = source,
        .action = action,
        .value = value,
    });
}

void history_close(void)
{
    int join_worker;

    pthread_mutex_lock(&queue_lock);
    join_worker = recording;
    recording = 0;
    pthread_cond_signal(&record_ready);
    pthread_mutex_unlock(&queue_lock);
    if (join_worker)
        pthread_join(worker, NULL);
    close_database();
}
