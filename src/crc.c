/* project/src/crc.c */
#include "crc.h"
/*老师样例帧 11/11 验证通过*/
#define CRC8_POLY		0x07
#define CRC8_INIT		 0x00
#define CRC8_XOROUT		0x00
uint8_t crc8(const uint8_t *buf,size_t len)
{
	uint8_t crc = CRC8_INIT;
	for(size_t i =0; i < len; ++i){
		crc ^= buf[i];
		for(int j = 0; j < 8 ; ++j){
			crc = (crc & 0x80) ? (uint8_t)(crc << 1) ^ (CRC8_POLY)
								:(uint8_t)(crc << 1);
		}
	}
	return crc ^ CRC8_XOROUT;
}

uint16_t crc16_modbus(const uint8_t *buf,size_t len)
{
	uint16_t crc = 0xFFFF;
	for(size_t i = 0; i < len; ++i)
	{
		crc ^= buf[i];
		for(int j = 0; j < 8; ++j)
		{
			crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : (crc >>1);
		}
	}
	return crc;
}