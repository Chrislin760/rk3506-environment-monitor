# DShanMCU-F103 DHT11 采集端

解压后打开 MDK-ARM/01_freertos_template.uvprojx，用配套 ARM Compiler 5 编译，再通过 ST-Link 下载。此包提供源码。USART1 以 115200、8N1 每约两秒发送一行 DHT11,25,60。读不到传感器时 OLED 提示错误，串口跳过本次读数。

DHT11 插配套底板的 DHT11 插口。若已插 DS18B20，先拔下它，两者共用 PA1。STM32 PA9/TXD 接 3.3 V TTL 转接器 RXD，GND 接 GND，转接器 VCC 悬空。STM32 继续使用已有供电。USB 转 TTL 的 USB 端最终插 RK3506 USB Host。PC 到 RK3506 的原 RS-232 链路同时保留。

RK3506 更新源码后 make -B app，并把新产物推到板上。先确认 USB 转 TTL 枚举的设备名，再例如：
/project/rk3506_app /dev/ttyS3 9600 /dev/ttyUSB0

不传第三个参数即可使用原来的答辩运行方式。PTU 仍设置原 RS-232 线的 COM 号和 9600，传感器串口固定 115200。连续约六秒无有效采样时，温湿度归零并记录日志。
