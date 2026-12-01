# D008 Classic BMS V1.0

硬件起点为 `telink-new-sdk-b85@cc6dd1ad00180bde63e99c1b76b5b1ef92038e6c`，业务起点为 `a002-c022-c057@d2dee5491acbe1d3cec93b5b293630bd83daf8e1`。

| A002 源码 | D008 实现范围 |
| --- | --- |
| `main.c`、`System_Init`、`System_Monitor` | B85 初始化、看门狗、固定相位主循环和实际运行状态 |
| `DataDeal`、`I2C_AFE1`、`conf.h` | DVC1124-2 CRC I²C、集中采样、校准、D008 装配默认值 |
| `Fault`、`PubFunc`、`IO_Control`、`Cell_balance` | 三档确认与恢复、同口 MOS 仲裁和充电均衡 |
| `SOC`、`SocEnhance` | 实际时间积分、末端加速、循环计数和 SOH |
| `EEPROM`、`LogRecord`、`ProductionID` | Flash 分域、100 条日志和 32 字节身份字段 |
| `Sci_Upper` | BLE/UART 共用完整 RTU 帧，DVC 参数扩展保持原入口 |
| `SleepDeal` | SDK suspend、连续静置与欠压关机，保留 SDA 唤醒和电源保持时序 |

## 协议源约束

- `0x03` 读、`0x06` 命令、`0x10` 参数组。数据高字节在前，CRC16 低字节在前。版本字段按 ASCII 字节输出。
- `0x2000` 为 47 对 K/B，旧请求写 B 使用符号幅值，读回使用补码。`0x2100` 为 13 组五字软件保护。
- `0x2200` 共 86 字，含 OCV、铜损、串号和 RTC 兼容字段。`0x2300` 共 56 字，组长依次为 8、8、8、4、4、24。`0x2319` 的循环次数来自 SOC。
- `0xD000`、`0xD100`、`0xD200` 映射至连续的 63、33、1 字响应位置。块内起始地址可以带偏移。
- `0xC000`、`0xC001`、`0xC002`、`0xC008` 各自从字段 0 开始。字数上限分别为 5、70、48、100。
- `0xFFF0` 写 SN。`0xFFF1`、`0xFFF2` 按只读报错。`0xFFFD` 是 STM32 IAP 入口，D008 的升级入口是 Telink OTA 服务。
- `0x2500` 和 `0x2540` 保留 DVC 请求档和寄存器生效档。BLE `0x42` 对整组写入提供分片。

D008 原理图为 `references/hardware/d008/HS-D008-24S100A-V1.pdf`。核对 DVC1124-2 V1.1 数据手册、V1.2 参考手册和 [Telink B85 SDK 手册](https://doc.telink-semi.cn/doc/en/software/res/sdk/ble/tc_ble_en/tc_ble_single_connection_en/)。
