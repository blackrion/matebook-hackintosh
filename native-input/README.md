# FLMHTouchpad · Stage 4e

MIT，限 MateBook 14 2024、Tahoe 25G342 x86_64。离线原型，无 Voodoo 链接依赖。**原始 PTP 自动接管未成立**。现役设备依靠转换层，不能据此卸载现有驱动。

[LPSS / GPIO 映射与证据分层](hw/Mapping.md) 记录 BAR0、Community、组内位、所有权门禁与公开规格来源。默认 `FLMH_INPUT_ALLOW_START=0` 直接拒绝启动。隔离的 1 产物仅供审查，禁止部署。

[键盘、热键、背光、UVC 与环境光接管盘点](hw/Peripherals.md) 区分现役绑定和待验证功能。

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

以 117.60 × 69.60 mm 映射坐标。新触点落在 2 mm 边缘带时，按 ID 暂存原点，位移达到 1 mm 才下发。已跟踪的拖拽可进入边缘。低置信度或已知面积 ≥300 mm² 时释放对应 ID，机械按键独立保留。阈值为离线假设，可能过滤边缘轻点。665 B 描述符没有面积或压力字段，解码后 areaMm2 恒为 0（未知），面积分支仅用合成值测试。

`wake()` 重配 LPSS、读取并核对 HID 描述符、SET_POWER ON、RESET。调用方需串行处理 GPIO 73 和复位超时，分别调用 `interrupt()`、`resetTimedOut()`。收到零长度确认后重读并逐字节验证报告描述符。SET_REPORT Feature 3 发送 `03 03 00`（Input Mode 3，第二字节字段置零），Feature 5 发送 `05 03 00`（Surface 与 Button）。这两组是依据描述符和 PTP 语义构造的命令，未抓取真机总线回执。休眠发 SET_POWER SLEEP 并清空触点。异常复位或传输错误进入 fault，需重新 wake。畸形普通包丢弃且不改上一帧。

## Apple 接口和离线边界

[25G342 证据记录](abi/25G342/Multitouch.md) 给出系统匹配字典、现役父子关系、报告 ID 筛选和 KDK 函数地址。现役 641 项要求 IOHIDInterface、VID 1452、PID 641、用途 1/2。GXTP7863 的 VID/PID 不符，ID 4 也未命中 V2 的多指报告分支。不能据 0x44 容量推导 Apple MT2 帧布局。KDK 只证明转发和回调。逐字节布局来自它直接链接的本机 25G342 MultitouchSupport，详见证据记录。

保留通用 IOHIDEventService Digitizer 集合的离线测试。MtAdapter 使用 Q16.16 坐标，按 ID 跟踪 0–5 指，过滤无置信度的触点，保留独立机械按键。16 位扫描时间按半周期判序。单帧可同时发出 5 个新触点和 5 个释放。畸形包在电源层释放已派发触点，100 ms 静默也释放，避免断帧粘连。该超时为试验值，静止时若固件停报可能误抬起。双指平移和三至四指手势仅验证触点序列，未证实 macOS 会生成滚动或切换桌面。

## 隔离启动路径

FLMHLpss 独占打开 PCI 15.0，保存内存解码状态，映射 BAR0。单独查找 INTC1083，拒绝已有客户端，打开后映射资源 0。IOInterruptEventSource 订阅 GPI0 的 index 0。IOWorkLoop 串行执行中断、50 ms 定时器及 PM 回调。PMinit、joinPMtree 和 registerPowerDriver 由 PCI 所有者负责。上电回调重新校验窗口、控制器类型和 pad 权限。PM 应答只表示回调完成，RESET 确认仍异步等待，1 秒超时。KDK 的 IOService::setPowerState 位于虚表第 253 槽（从 0 计）。GPIO 73 两次采样间隔 1 µs，固定 10 ms 窗内最多处理 16 次本引脚状态，含毛刺。超限时屏蔽并释放，其他引脚不计入。总线活动期间不发首条命令。风暴、NACK、部分读中断、忙超时或初次唤醒失败后，定时器按 50/100/200 ms 退避，每次上电最多重试三次。重新核验所有权、复位并重发 Feature 3/5。耗尽后停用事件源，断电取消待执行重试。时间和频率阈值待硬件校准。

