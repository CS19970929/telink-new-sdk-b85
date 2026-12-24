# Telink 8251 保护板 BMS 软件框架与长期开发指南

本文面向后续在本仓库继续开发 D008 保护板 BMS 的 AI/开发者：先总结 Telink 8251（TLSR8251，B85 系列）官方 SDK 的框架和约束，再映射到本项目的分层、关键规则、验证方式和已知风险。

**权威来源（持续开发前先读）**

- 根目录 [AGENTS.md](../AGENTS.md)：本项目的运行、保护、SOC、存储和提交合同，优先级最高。
- [Telink TC BLE 单连接 SDK 中文文档](https://doc.telink-semi.cn/doc/zh/software/res/sdk/ble/tc_ble_cn/tc_ble_single_connection_cn/)
- [Telink Platform SDK Developer Handbook](https://doc.telink-semi.cn/doc/en/software/res/sdk/driver/platform_sdk_handbook_en)
- [Telink B85m BLE Single Connection SDK Developer Handbook（英文）](https://wiki.telink-semi.cn/doc/an/AN-21112300-E_Telink%20B85m%20BLE%20Single%20Connection%20SDK%20Developer%20Handbook.pdf)
- [Telink B85m BLE Single Connection SDK Developer Handbook（中文）](https://wiki.telink-semi.cn/doc/an/AN-21112301-C_Telink%20B85m%20BLE%20Single%20Connection%20SDK%20Developer%20Handbook.pdf)
- TLSR8251 Datasheet：Flash 特性、SRAM、工作电压和 BLE 时序参数。

> 文档和 SDK 源码冲突时：寄存器/API/支持列表以当前仓库实际编译的 SDK 源码为准；行为和产品边界以 `AGENTS.md`、实物板卡和签核参数为准。

---

## 1. TLSR8251（B85）官方软件框架摘要

### 1.1 芯片与资源

- 系列：B85（TLSR8251/TLSR8253/TLSR8258）；本项目芯片为 **TLSR8251F512ET32**。
- Flash：内置 **512 KB（4 Mbit）**，4 KB sector，256 B page。
- SRAM：TLSR8251 为 **32 KB**（`0x840000~0x847FFF`；当前 `d008/build.py` 要求 `__SRAM_SIZE=0x848000`）。
- 系统时钟：BLE SDK 使用 16 MHz crystal clock（`board.h` 中 `CLOCK_SYS_CLOCK_HZ=16000000`）。
- System Timer：固定 16 MHz，32 bit，约 268 秒回绕；BLE 和所有 `clock_time()`/`clock_time_exceed()` 计时都基于它。
- 硬件中断：所有中断优先级相同、共用单一入口 `irq_handler()`，不支持嵌套。
- Flash 擦写能力：page program 典型 1.6 ms / 最大 6 ms；4 KB sector erase 典型约 150 ms / 最大约 500 ms；擦写寿命约 10 万次。

### 1.2 启动、内存布局与 `.ram_code`

官方 SDK 启动流程：

`hardware bootloader -> software bootloader (cstartup_825x.S) -> system init -> user init -> main_loop`

- `.vectors` + `.ram_code`：上电/唤醒由硬件从 Flash 搬到 SRAM，随后从 SRAM 执行。
- `.retention_data`：`_attribute_data_retention_` 变量，供 deepsleep retention 保持。
- `.text`/`.rodata`：保留在 Flash，经 ICache 执行/读取。
- `.data`/`.bss`：SRAM 全局变量。
- Cache：约 2.25 KB（256 B tag + 2 KB instruction cache），位于 retention 区域之后。
- Stack：位于 SRAM 末尾；本项目 `build.py` 仅硬性要求剩余栈空间 `>= 3072 B`，新增局部大数组要核对 map/栈水位。

必须放 `.ram_code` 的内容：

- **中断处理函数**及其在中断上下文中实际执行的代码；
- **直接涉及 Flash MSPI 时序的底层函数**（B85 SDK `flash.c` 中 `flash_is_busy`/`flash_send_cmd`/`flash_send_addr`/`flash_wait_done`/`flash_mspi_read_ram`/`flash_mspi_write_ram` 已用 `_attribute_ram_code_sec_*`）；
- BLE/RF 时序敏感的高频函数。

注意事项：

- 业务层 `nor.c`/`store.c` 通过 SDK `flash_read_page`/`flash_write_page`/`flash_erase_sector` 访问 Flash，不直接操作 MSPI；按原厂 SDK 用法可以位于 `.text`。
- `wired.c` 中 `stop_timer()` 被 RAM 中断 `wired_irq()`/`wave_irq()` 调用但本身未标 `_attribute_ram_code_`；需确认是否被编译器内联，未内联时应补常驻 RAM。
- 不要在 Flash 操作期间让中断进入会从 Flash 取指的长路径；SDK 的底层 Flash API 会在事务期间关中断，这是防止 MSPI 重入的必要机制。

### 1.3 MCU 地址空间与保留 Flash 区域

B85 512 KB 默认 Flash 布局（SDK 文档 + `ble_flash.c`）：

| 区域 | 地址 | 说明 |
|---|---|---|
| 用户业务数据 | `0x40000` 起，本项目用到 `0x4e000` 前 | 本工程 CONFIG/SOC/LOG |
| 固件/OTA | `0x00000~0x3FFFF` | 当前 OTA 启动地址 `0x20000`，firmware size 上限 124 KB |
| SMP/配对信息 | `0x74000~0x75FFF` | SDK 协议栈占用，不要覆盖 |
| MAC 地址 | `0x76000` 起 1 sector | 治具烧写，不要覆盖 |
| 校准/签名 | `0x77000` 起 1 sector | RF/ADC/VDD_F/签名，不要写 |
| Flash 末尾 | 其余高位 | 预留 |

本项目实际业务区：

- CONFIG：`0x40000`，2 × 4 KB sector；
- SOC：`0x44000`，2 × 4 KB sector；
- LOG：`0x4c000`，2 × 4 KB sector，结束 `0x4e000`；
- 不与 `0x74000` 之后的 SDK 保留区重叠。

Firmware 启动标记：SDK 使用多地址启动，启动标记在对应槽 `+0x08`（当前 B85 工具处理后为 `KNLT` 标记）；OTA 过程不得破坏旧槽有效标记，直到新槽完整提交。

### 1.4 时钟、GPIO 与引脚约束

- `clock_time()` 使用 System Timer（16 MHz 固定 tick，`TICKS_PER_MS=16000`）；`clock_time_exceed(ref, us)` 内部按 16 MHz 换算，仅适用于小于约 268 秒的单次差值。
- B85 MSPI 4 个 GPIO：`PE0/PE1/PE2/PE3`，不能作为普通 GPIO；SWS 为 `PA7`，不要当普通 GPIO。
- GPIO 高电平判断推荐 `if (!gpio_read(pin))`，避免读到非规范 1。
- deepsleep retention 时数字 GPIO 状态失效，模拟上下拉仍有效；Suspend 下 SRAM/寄存器保持。
- SWS 建议按原厂建议配置 1 M 上拉，防止电源抖动误触发调试命令；本项目需确认 `PA7` 配置与实物调试口。

### 1.5 中断规则

- 所有中断共用 `irq_handler()`，不能嵌套；BLE system timer/RF 中断最大约 200 us。
- 用户新增 ISR 建议执行时间 < 50 us，避免破坏 BLE 时序；长逻辑必须移到主循环。
- 本项目 `irq_handler()`、`wired_irq()`、`wave_irq()` 已标 RAM；不要在 ISR 中调用 Flash 读写、BLE 长流程或阻塞延时。

### 1.6 BLE 协议栈和主循环

官方 BLE 架构：Controller（PHY/LL）+ Host（L2CAP/ATT/SMP/GAP/GATT）+ App。

SDK 的两个入口：

1. `irq_handler()` 中的 `irq_blt_sdk_handler()`；
2. 主循环中的 `blt_sdk_main_loop()`。

推荐主循环结构：

```c
while (1) {
    wd_clear();
    blt_sdk_main_loop();
    /* 用户任务（采样、控制、协议、存储） */
}
```

本项目 `d008/run.c` 在 `blt_sdk_main_loop()` 后执行：

- `device_measure()`：严格 200 ms 固定相位采样、保护、SOC、休眠判定；
- `device_service()`：事件驱动的存储、关机、OTA 准备、AFE 恢复；
- `wired_poll()` / `product_radio_poll()`：一线通/UART/BLE 协议非阻塞处理；
- 按条件进入 SUSPEND 并安排应用唤醒。

BLE 初始化顺序（本项目 `main` + `product_radio_init`）：

1. `blc_ota_setFirmwareSizeAndBootAddress(...)`（必须在 `cpu_wakeup_init` 前）；
2. 选择 32k 时钟、`cpu_wakeup_init()`、`clock_init()`；
3. `rf_drv_ble_init()`、`product_radio_init()`（读 MID/容量、MAC、Flash 保护、BLE 属性表、OTA 注册）；
4. `blc_ll_initPowerManagement_module()`，注册 `before_suspend`、`sleep_exit`；
5. `device_init()`（配置、AFE 同步初始化/保护回读、SOC 恢复）；
6. `product_radio_start()` 开启广播；
7. 启动 2 s 看门狗，进入主循环。

### 1.7 BLE 低功耗与唤醒

B85 低功耗模式：

- **Suspend**：SRAM 和大部分数字寄存器保持；电流约 60~70 µA；唤醒后从原位置继续执行。RF 部分寄存器（如 `rf_set_power_level_index`）需要重新设置。
- **Deepsleep**：SRAM/寄存器丢失，唤醒等同上电，需重跑初始化。
- **Deepsleep retention**：只保留前 16 KB 或 32 KB SRAM，唤醒从 software bootloader 重新走，功耗约 2~3 µA。

本项目策略：

- `PM_DEEPSLEEP_RETENTION_ENABLE=0`，普通休眠使用 **Suspend**，SRAM 中的 SOC/日志/配置保持；
- 使用 `bls_pm_setSuspendMask(SUSPEND_ADV | SUSPEND_CONN)`，在允许且无有线/存储/OTA 占用时进入 suspend；
- 应用层用 `bls_pm_setAppWakeupLowPower()` 安排 200 ms 量级的采样唤醒；`wired_wakeup()` 返回有线帧/采样唤醒时间；
- `before_suspend()` 判断 `sleep_allowed()`、检查唤醒提前量、配置 PAD 唤醒（一线通）；
- `sleep_exit()` 在唤醒后恢复 RF 功率并清理 PAD 唤醒。

注意：

- B85 的 **Timer Watchdog 只在 active 模式工作**，没有 32k watchdog；Suspend 期间不会因看门狗超时复位。看门狗复位是 active 模式期间主循环阻塞/死锁问题。
- 不要把长耗时操作放到 `before_suspend`/`sleep_exit` 或中断里。
- 应用层定时唤醒参数使用 System Timer tick；使用 `clock_time()` 相关换算。

### 1.8 Flash API、时序与安全限制

#### 基本 API

- 读：`flash_read_page(addr, len, buf)`，内部通过函数指针，支持任意地址，读不经过 ICache，适合读取可能被改写的数据；长度不能为 0。
- 写：`flash_write_page(addr, len, buf)`，函数指针；可跨 page；写前目标必须为擦除后的 `0xFF`；写入数据缓冲区应为 RAM 地址；若传 Flash 地址，SDK 会拷贝到栈，单次长度受 `STACK_SIZE_FOR_FLASH_DATA=32` 限制。
- 擦：`flash_erase_sector(addr)`，4 KB 对齐，每次擦一个 sector。

#### 关键时序限制（官方文档明确）

- Flash API 通过 `irq_disable()` 保护 MSPI 时序，关中断期间 BLE 中断不能及时响应。
- **BLE connection 状态**：
  - `flash_read_page` 单次读取建议 **<= 64 byte**，超过需拆分；
  - `flash_write_page` 对 GD/Zbit ETOX Flash 单次写建议 **<= 16 byte**，超过有 BLE timing 风险，尤其 256 B 级写入必须拆分；
  - `flash_erase_sector` 一般 10~100 ms（且可能更久），**禁止在 BLE connection 状态直接调用**；
  - 只有偶发必要的长操作才可用 `bls_ll_requestConnBrxEventDisable()` / `bls_ll_disableConnBrxEvent()` / `bls_ll_restoreConnBrxEvent()` 时序保护，不能高频/反复依赖；
  - `bls_ll_requestConnBrxEventDisable()` 返回可暂停 BRX event 的时间（ms；连接态通常为 supervision timeout 的一半，advertise/idle 为较大值），必须大于操作时间并严格配对 restore。
- **Advertising/Idle 状态**：读/写/擦的时序限制比 connection 状态宽松，但 erase 仍会长时间关中断并阻塞主循环。
- **主循环阻塞影响**：擦除或长写入会阻塞 BMS 采样、软件保护计时和 SOC 积分；即使 AFE 硬件快速保护独立存在，保护板也不能在带载运行时随意擦 Flash。

#### 缓存与读改写注意

- 不要用 `*(volatile *)flash_addr` 读取以后可能被改写的业务数据，ICache 可能返回旧内容；必须使用 `flash_read_page()`。
- 不能通过指针写 Flash，只能使用 `flash_write_page()`。

#### Flash 保护与低电压

- 建议启动时锁定固件区（当前 `radio.c` 锁低 256 KB，覆盖 0x0~0x3FFFF；业务区 0x40000 以上不锁）；OTA 写入/清理旧固件前后通过 SDK 回调解锁/加锁。
- 官方要求 Flash 写/擦前确认供电安全（ADC 低压检测，参考阈值约 1.8/2.0/2.2 V，需按实物电源评估）；低电压时 SPI 抖动可能导致错误地址擦写。
- Flash 支持型号以 SDK `flash_common.c`/`flash.h` 和实际 `blc_flash_mid` 为准；512 KB 当前支持列表覆盖 `0x1360c8`、`0x13325e`、`0x134051`、`0x136085`、`0x1360eb`，容量字段 `blc_flash_capacity` 应为 `0x13`（`FLASH_SIZE_512K`）。

### 1.9 OTA 机制

官方 B85 多地址启动 OTA：

- 当前固件位于 `0x00000` 或 `0x20000` 的某个槽，另一槽作为新固件区；
- 启动地址 `0x20000` 时最大固件 **124 KB**（4 KB 余量）；
- OTA 接收数据由 SDK OTA Server 写入新槽；收到 `OTA_END` 且 CRC32 校验通过后，写新槽启动标记、清旧槽标记；重启后硬件 bootloader 选择新槽；
- 任意时刻断电不应破坏旧槽，旧槽启动标记保持到新槽完整提交；
- 官方 OTA 流程已包含 BLE PDU CRC16、序列号检查、Firmware CRC32 校验和断电保护。

本项目：

- `d008/radio.c` 使用官方 SDK OTA Server，MTU 65，Classic 上位机的 OTA 准备阶段先 `device_checkpoint()` 保存 SOC/日志，再启动 OTA；
- `D008_OTA_SLOT_BASE=0x20000`，`D008_OTA_MAX_KIB=124`，`D008_OTA_WRITE_END=0x3f000`；
- `stack_flash()` 回调按 SDK 事件解锁/锁定固件区，不触碰业务区。

---

## 2. 本项目保护板 BMS 的软件架构

### 2.1 分层与文件所有权

| 层 | 文件 | 职责 |
|---|---|---|
| 启动/调度 | `d008/run.c` | `main`、主循环、看门狗、Suspend、`before_suspend`、`sleep_exit` |
| 业务主控 | `d008/device.c` | 模式机、启动流程、采样编排、事件存储、关机、OTA 准备、配置提交 |
| 产品/参数 | `d008/product.c/.h`、`d008/board.h` | 默认参数、配置校验、产品身份、硬件引脚宏 |
| AFE 驱动 | `d008/afe.c`、`d008/dvc_bus.c`、`d008/dvc_regs.h` | DVC 总线、保护参数编码/回读、采样、零点校准、MOS/均衡写入 |
| 保护决策 | `d008/control.c/.h` | 三级电压/电流/温度/压差保护、恢复、MOS 许可、均衡、低 SOC 提示 |
| SOC/计量 | `d008/soc.c/.h`、`d008/meter.c` | 200 ms 积分、端点、OCV、显示追赶、循环/SOH |
| 存储 | `d008/store.c/.h`、`d008/nor.c`、`d008/history.c` | 分域日志、快照、CRC/commit、日志环形保留、Flash 访问 |
| 协议 | `d008/registers.c/.h`、`d008/rtu.c`、`d008/sif.c`、`d008/radio.c`、`d008/wired.c` | Modbus RTU、BLE GATT、一线通/UART、锂神/A1.3.3 帧、OTA |
| 休眠 | `d008/sleep.c/.h` | 静置/低压休眠判定和计时 |
| 构建/测试 | `d008/build.py`、`d008/configure.py`、`d008/tests/` | TC32 构建、镜像校验、主机回归 |

### 2.2 主循环与实时性

固定节拍：

- 每 **200 ms** 固定相位采样一次（`sample_periods`），由 `device_measure()` 执行：
  1. `afe_sample()` 读取 DVC 电压/电流/温度/告警/MOS 回读；
  2. `control_sample()` 做三级保护、恢复、MOS 许可、均衡；
  3. `apply_outputs()` 写 MOS/均衡并回读；
  4. `soc_sample()` 更新 SOC；
  5. `sleep_update()` 决定是否关机；
  6. `history_observe()` 记录事件。
- 采样失败不制造 0 mV，不补算未知间隔，只按成功采样积分和推进保护；单次失败保留已确认保护，持续通信失败进入静默/恢复。
- 事件驱动任务由 `device_service()` 在主循环执行；存储/OTA/关机等是非阻塞状态机，不允许单次长时间阻塞。
- 保护板硬性边界：**AFE 硬件快速保护独立于软件**；软件保护、SOC、存储、协议都不能阻塞 200 ms 采样路径，Fl​​ash 擦除等高阻塞操作必须安排在安全窗口（静置/关机/OTA/无负载）或拆分为短操作。

### 2.3 BMS 安全边界与数据所有权

- **AFE 硬件保护**：DVC 硬件阈值、锁存、MOS 反馈回读由 `afe.c` 配置和核验；单次读失败不关 MOS，确认寄存器偏离才安全恢复。
- **软件保护**：`control.c` 管理三级阈值、延时、恢复、锁存；过压/欠压/过流/温度同时影响 MOS 许可。
- **MOS 执行**：`apply_outputs()` 写驱动后回读 FET，失败进入故障/静默；单侧关断允许在有效反向证据下续流，但共同保护和双关优先。
- **SOC**：只影响显示、低 SOC 提示、循环/SOH，不应阻止电压/电流/温度保护；SOC 参数和保存策略见 [SOC.md](SOC.md) 和 `AGENTS.md`。
- **存储**：不是保护安全链路的一部分；失败不能阻塞 AFE 保护、MOS 控制或采样，`storage_fault` 仅上报和影响持久化。
- **协议**：Modbus/一线通/BLE 使用统一 RTU 解析入口；协议读取不能改变保护状态；写配置必须校验、提交并读回。

### 2.4 通信与无线

- BLE：`radio.c` 实现 GATT、MTU=65、SPP 数据通道、官方 OTA 服务、广播名称；BLE 回调保持短小，协议响应按分片在主循环发送。
- 一线通/串口：`wired.c` 用 TIMER0/RF 中断生成锂神/A1.3.3 波形；`sif.c` 组帧；`wired_irq()`/`wave_irq()` 在 RAM。
- UART 与一线通共享 PC2/PC3，按编译宏 `D008_ENABLE_UART_MODE` 切换；Modbus RTU 在 `rtu.c`。
- 模拟/帧数据：`Sample.ma` 已由 `afe.c` 应用 offset/gain 和 200 mA 死区；原始/校准前值保留在 `raw_ma`/`calibrated_ma`。电流正放电、负充电。

### 2.5 存储架构（当前实现）

- 三个独立域：CONFIG `0x40000`、SOC `0x44000`、LOG `0x4c000`，各 2 × 4 KB sector。
- 记录格式：magic/格式版本/域/长度/序号/CRC + 末尾 commit 字节；双扇区追加，满时擦备用扇区轮转。
- 启动扫描取最高有效序号；无效/未提交记录忽略；旧格式按格式版本跳过。
- SOC 快照包含 `remaining_uas`、`discharged_uas`、`soc_id/cycle_id`、`capacity_dah`、显示 `percent`、`endpoint`。
- 日志保留最近 100 条，只追加，自动淘汰旧记录，无清除入口。
- 正常运行数据在 RAM；保存事件包括 checkpoint（关机/OTA）、手动 SOC/循环写入、容量/配置更新、OTA 任务；具体边界见 `AGENTS.md` 和 [D008_STORAGE_UPGRADE.md](D008_STORAGE_UPGRADE.md)。

### 2.6 休眠与关机

- 普通 Suspend 保持 RAM，不丢运行状态；`before_suspend` 只在无有线、无设备 busy、无 OTA 时允许休眠。
- 低电压/欠压静置计时达到条件后进入 `SHUTDOWN_SAVE`：先保存 SOC/日志→确认 MOS 关闭→写 AFE shutdown→拉低 PC4 断电。
- OTA 期间不切断电源，优先完成 OTA；安全关机优先于存储/显示。

---

## 3. 长期开发硬性规则（来自 AGENTS.md）

开发和修改前必须重读根 `AGENTS.md`；下面是长期应保持的核心约束：

1. **不新增全局业务门禁/重复状态机/跨模块数据有效性约束**；每轮只引入当前需求或确有依据的硬件安全逻辑。
2. **采样**：固定 200 ms 相位；只使用配置串内通道；读取失败不造 0 mV、不补算未知时间；不引入 AFE_PARTIAL、电压合理性过滤、应用层新鲜度门禁。
3. **电流**：正放电、负充电；客户 offset/gain 后统一 200 mA 死区；显示、积分、循环、均衡、静置使用同一结果；原始/校准前值保留给校准/安全判断。
4. **SOC**：固定 200 ms 积分；可信三级过放直接归零一次；端点/提前修正/显示追赶按 `AGENTS.md` 和 `soc.c`；SOC 不进入保护安全判定；SOC 保存失败不阻止日志。
5. **AFE/保护**：DVC 硬件保护和寄存器回读优先；单次读失败不关门；硬件参数写入双关确认、持久提交、回读后应答；保持极端电压（<500 mV 或 >4800 mV）安全双关；NTC 异常不丢电压/电流；未取得有效温度禁止输出。
6. **存储**：CONFIG/SOC/LOG 独立版本/轮转；保留有效同格式记录；旧格式分域重建；不提供日志清除；按必要事件保存；分区准备空间按实际写入触发；SOC/日志失败互相独立。
7. **协议**：保持 ATT MTU 65、Modbus、`0x42` 分片、官方 Telink BLE OTA；仪表协议按锂神/扩展/A1.3.3 区分；未装串使用 61001，A1.3.3 保留 `0xFFFF`。
8. **工程/验证**：协议寄存器/功能码/帧长度放 `registers.h`/`sif.h`；AFE 地址/编码放 `dvc_regs.h`；Flash 布局放 `store.h`；单模块阈值就近具名并标单位；保留清晰 0/1、字节操作和产品默认值。
9. **Tool/提交**：临时文件、ELF/MAP 放 Windows 用户临时区；Git Build ID 使用 HEAD 前 8 位，未提交标记 `-dev`；只有用户明确授权时才生成镜像、升级、烧录或发布；分轮测试后按白名单独立提交，中文提交标题/正文；按用户要求建分支并推送，不擅自合并。

---

## 4. 验证与交付工作流

### 主机回归

```powershell
python d008/tests/run.py soc
python d008/tests/run.py commands
python d008/tests/run.py lifecycle
# 全量：
python d008/tests/run.py
```

- 主机测试用真实业务源码 + mock SDK/NOR/RTU；新增行为必须补对应测试。
- 注意目前工作树中 `wire_test.c` 与当前 UART 裁剪存在编译差异、`lifecycle sleep-uv` 可能有历史断言失败；改动前先确认基线，避免把既有失败当成本轮回归。
- 测试日志/临时可执行文件放临时目录，不提交构建产物。

### 目标构建与镜像

```powershell
python d008/build.py --profile 23s-lfp
# 仅在用户明确授权时生成 BIN/OTA/烧录
```

- `build.py` 核对 TC32 工具链、RAM 残留（≥3072 B）、APP 槽（≤0x1f000）、镜像 boot mark/长度/CRC32。
- 正式镜像/OTA/烧录属于交付动作，不能由 AI 自行执行。

### 实板验证必须分开记录

- **host 证据**：协议字节、状态机、边界条件；
- **目标 ELF/MAP 证据**：RAM/stack、.ram_code/retention、段布局、Flash 地址；
- **真实设备证据**：AFE 寄存器、Gate/Vgs/MOS 波形、电流校零、Flash 擦写时序、BLE 时序、低功耗电流、掉电/复位恢复。

---

## 5. 当前代码评审发现与优先改进项

以下是结合官方 8251 文档和本仓库代码整理的风险清单，后续改动应逐项评估，不要一次引入全部重构：

| 优先级 | 位置 | 问题 | 建议 |
|---|---|---|---|
| P0 | `nor.c` / `store.c` | BLE connection 状态可能调用 `flash_read_page` 读取 512 B CONFIG slot，超过官方建议的 64 B | `nor_read()` 按 ≤64 B 分块 |
| P0 | `nor.c` / `store.c` | BLE connection 状态 `flash_write_page` 一次可能写 48/64/256 B，超过 ETOX Flash 建议的 16 B | 写入按 ≤16 B 分块；检查 Sonos 特化函数指针与手动 BRX 保护是否冲突 |
| P0 | `store.c` / `device.c` | Flash sector erase 会在带载采样期间阻塞主循环；`space_pending` 初始值导致启动空闲即准备空间 | `space_pending` 初始为 0；仅在真实写入后置位；擦除只在静置/无保护/关机/OTA 等安全窗口执行，每次主循环最多一次 |
| P1 | `device.c` / `soc.c` | 正常 SOC 仅 checkpoint 等事件保存，异常复位恢复旧快照（如 50% 充后变 9%） | 增加端点、充放电结束、静置转换、保护事件和/或周期 ΔSOC 保存；或启动对旧快照做 OCV 合理性检查 |
| P1 | `store.c` | 旧格式记录仅跳过，不立即整域重建；`space_pending` 对重复内容也置位 | 扫描无有效同格式记录时按域擦除重建；区分实际写入/重复未写 |
| P1 | `device.c` / `history.c` | 日志只在 checkpoint 落 Flash，异常复位会丢失最近事件（含排查重启原因的关键日志） | 保护/配置/上下电等关键事件在空闲安全时 flush；保持 100 条终止 |
| P1 | `d008/afe.c`/`dvc_bus.c` | 需实板确认 DVC 读写时序/超时、AFE 回读与 MOS 反馈 | 保持每次主循环一步推进，禁止在 ISR 中访问 I²C |
| P1 | `run.c` | `wired_irq` 调用链上的 `stop_timer()` 未标 RAM（若未内联） | 验证反汇编后常驻 RAM；ISR 保持短小 |
| P2 | `store.c` | `store_append()` 栈上 `slot[512]+verify[512]`，栈预算仅 ≥3072 B | 查 MAP/实测栈水位，必要时改静态缓冲或缩小缓冲 |
| P2 | `flash.c` (SDK) | `flash_wait_done()` 无超时、不再喂狗；`flash_page_program()` 存在 Flash 源 buffer >32 B 的 `while(1)` | 有界超时/错误返回；`nor` 层确保传入 RAM 地址 |
| P2 | `d008/afe.c`/`product.c` | 默认参数/实际板卡 MID、容量、晶振、GPIO 宏需与实物签核 | 按 [D008_REPLACEMENT.md](D008_REPLACEMENT.md)、[HARDWARE_VALIDATION.md](HARDWARE_VALIDATION.md) 核对实板 |

### 复位与 SOC 回退排查专用约定

- 目前 MCU **没有通用复位原因寄存器**；B85 只有 Timer Watchdog（active 模式），Suspend 不触发 WDT；`DEEP_ANA_REG0` 的 bit1 是 SDK 晶振启动异常标志，不能当通用复位原因。
- B85 中 `DEEP_ANA_REG0..2`（0x3a~0x3c）按资料通常仅掉电清除，可评估用 `DEEP_ANA_REG1` 保存“运行标记/阶段码”，但必须实板验证 WDT/复位脚/软复位行为；不要占用 0x3a bit1、0x3c 系统寄存器。
- 排查 SOC 异常回退时，先区分：是否发生复位（历史日志 `POWER_ON`/循环计数回退）、最后一次 Flash 快照内容、复位期间是否停在 Flash/存储/BLE/测量阶段；再按 [D008_STORAGE_UPGRADE.md](D008_STORAGE_UPGRADE.md) 处理。

---

## 6. AI 长期开发检查清单

每次开始任务前：

- [ ] 重读根 `AGENTS.md` 和相关专项文档（SOC/存储/休眠/AFE/协议）；
- [ ] 确认当前分支、HEAD、`git status --short`；不清理他人未提交文件；
- [ ] 确认需求属于哪一层，不跨层增加临时全局状态/重复状态机；
- [ ] 明确安全边界：任何改动不能削弱 AFE 硬件保护、软件三级保护、MOS 真实回读、掉电/复位安全。

修改代码时：

- [ ] 保持 200 ms 采样、事件驱动服务、非阻塞通信的时序结构；
- [ ] Flash 操作遵守 connection 状态读 ≤64 B / 写 ≤16 B / 不擦除；erase 放安全窗口；
- [ ] 所有 Flash 数据读取走 `flash_read_page`，不用指针读业务数据；
- [ ] ISR 所用函数 RAM 常驻、短小；不把 Flash/I²C/长协议放进 ISR；
- [ ] 存储修改保持 CONFIG/SOC/LOG 分域版本、CRC/commit、掉电回退；
- [ ] SOC/保护/均衡/休眠修改逐条对照 `AGENTS.md`，不新增未签核魔数；
- [ ] 修改结构体/配置/协议时同步检查静态布局断言、Flash 版本、OTA 兼容和测试向量。

提交前：

- [ ] `python d008/tests/run.py` 相关用例通过；新增行为有主机测试；
- [ ] `python d008/build.py` 目标链接通过（资源/地址/boot mark/CRC）；
- [ ] 如需实板验证，明确写出尚未验证项，不把 host/ELF 证据冒充真实设备证据；
- [ ] 按白名单暂存文件，中文提交说明包含原因、文件、测试结论和剩余实板项；未经明确授权不生成/烧录 BIN/OTA，不推送/合并。

---

## 7. 相关文档索引

- [运行与保护合同](../AGENTS.md)
- [产品替换与实板验收](D008_REPLACEMENT.md)
- [存储与升级](D008_STORAGE_UPGRADE.md)
- [D008 存储说明](STORAGE.md)
- [SOC 逻辑](SOC.md)
- [AFE 通信策略](AFE_COMMUNICATION_POLICY.md)
- [AFE 参考指南](AFE_REFERENCE_GUIDE.md)
- [电流校准](CURRENT_CALIBRATION.md)
- [低功耗策略](LOW_POWER_POLICY.md)
- [休眠逻辑评审](SLEEP_LOGIC_REVIEW.md)
- [代码阅读指南](CODE_READING_GUIDE.md)
- [自动化验证](AUTOMATED_VALIDATION.md)
- [硬件验证清单](HARDWARE_VALIDATION.md)
- [构建与测试](BUILD_AND_TEST.md)
