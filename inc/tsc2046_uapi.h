/**
 * @file    tsc2046_uapi.h
 * @brief   tsc2046_spi.ko 与用户态之间的数据格式约定（内核/用户态共用）
 * @note    这个头文件被两边同时 include：
 *            内核侧  code/kernel/tsc2046_spi.c
 *            用户态  code/src/touch.c
 *          所以里面**不能出现任何内核专有类型或头文件**，
 *          一律用 unsigned char / unsigned short 这种标准 C 类型。
 *
 * 驱动语义：
 *   read() 阻塞直到有一次新的采样结果，返回 1 个 struct tsc_report（6 字节）。
 *   文件以 O_NONBLOCK 打开时，无新数据返回 -EAGAIN。
 *   按下期间驱动每 TSC_POLL_MS（默认 20ms）产出一个新样本，
 *   抬起时产出 pressed=0 的一个样本，随后停止采样。
 */

#ifndef TSC2046_UAPI_H
#define TSC2046_UAPI_H

/* 采样周期（毫秒）。协议要求触摸坐标采集周期 ≤50ms，取 20ms 留足余量。 */
#define TSC_POLL_MS        20

/* 设备节点名：/dev/tsc2046 */
#define TSC_DEV_NAME       "tsc2046"

/* tsc2046 是 12 位 ADC，原始值范围 0~4095；协议要的 0~2047 就是右移一位 */
#define TSC_ADC_MAX        4095
#define TSC_PROTO_MAX      2047

struct tsc_report {
	unsigned char  pressed;   /* 1 = 按下，0 = 抬起 */
	unsigned char  reserved;  /* 填 0，只为让后面两个 short 落在 2 字节边界 */
	unsigned short x;         /* 原始 12 位 AD 值，0 ~ 4095 */
	unsigned short y;         /* 原始 12 位 AD 值，0 ~ 4095 */
};                                /* 共 6 字节，内核与用户态布局一致 */

#endif /* TSC2046_UAPI_H */
