# RK3506 动态环境监测系统

基于 Rockchip RK3506（ARM / Linux 6.1.118）的环境感知终端：自写 Linux 字符设备驱动完成触摸、背光、蜂鸣器采集与控制，通过 RS-232 与上位机 PTU 交互，并外接 STM32 采集真实温湿度、红外遥控联动与 SQLite 历史记录。

**作者：马玉林**

---

## 一、功能

| 模块 | 实现 |
|---|---|
| 屏幕背光 | PWM + sysfs，开关与 20%~100% 五档调光（`brightness-levels = <0 51 102 153 204 255>`） |
| 蜂鸣器 | GPIO 控制，`beep_set()`，默认关闭 |
| 电阻触摸 | TSC2046 over SPI，自写内核驱动，导出 `/dev/tsc2046`，按压回传标定后的 X/Y |
| 上位机通信 | RS-232 9600 8N1；下行控制帧、上行状态帧（0x01 / 500 ms）、上行环境帧（0x21 / 1 s） |
| 温湿度采集 | STM32F103 + DHT11，USART1 115200 文本帧上送，RK3506 侧解析后填入 0x21 |
| 红外遥控 | STM32 解码键码转发，RK3506 侧控制背光、蜂鸣器、告警消音 |
| 湿度告警 | 湿度达 85% RH 触发蜂鸣器，遥控消音，板端留日志 |
| 历史记录 | SQLite 落库温湿度采样、遥控操作、告警事件，中文表可直接查询 |

## 二、技术栈

- **板端**：C / Linux 6.1 内核模块（SPI、字符设备、`devm_request_irq`、延迟工作队列、等待队列、spinlock）、设备树 overlay、sysfs、POSIX 线程、SQLite C API
- **采集端**：STM32F103C8T6 / HAL + CubeMX + FreeRTOS / DHT11 单总线 / 红外 NEC 解码 / OLED
- **构建**：顶层 Makefile（应用、内核模块、硬件自测、协议自测）、Keil MDK（STM32 工程）
- **上位机**：PTU 串口工具，帧结构与 CRC 见 `inc/protocol.h`、`inc/app_payload.h`

## 三、目录结构

```
rk3506-project/
├── Makefile                  顶层构建：app / modules / hwtest / proto-test
├── kernel/                   tsc2046_spi.c（触摸驱动）、key_input.c（INPUT 虚拟按键）
├── dts/                      rk3506-board-changes.dtsi（compatible、亮度表、中断）
├── inc/                      驱动接口、协议与报文偏移、应用状态结构
├── src/                      驱动实现（pwm_bl / beep / touch / sysinfo）
│                             协议实现（frame / crc / uart / rx_path / protocol）
│                             应用实现（main / app_task）
│                             扩展（env_sensor.c 串口接入、history.c SQLite 异步写库）
├── test/                     hwtest.c、tsc_cal.c（四角标定与拖动测向）
├── tools/                    板上部署与调试辅助
├── third_party/sqlite/       SQLite amalgamation
└── DShanMCU-DHT11/           STM32 采集端（CubeMX + FreeRTOS + Keil 工程）
```

## 四、编译

```bash
make                 # 用户态应用 rk3506_app
make modules         # tsc2046_spi.ko、key_input.ko（需对应内核源码树）
make hwtest          # 硬件自测 hwtest、触摸标定 tsc_cal
make proto-test      # 协议层自测（1062 项断言）
```

STM32 端用 Keil MDK 打开 `DShanMCU-DHT11/MDK-ARM/01_freertos_template.uvprojx` 编译下载。

## 五、板上运行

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

两路串口必须是**不同设备**，`env_sensor_init()` 用 `strcmp` + `stat` 比较 `st_rdev` 双重校验，传同一个设备会拒绝启动。不传第 3、4 个参数时，背光、蜂鸣器、触摸、0x01 / 0x21 等基础功能仍完整可运行。

## 六、串口协议

