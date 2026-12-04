/* project/src/uart.h —— 协议层私有：串口收发（唯一碰硬件的文件） */
#ifndef UART_H
#define UART_H
#include <stdint.h>
#include <stddef.h>

/* 打开串口，成功返回 fd，失败返回 -1 */
int uart_open(const char *dev,int baud);

/* 关闭串口 */
void uart_close(int fd);

/* 读：返回 >0 读到的字节数；0 表示超时无数据；-1 表示错误或断线 */
int uart_read(int fd,uint8_t *buf,size_t len,int timeout_ms);

/* 写：返回实际写入的字节数；调用方需比较是否等于 len */
int uart_write(int fd,const uint8_t *buf,size_t len);
#endif