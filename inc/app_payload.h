/*
 * PTU 已验证的上行字段布局。这里使用 38 字节数据区内的相对偏移，
 * 相对偏移加 UP_DATA_POS（8）即为线上整帧偏移。
 */
#pragma once

#ifndef APP_PAYLOAD_H
#define APP_PAYLOAD_H

#define APP_UP_DATA_LEN   38

/* 0x01：年为大端 2 字节，其余已定义字段为 1 字节。 */
#define P01_OFF_YEAR       0
#define P01_OFF_MONTH      2
#define P01_OFF_DAY        3
#define P01_OFF_HOUR       4
#define P01_OFF_MINUTE     5
#define P01_OFF_SECOND     6
#define P01_OFF_CPU        7
#define P01_OFF_MEM_IDLE   8
#define P01_OFF_DISK       9
#define P01_OFF_HEARTBEAT 10

/* 0x21：每个字段为大端 2 字节。环境量用十分之一单位，坐标用原值。 */
#define P21_OFF_TEMP       0
#define P21_OFF_HUMI       2
#define P21_OFF_PRESS      4
#define P21_OFF_ALTI       6
#define P21_OFF_O2         8
#define P21_OFF_CO        10
#define P21_OFF_H2S       12
#define P21_OFF_CH4       14
#define P21_OFF_COMPASS   16
#define P21_OFF_TOUCH_X   18
#define P21_OFF_TOUCH_Y   20

#endif /* APP_PAYLOAD_H */