| 方向 | 帧头 / 功能码 | 长度 | 校验 |
|---|---|---|---|
| 下行控制 | `55 AA` | 8 字节（校时 11 字节） | CRC8 |
| 上行设备状态 | `AA BB` / `0x01` | 48 字节 | CRC16 |
| 上行环境状态 | `EE FF` / `0x21` | 48 字节 | CRC16 |

接收侧按「缓存字节 → 定位帧 → CRC 校验 → 按功能码派发」流水线处理：半包保留字节等待下一批，坏帧只丢当前一帧并继续解析，不清空缓冲、不卡状态机。0x21 的 38 字节数据域含温湿度、气压、海拔、气体浓度、罗盘与触摸 X/Y；温湿度为 STM32 实测值，未接传感器的预留字段按任务书允许填 0。

## 七、几个值得展开的实现点

1. **中断上下半部落地**：`tsc_probe()` 用 `devm_request_irq()` 注册；上半部 `tsc_irq()` 只有一句 `mod_delayed_work(system_wq, &d->poll, 0)`；下半部 `tsc_poll_work()` 在进程上下文做 `spi_sync_transfer` 读 X/Y/Z1、判按压、推样本并 `wake_up_interruptible()`。
2. **为什么最终是轮询**：本板 PENIRQ 无外部上拉，而 PD=11（芯片常开）会硬件关掉 PENIRQ 输出，按下时「中断 → 转换 → 再拉低」自激到约 6000 次/秒，会饿死 workqueue。故默认 `force_poll=true`，用 20 ms 延迟工作轮询（协议要求 ≤50 ms）——仍然落在下半部框架内，是工程取舍。抬手改由 Z1 测接触电阻判定（未按时贴近 0，按住时 470~610，阈值 50）。
3. **`compatible` 必须自定义**：内核自带 `ads7846.c` 的 `of_match_table` 含 `ti,tsc2046`，会抢先 probe 并生成 input 事件节点。改成 `mylab,tsc2046` 后自写驱动才能拿到 SPI 设备并创建 `/dev/tsc2046`。
4. **触摸标定**：本板软排线相对屏幕旋转 90°，驱动报的 `raw x` 实为屏幕纵向、`raw y` 为横向且左大右小。`touch.c` 用四角实测极值做轴交叉 + 横向反向的线性拉伸，输出标准屏幕坐标系（左上 0,0 → 右下 2047,2047）。换屏可用 `./tsc_cal` 与 `./tsc_cal drag` 重测。
5. **SPI 流水线 ADC**：TSC2046 三字节传输输出的是上一次转换结果，一次坐标需连续发两次同样命令取第二次。
6. **数据库不阻塞心跳**：`history.c` 用独立写线程 + 128 深度环形队列 + mutex/cond + 预编译语句，主线程只入队；数据库 I/O 的抖动不会影响 500 ms 状态心跳。`PRAGMA user_version` 管理 schema 迁移。
7. **双串口隔离**：PTU 走 RS-232 9600，STM32 走 USB-TTL 115200，文本帧 `DHT11,<t>,<h>` / `IR,<key>`，6 秒无有效采样判定离线并把温湿度归零。

## 八、硬件连接

- PC / PTU ↔ RK3506：RS-232（JP1 端子），9600 8N1
- STM32 ↔ RK3506：USB 转 TTL，115200 8N1；STM32 PA9/TXD 接转换器 RXD，共 GND
- 触摸：TSC2046 挂 SPI1 CS0，`pendown-gpio = <&gpio3 RK_PB0 GPIO_ACTIVE_LOW>`
- STM32 侧：DHT11 插底板 DHT11 口（与 DS18B20 共用 PA1，二选一），OLED 本地显示

## 九、许可

STM32 子工程内的 HAL / CMSIS / FreeRTOS 遵循其各自许可，见 `DShanMCU-DHT11/LICENSE`；SQLite amalgamation 为 public domain。
