# FLMHTouchpad · Stage 4a

MIT，限 MateBook 14 2024、Tahoe 25G342 x86_64。离线骨架，无 Voodoo 链接依赖。**原始 PTP 自动接管未成立**。现役设备依靠转换层，不能据此卸载现有驱动。

## 本机只读证据

依据 [Stage 3 审计](../docs/native-bringup/stage3-power-display-input-audit.md)、本机 26.7.3 的 `ioreg -r -n I2C0 -lw0` 和 `ioreg -r -n TPDX -lw0`。取 TPDX 下首个物理 HID 节点的 ReportDescriptor，逐字节保存在 [descriptor.inc](abi/25G342/descriptor.inc)，665 B，SHA-256 为 `07be1dcd9d46a952916802a28acf721c2fe4c904b094db090b5a94811fd4e3b6`。这是描述符快照，未采集用户触摸轨迹。

|层次|实测值|
|---|---|
|I2C0@15|pci8086,7e78，控制器 io-apic-0。现役 400000 Hz 配置 FS_HCNT 100、FS_LCNT 200、SDA_HOLD 65542|
|TPDX|GXTP7863 / PNP0C50，地址 0x5D，gpioPin 73、gpioIRQ 8。ACPI 源码为低电平有效|
|HIDDescriptor|地址 1，30 B，bcdVersion 0x0100，报告描述符寄存器 2，输入 3 / 最大 32 B，输出 4 / 最大 0，命令 5，数据 6，VersionID 34310|
|IOHIDDevice → IOHIDInterface|VendorID 10182 (0x27C6)，ProductID 480 (0x01E0)，Transport I2C，PrimaryUsagePage 1 / PrimaryUsage 2，DeviceUsagePairs 包含 13/5 和 13/14|
|现役上层|VoodooI2CPrecisionTouchpadHIDEventDriver 经 VoodooInputSimulatorDevice 转换后，AppleMultitouchTrackpadHIDEventDriver 接管 1452/641 的 IOHIDInterface|

## 报告与初始化

按描述符解析。I2C 帧前两字节是含头的小端总长，复位完成为 0。普通输入接受声明长度 3–32 且不超过实收长度，忽略传输填充。只有完整 ID 4 可更新多指状态。IORegistry 的 MaxInputReportSize 65 含供应商集合，不可直接当作总线读取长度。

|HID 载荷偏移（去掉 I2C 头）|定义|
|---|---|
|0|报告 ID 4|
|1–25|五个 5 B 槽。首字节 bit0 Confidence、bit1 Tip Switch、bit2–3 填充、bit4–7 Contact ID。后接小端 X、Y 各 16 位|
|26–27|Scan Time，100 µs 单位，16 位自然回绕|
|28、29|Contact Count、Button 1 低位|

逻辑 X/Y 最大 3684/2176。物理最大 463/274，单位 0.01 英寸，换算 117.602 × 69.596 mm。现役引擎对应 11760/6959。只处理前 count 个槽，拒绝越界、重复 ID 和非零保留位。Confidence 清零按疑似掌压过滤，保留原始标志，不推断压力。显式抬起或 ID 消失均计算释放掩码。没有实测动态包来确认固件在所有手势下的排列。

`wake()` 重配 LPSS、读取并核对 HID 描述符、SET_POWER ON、RESET。调用方需串行处理 GPIO 73 和复位超时，分别调用 `interrupt()`、`resetTimedOut()`。收到零长度确认后重读并逐字节验证报告描述符。SET_REPORT Feature 3 发送 `03 03 00`（Input Mode 3，第二字节字段置零），Feature 5 发送 `05 03 00`（Surface 与 Button）。这两组是依据描述符和 PTP 语义构造的命令，未抓取真机总线回执。休眠发 SET_POWER SLEEP 并清空触点。异常复位或传输错误进入 fault，需重新 wake。畸形普通包丢弃且不改上一帧。

## Apple 接口和离线边界

25G342 的 IOHIDFamily 导出 IOHIDDevice 虚表、start、handleReport 和 handleReportWithTime。newReportDescriptor 是子类必须实现的纯虚槽（从 0 起第 278 槽）。骨架提供真实 VID/PID、Transport 和描述符，由系统解析用途。AppleMultitouchDriver 中有 AppleMultitouchDevice，具体触控板事件类位于 AppleTopCaseHIDEventDriver，匹配项位于 AppleTopCaseDriverV2。

KDK 与本机系统 Extensions 下 52 个该事件类的 personality 中，32 个要求 Transport=FIFO，18 个指定 VendorID=1452，2 个指定 76。当前命中的 Mac SPI MT - TopCase - 641 要求 IOHIDInterface、VendorID 1452、ProductIDArray [641]、DeviceUsagePairs 1/2，未指定 Transport。TrackpadEmbedded、MTEventSource 为该项配置。模拟描述符包括厂商页 0xFF00、ID 0x44、1387 字节数据，原始 ID 4 不满足这一格式。未发现显式按 13/5 自动接管的原生 PTP personality。静态匹配不排除动态探测，也无法证明通用事件服务会提供完整手势。仍须验证原生事件接口或实现触点、时间戳、按键及 feature 适配。当前不伪造 Apple ID，不发送未经验证的 Apple 报告。

Info.plist 分两层限定 PCI 0x7e788086 和自有 FLMHLpss provider 上的 PNP0C50。两个 start 均返回 false，编译期拒绝开启 FLMH_INPUT_ALLOW_START。没有映射 BAR、发布子设备、注册 GPIO/定时器、电源回调或递交真实输入。寄存器回调只接仿真器，假设固件时钟已配置，LPSS 复位保留 DMA 位。事务使用有界等待和单个在途读请求，错误后重配控制器，不自动重放。未验证物理 SCL、卡线清除、真实 IRQ 与睡醒时序。

## 复验

从仓库根目录运行。产物在忽略的 native-input/build 下。

```sh
native-input/scripts/verify_input.sh
python3 -m unittest matebook14-native/tests/test_references.py matebook14-native/tests/test_asset_hygiene.py
```

SDK 缺少 IOHIDPrivateKeys.h，用空头补齐 include，不声明私有键。仅在继承声明处局部处理 SDK 的 DriverKit 弃用提示。其余使用 C++17、-Wall -Wextra -Werror。校验实际 MH_KEXT_BUNDLE 的未定义符号与四个 KDK 提供者的外部定义、纯虚引用、328 个虚表槽和匹配项。KDK 符号存在不保证可加载或受支持的 KPI。ASan/UBSan 测试覆盖两项深度 FIFO、重复起始、STOP、NACK、仲裁、超时、帧边界、0–5 指、三轮睡醒与分阶段故障注入。