仅在 RESET、描述符和 Feature 写入成功后创建 IOHIDDevice 子设备。保留 GXTP7863 身份，复制已验证的 665 B 描述符。过滤疑似掌压后把有效触点、扫描时间、机械按键重组为 ID 4，抬起用触点消失表示，调用 handleReport。休眠屏蔽 GPIO、释放触点、发送 SLEEP、禁用控制器。停止时释放事件源、子设备、会话和映射，恢复 PCI 内存解码。上机仍需验证内核匹配、真实按键和抬起行为、PM 并发、共享中断和异常退出。

## 端到端仿真

[启动测试](tests/start.inc) 用单线程 IOKit 替身执行同一份 START=1 所有者代码。模拟 PCI、MMIO、PM、IRQ 和 handleReport，验证资源冲突、事件源注册失败回收、锁与所有权拒绝。模拟总线检查 30 B / 665 B 读取、SET_POWER、RESET、两个 Feature 的精确字节。连续 200 轮睡醒，每轮注入滞留回调，电平风暴、连续 NACK、部分读、持续忙各 50 轮。另测初始 NACK、取消退避和重试耗尽。检查 0–5 指、点击、疑似掌压、释放，以及停止后模拟对象归零。

仅主机端把 handleReport 收到的 ID 4 再解码为 MT2，调用本机 UUID 锁定的 MultitouchSupport 解析器和 MTContact 转换函数。每帧 0x44 头长 22 B，每条路径 22 B，点击另走 ID 2。启动仿真 4,000 帧、11,000 条路径逐条比对 ID、阶段和坐标。测试坐标为合成的边界及中点，不能证明真机轨迹精度或 Apple 手势接管。内核不向 GXTP7863 描述符发送 0x44。

[确定性压测](tests/stress.inc) 从 I2C 长度头、ID 4 到 MT2 + ID 2，种子 0x7863。12,000 帧、33,345 条路径覆盖单指移动和按下拖拽、双指滚动和缩放、三指拖拽、四指滑动、五指交错进出、乱序与整组换 ID。按原始轨迹独立核对坐标、阶段、时间、按钮与 ID 集合，再由本机解析结果逐字节核对。另 12,000 个截断、越界、全零、异常数量、重复 ID 或保留位错误的包在进入 Apple 解析器前拒绝。另测 32 位毫秒回绕。系统私有框架本身未插桩。

## 复验

从仓库根目录运行。产物分别位于 native-input/build/start-0 和 start-1。

```sh
native-input/scripts/verify_input.sh
native-input/scripts/stage_usb_input.sh
python3 -B -m unittest matebook14-native/tests/test_references.py matebook14-native/tests/test_asset_hygiene.py
```

SDK 缺少 IOHIDPrivateKeys.h，用空头补齐 include。双模式均用 C++17、-Wall -Wextra -Werror。核对 MH_KEXT_BUNDLE、纯虚引用、KDK 导出和 328 个 IOHIDDevice、266 个 IOService 虚表槽。ASan/UBSan 主机测试覆盖 FIFO、帧边界、触点生命周期、集合分配失败、共享中断、200 次所有者睡醒、100 次核心状态机睡醒和 9 个传输故障位置。另行构建普通分配器版本，用 leaks --atExit 检查主机进程。

打包脚本无参数，自动重跑双模式和 ASan/UBSan。MT2 仿真在本机进程内调用 UUID 固定的 25G342 框架解析合成数据，覆盖 0–5 指、平移、按键、拒收重试、抬起与回绕。主机仿真不触碰输入设备。脚本仅对 START=0 临时副本做 ad hoc 签名，并在签名后复核 KDK 依赖版本、导入、虚表和纯虚引用。结果位于 `/tmp/native-input-usb-stage/`，含 FLMHTouchpad.kext、REVIEW.txt 和 SHA256SUMS。重复运行会保留上一版临时目录。仅供离线审查，无安装、挂载或重启操作。
