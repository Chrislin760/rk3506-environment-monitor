#ifndef ENV_SENSOR_H
#define ENV_SENSOR_H

/* 设备名由 argv 持有，生命周期覆盖主循环。NULL 表示关闭扩展。 */
int env_sensor_init(const char *sensor_dev, const char *ptu_dev);
void env_sensor_poll(void);
void env_sensor_close(void);

#endif
