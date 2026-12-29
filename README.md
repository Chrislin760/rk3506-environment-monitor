# RK3506 动态环境监测系统

STM32F103 读取 DHT11 温湿度并转发红外按键。RK3506 运行 Linux，处理触摸、背光和蜂鸣器，通过独立的 RS-232 串口向上位机上报状态。接入 SQLite 后可以查询采样、告警和操作记录。

**作者**　马玉林

## 不接开发板也能跑的测试

在 Linux 上安装 GCC 和 GNU Make，进入仓库根目录后运行以下命令。串口测试使用伪终端，需要能访问 `/dev/pts`。

```bash
make proto-test
```

六组测试共 1,062 项断言，正常结果是每组末尾均为 `FAIL 0`。这组测试覆盖可在主机运行的协议逻辑，触摸采样、串口电气连接和蜂鸣器还需在目标板上验证。

| 想验证的问题 | 从这里开始 |
|---|---|
| 串口一次只收到半帧，或一次收到多帧，怎样保留边界？ | [接收缓冲与派发](src/rx_path.c) · [分帧测试](test/test_rx_path.c) |
| 校验失败后下一帧还能否解析？收到应答后是否停止重传？ | [帧解析](src/frame.c) · [协议测试](test/test_protocol.c) |
| 触摸中断不稳定时怎样判断抬手？ | [TSC2046 驱动](kernel/tsc2046_spi.c) · [坐标标定](test/tsc_cal.c) |
| SQLite 写入变慢时采样线程怎么办？ | [记录队列与写线程](src/history.c) |

## 一、功能

| 模块 | 实现 |
|---|---|
| 屏幕背光 | PWM + sysfs，开关与 20%~100% 五档调光（`brightness-levels = <0 51 102 153 204 255>`） |
| 蜂鸣器 | GPIO 控制，`beep_set()`，默认关闭 |
| 电阻触摸 | TSC2046 over SPI，自写内核驱动，导出 `/dev/tsc2046`，按压回传标定后的 X/Y |
| 上位机通信 | RS-232 9600 8N1；下行控制帧、上行状态帧（0x01 / 500 ms）、上行环境帧（0x21 / 1 s） |
| 温湿度采集 | STM32F103 + DHT11，USART1 115200 文本帧上送，RK3506 侧解析后填入 0x21 |
| 红外遥控 | STM32 解码键码转发，RK3506 侧控制背光、蜂鸣器、告警消音 |
| 温湿度告警 | 默认温度达到 30 °C 或湿度达到 85% RH 时告警，支持遥控消音。温度降至 28 °C、湿度降至 80% RH 时各自解除，避免阈值附近反复响铃 |
| 历史记录 | SQLite 落库温湿度采样、遥控操作、告警事件，中文表可直接查询 |

## 二、技术栈

- **板端**：C / Linux 6.1 内核模块（SPI、字符设备、`devm_request_irq`、延迟工作队列、等待队列、spinlock）、设备树配置片段、sysfs、POSIX 线程、SQLite C API
- **采集端**：STM32F103C8T6 / HAL + CubeMX + FreeRTOS / DHT11 单总线 / 红外 NEC 解码 / OLED
- **构建**：顶层 Makefile（应用、内核模块、硬件自测、协议自测）、Keil MDK（STM32 工程）
- **上位机**：PTU 串口工具，帧结构与 CRC 见 `inc/protocol.h`、`inc/app_payload.h`

## 三、目录结构

```
rk3506-environment-monitor/
├── Makefile                  顶层构建：app / modules / hwtest / proto-test
├── kernel/                   tsc2046_spi.c（触摸驱动）、key_input.c（INPUT 虚拟按键）
├── dts/                      rk3506-board-changes.dtsi（compatible、亮度表、中断）
├── inc/                      驱动接口、协议与报文偏移、应用状态结构
├── src/                      驱动实现（pwm_bl / beep / touch / sysinfo）
│                             协议实现（frame / crc / uart / rx_path / protocol）
│                             应用实现（main / app_task）
│                             扩展（env_sensor.c 串口接入、history.c SQLite 异步写库）
├── test/                     hwtest.c、tsc_cal.c（四角标定与拖动测向）
├── tools/                    ref_crc.py（CRC 参考实现与测试向量生成）
├── third_party/sqlite/       SQLite amalgamation
└── DShanMCU-DHT11/           STM32 采集端（CubeMX + FreeRTOS + Keil 工程）
```

## 四、编译板端程序

[顶层 Makefile](Makefile) 的默认路径来自原开发环境。换机器时，将 ARM 交叉工具链的 `bin` 目录加入 `PATH`，将 `KDIR` 指向与目标内核版本、配置匹配且已完成构建的内核目录。以下为 Linux 终端示例，路径按实际安装位置填写。

```bash
export CROSS=arm-none-linux-gnueabihf-
export KDIR=/path/to/kernel-6.1
make app
make hwtest
make modules
```

