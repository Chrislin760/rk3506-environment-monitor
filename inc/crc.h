/*project/src/crc.h —— 协议层私有，不对外暴露*/
#ifndef CRC_H
#define CRC_H
#include <stdint.h>
#include <stddef.h>
uint8_t crc8(const uint8_t *buf,size_t len);
uint16_t crc16_modbus(const uint8_t *buf,size_t len);
#endif