- `build/rk3506_app` 是用户态应用，`build/hwtest` 和 `build/tsc_cal` 用于硬件自测与触摸标定。
- `kernel/tsc2046_spi.ko` 和 `kernel/key_input.ko` 是外部内核模块。原开发环境使用 Linux 6.1.118，其他版本需重新核对内核构建目录和[设备树配置](dts/rk3506-board-changes.dtsi)。
- STM32 端用 Keil MDK 打开 [01_freertos_template.uvprojx](DShanMCU-DHT11/MDK-ARM/01_freertos_template.uvprojx) 编译下载。

## 五、板上运行

将应用和两个模块复制到板上同一目录，在该目录运行。示例中数据库的父目录 `/project` 需存在且可写。只测试基础功能时，可将最后一行换成 `./rk3506_app /dev/ttyS3 9600`。

```bash
insmod tsc2046_spi.ko        # 重启后内核模块不持久，每次冷启动都要加载
insmod key_input.ko
ls -l /dev/tsc2046 /dev/keypad

./rk3506_app /dev/ttyS3 9600 /dev/ttyUSB0 /project/env_monitor.db
```

| 参数 | 说明 |
|---|---|
| `argv[1]` | PTU 串口，默认 `/dev/ttyS3` |
| `argv[2]` | PTU 波特率，默认 9600 |
| `argv[3]` | STM32 采集串口 `/dev/ttyUSB0` @ 115200（可选） |
| `argv[4]` | SQLite 数据库路径（可选，自动建表与迁移） |

两路串口必须是**不同设备**，`env_sensor_init()` 用 `strcmp` + `stat` 比较 `st_rdev` 双重校验，传同一个设备会拒绝启动。省略第 3、4 个参数时仍可测试背光、蜂鸣器和触摸，此时没有外部温湿度输入，也不会写入 SQLite。

## 六、串口协议

| 方向 | 帧头 / 功能码 | 长度 | 校验 |
|---|---|---|---|
| 下行控制 | `55 AA` | 8 字节（校时 11 字节） | CRC8 |
| 应答 | `AA 55` | 8 或 11 字节 | CRC8 |
| 上行设备状态 | `AA BB` / `0x01` | 48 字节 | CRC16 |
| 上行环境状态 | `EE FF` / `0x21` | 48 字节 | CRC16 |

接收侧按「缓存字节 → 定位帧 → CRC 校验 → 按功能码派发」流水线处理：半包保留字节等待下一批，坏帧只丢当前一帧并继续解析，不清空缓冲、不卡状态机。0x21 的 38 字节数据域含温湿度、气压、海拔、气体浓度、罗盘与触摸 X/Y；温湿度为 STM32 实测值，未接传感器的预留字段按任务书允许填 0。

## 七、实现细节

### 触摸屏为什么默认轮询？

原板的 PENIRQ 没有外部上拉，调试时按压会引发密集的重复中断。驱动默认启用 `force_poll=1`，不申请中断，每 20 ms 通过延迟工作读取 SPI。上电初期先过滤瞬态，之后以 Z1 原始值判断接触，默认阈值为 50。这些参数与屏幕和接线有关。

- 在具备可靠中断信号的板上可选中断模式。中断处理函数 `tsc_irq()` 只调度工作，`tsc_poll_work()` 负责 SPI 传输和唤醒等待者。
- [设备树示例](dts/rk3506-board-changes.dtsi) 使用 `mylab,tsc2046` 匹配本仓库驱动，避免与内核内置的 ADS7846 驱动争用同一设备。
- [坐标转换](src/touch.c) 处理原板的轴交换和横向反转。原板屏幕相对传感器旋转了 90°，原始 X 轴对应屏幕纵向。换屏后用 `./tsc_cal` 标定四角，再用 `./tsc_cal drag` 检查拖动方向。

### 温湿度数据如何从串口进入数据库？

[采集端接口](src/env_sensor.c) 接收 `DHT11,<t>,<h>` 和 `IR,<key>` 两类文本行。约 6 秒没有有效采样时记录离线事件并将温湿度归零。排查时应先看离线日志，避免把零值当成实际读数。

[历史记录模块](src/history.c) 用容量为 128 的环形队列把采样和写库分开。写线程取出记录后释放队列锁，再执行 SQLite 写入。队列满时丢弃新记录并打印 `[DB] write queue full, dropping records`，因此持续过载时历史记录可能不完整。

## 八、硬件连接

- PC / PTU ↔ RK3506：RS-232（JP1 端子），9600 8N1
- STM32 ↔ RK3506：USB 转 TTL，115200 8N1；STM32 PA9/TXD 接转换器 RXD，共 GND
- 触摸：TSC2046 挂 SPI1 CS0，`pendown-gpio = <&gpio3 RK_PB0 GPIO_ACTIVE_LOW>`
- STM32 侧：DHT11 插底板 DHT11 口（与 DS18B20 共用 PA1，二选一），OLED 本地显示

## 九、许可

STM32 子工程内的 HAL / CMSIS / FreeRTOS 遵循其各自许可，见 `DShanMCU-DHT11/LICENSE`；SQLite amalgamation 为 public domain。
