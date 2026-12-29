# FLMHTouchpad + FLMHKeyboard · Phase A3

MIT，限 MateBook 14 2024、Tahoe 25G342 x86_64。候选驱动无 Voodoo 链接依赖。[隔离启动记录](../native-platform/docs/NATIVE_POWER_SCHED_25G342.md)已有双输入加载和 Tier 1 只读检查通过的证据。**原始 PTP 自动接管未成立**。沿用转换层的会话仍须保留其依赖。按[整机路线图](../docs/native-macos-roadmap.md)核对 LPSS I2C / `PNP0C50` 到系统 HID 驱动的实际绑定，并实测手势、松键和睡醒恢复。

[LPSS / GPIO 映射与证据分层](hw/Mapping.md) 记录 BAR0、Community、组内位、所有权门禁与公开规格来源。默认 `FLMH_INPUT_ALLOW_START=0` 直接拒绝启动。START=1 仅供机主审查后在独立 U 盘实验。

[键盘、热键、背光、UVC 与环境光接管盘点](hw/Peripherals.md) 区分现役绑定和待验证功能。

## 键盘和 Fn 桥接

25G342 实机只读复核见 [Fn、媒体与背光](hw/Hotkeys.md)。运行 `python3 native-input/scripts/keyboard_snapshot.py` 可从仓库根目录检查 HID 元素、未知码和新版统计。已运行的旧包没有统计属性。

[Set1](keyboard/Set1.cpp) 接收已翻译的字节，区分 make/break、E0、Print Screen 假 Shift 和 E1 Pause。键盘 ID 1 是 Page 7 的 232 位位图，包含八个修饰键。锁定状态由系统处理。ID 1 的输出报告含 Num、Caps、Scroll 三位，工作循环合并最新状态后用 0xED 更新 LED。重复 make/break 去重。Consumer ID 2 是 Page 0x0C 单选择器，多键同时按下时取槽号最高者。媒体、静音、音量、屏幕亮度和键盘背光 Usage 见 [Fn](keyboard/Set1.hpp)。华为专有码全部为 `unverified_ec_scancode`，默认空表。构造时可传入生命周期覆盖解码器的最多 16 项 EcBinding，测试用编号纯属合成。

[FLMHKeyboard](keyboard/FLMHKeyboard.hpp) 继承 IOHIDDevice。包内的 [FLMHSet1Provider](keyboard/Provider.inc) 继承 IOService。默认 `FLMH_KBD_ALLOW_START=0`，两类均拒绝启动，沿用全栈离线清单的禁用匹配表，不含端口操作。仅 [构建脚本](scripts/verify_input.sh) 的 START=1 审查副本匹配 IOACPIPlatformDevice / PNP0303。所有者检查 PS2K、两个单字节资源、IRQ 1 及占用情况，打开节点后创建 HID 子设备。两个模式分别核对匹配表和虚表。PS/2 子设备使用本地标识 0x464c:0x4d48（FLMH），不声明 USB 厂商分配。25G342 的厂商名、产品名、VID、PID 虚表槽依次为 270–273。平台侧旧提示仍写着缺少提供者，未改动跨模块脚本。

[i8042](keyboard/I8042.hpp) 在同一工作循环处理 IRQ、PM 和 LED。唤醒时两次核对控制字，保留第二通道设置，开启翻译，停扫前有界清除残留扫描码和 AUX 字节。恢复默认值、选择扫描集 2、更新 LED 失败时记录日志并继续。IRQ 1 和翻译位写回后必须通过回读校验，停扫与启扫必须获得 ACK。睡眠和故障时先屏蔽事件源，再发送全零键位图和空消费键选择器，清除 E0/E1 前缀，最后尝试恢复原控制字。若 HID 拒收，睡前立即补发一次。LED 只有命令和数据都获得 ACK 才算同步。唤醒时若同步失败，首次定时回调重发最新状态，连续失败按 2 至 64 个定时周期退避，扫描保持开启。状态轮询间隔 10 µs，输入忙上限 200 次，单字节响应上限 2,000 次，RESEND 每字节最多重发两次。每次最多排空 64 字节，每 25 ms 允许 64 次中断，故障按 50/100/200/400 ms 退避。只在命令事务中等待响应，常态由中断读键。未验证固件时序、实际输出报告格式、IRQ 竞争及睡醒恢复。

批量输入上限 64 B，溢出、未知码、前缀中断超时 50 ms 或单键 30 s 未刷新均清键。发送失败在下一次调用重试双报告释放。超时是离线假设，长按不重复的修饰键可能被提前释放。

START=1 下，按顺序各按一次 Fn 组合键，松键后读取最近 32 条未映射码。下面一条命令按时间顺序输出十六进制。超过 32 条时分批读取。

```sh
ioreg -r -c FLMHKeyboard -a | python3 -c 'import plistlib,sys; n,*r=plistlib.loads(sys.stdin.buffer.read())[0]["FLMHUnknownScans"]; print(n,*(f"{r[i%32]:04x}" for i in range(max(0,n-32),n)))'
```

FLMHUnknownScans 第 0 项为累计数，其余 32 项循环覆盖，跨睡醒保留。启动时预建数组和数字，工作循环只更新槽值与计数，无按键日志或写入接口。读取与更新可能交错。普通未知码保留原字节，E0 保留两字节，含断码高位。测试 EC 入口以 0x10000 / 0x20000 标记按下 / 松开。现有提供者只接 PS/2，独立 EC、ACPI 事件和已有映射不会入环。正常键、假 Shift 和 Pause 不记录。

[键盘仿真](tests/keyboard.cpp) 驱动同一解码器和报告生成器，检查 200 轮睡醒、截断 E0/E1、异常嵌套前缀、丢断码、溢出、12,800 个连续坏字节、接收失败和并发时间戳更新。未加载键盘 kext，未验证系统枚举、真实 PM 通知和热键响应。

## 打字防误触

成功上报非修饰键首次按下后，键盘仅向 FLMHLpss 发送单调微秒时间，不传键值。触控板用原子最大值防止乱序覆盖。MtAdapter::bindTyping 默认窗口 250 ms，可传 0 禁用。窗口内忽略新触点，原有触点仍可移动、释放，物理按键独立传递。到期后立即接收新落指。打字期间被抑制且一直位于外侧约 1% 的触点，须抬起或移入内侧才解除抑制。休眠清空时间戳和边缘记录。边缘宽度是待实机校准的假设，不合成面积或压力。

两台 HID 设备各预分配一块报告缓冲区，串行工作循环在同步 handleReport 返回后复用。键盘在唤醒及每 40 次正常定时回调时更新 FLMHLpss 引用，按键中断内不创建匹配字典。服务晚于键盘发布时，首次匹配前的按键可能无法触发保护。

[联合仿真](tests/i8042.inc) 用虚拟端口和 IRQ 1 执行 START=1 提供者与 HID 子设备，覆盖 Shift、右 Ctrl、E0、媒体键、LED 期间穿插的断码、ACK/RESEND、输入忙、输出持续满、无应答、风暴、退避耗尽和 200 轮睡醒。模拟服务查找后，实际 FLMHLpss::message 接收打字时间戳。虚拟 GXTP7863 从两指增加到五指，经内核输出 0x44 和本机 MT2 解析器核对窗口内两指、窗口后五指及释放。

[打字回归](tests/stress.inc) 通过同一 Set1 和 Typing 在主机模拟跨设备通知，200 组共 6,000 帧，经下述真实解析器检查拖动、滚动、三枚新触点、边缘位移、按键 ID 2、抬指及窗口到期前后 1 µs。未实测内核服务发现、消息时延或实际手势识别。

[25G342 顶层回放](tests/Gestures.hpp) 在真实插件输出端检查打字时边缘误触无点击、无拖动，分别在 250 ms 边界起始轻点、双击、双指滚动和捏合。持指场景调用同一释放路径，要求 OutOfRange 回调出现，下一次轻点命中。插件输入为合成轨迹，实际睡醒与按键由独立的 PM 仿真覆盖。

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

按描述符解析。I2C 帧前两字节是含头的小端总长，复位完成为 0。普通输入接受声明长度 3–64 且不超过实收长度，忽略传输填充。只有完整 ID 4 可更新多指状态。IORegistry 的 MaxInputReportSize 65 含供应商集合，不可直接当作总线读取长度。

|HID 载荷偏移（去掉 I2C 头）|定义|
|---|---|
|0|报告 ID 4|
|1–25|五个 5 B 槽。首字节 bit0 Confidence、bit1 Tip Switch、bit2–3 填充、bit4–7 Contact ID。后接小端 X、Y 各 16 位|
|26–27|Scan Time，100 µs 单位，16 位自然回绕|
|28、29|Contact Count、Button 1 低位|

逻辑 X/Y 最大 3684/2176。物理最大 463/274，单位 0.01 英寸，换算 117.602 × 69.596 mm。现役引擎对应 11760/6959。只处理前 count 个槽，拒绝越界、重复 ID 和非零保留位。Confidence 清零按疑似掌压过滤，保留原始标志，不推断压力。显式抬起或 ID 消失均计算释放掩码。没有实测动态包来确认固件在所有手势下的排列。

GXTP 全幅映射到 641 D9 边界，有效边缘触点首帧即上报。低置信度或已知面积 ≥300 mm² 时释放对应 ID，机械按键独立保留。面积阈值为离线假设。665 B 描述符没有面积或压力字段，解码后 areaMm2 恒为 0（未知），面积分支仅用合成值测试。

`wake()` 重配 LPSS、读取并核对 HID 描述符、SET_POWER ON、等待 60 ms、RESET。描述符指定报告、输入、命令和数据寄存器。按 [HID-over-I2C §6.1](https://doczz.net/doc/8011254/hid-over-i-2-c-protocol-specification) 和 [上游输入读取](https://codebrowser.dev/linux/linux/drivers/hid/i2c-hid/i2c-hid-core.c.html#533)，中断直接读取默认输入寄存器，长度取 wMaxInputLength（32–64 B），不发送寄存器前缀。RESET 输入首次 NACK 时等待 1.5 ms 再读一次。调用方需串行处理 GPIO 73 和复位超时，分别调用 `interrupt()`、`resetTimedOut()`。收到零长度确认后重读并逐字节验证报告描述符。SET_REPORT Feature 3 发送 `03 03 00`（Input Mode 3，第二字节字段置零），Feature 5 发送 `05 03 00`（Surface 与 Button）。这两组是依据描述符和 PTP 语义构造的命令，未抓取真机总线回执。休眠发 SET_POWER SLEEP 并清空触点。RESET 前积压的非零帧在等待期间丢弃并重开电平中断。运行中收到零长帧按设备主动复位处理，重新校验描述符、重写两项 Feature 并释放旧触点。短鼠标帧和畸形普通包不进入多指解码结果，所有者释放旧触点。传输失败进入 fault。

## Apple 接口和离线边界

[25G342 证据记录](abi/25G342/Multitouch.md) 给出系统匹配字典、现役父子关系、报告 ID 筛选和 KDK 函数地址。现役 641 项要求 IOHIDInterface、VID 1452、PID 641、用途 1/2。GXTP7863 的 VID/PID 不符，ID 4 也未命中 V2 的多指报告分支。不能据 0x44 容量推导 Apple MT2 帧布局。KDK 只证明转发和回调。逐字节布局来自它直接链接的本机 25G342 MultitouchSupport，详见证据记录。

保留通用 IOHIDEventService Digitizer 集合的离线测试。MtAdapter 使用 Q16.16 坐标，按 ID 跟踪 0–5 指，过滤无置信度的触点，保留独立机械按键。16 位扫描时间按半周期判序。单帧可同时发出 5 个新触点和 5 个释放。畸形包在电源层释放已派发触点，静默兜底放宽到 2.5 秒，固件若停报更久仍可能误抬起。最后一指抬起后立即发送一帧空 MT2，让框架完成路径退出。见 [Boot #6 顶层回放](abi/25G342/Multitouch.md#boot-6-顶层回放)。已观察到苹果插件的指针、滚动和系统手势事件，仍待实机验证应用和桌面响应。

## 隔离启动路径

FLMHLpss 独占打开 PCI 15.0，保存内存解码状态，映射 BAR0。最多等待 5 秒查找 INTC1083，拒绝已有客户端，打开后映射资源 0。IOInterruptEventSource 订阅 GPI0 的 index 0。IOWorkLoop 串行执行中断、50 ms 定时器及 PM 回调。PMinit、joinPMtree 和 registerPowerDriver 由 PCI 所有者负责。上电回调重新校验窗口、控制器类型和 pad 权限。PM 应答只表示回调完成，RESET 确认仍异步等待，从发完 RESET 起 5 秒超时。等待期每次定时器回调也核对 GPIO 73 的使能和挂起位，处理父中断启用前已到达的请求。KDK 的 IOService::setPowerState 位于虚表第 253 槽（从 0 计）。GPIO 73 以使能和状态位共同认领，读设备后再清状态，固定 10 ms 窗内最多处理 16 次本引脚状态，含毛刺。超限时屏蔽并释放，其他引脚不计入。总线活动期间不发首条命令。风暴、NACK、部分读中断、忙超时或初次唤醒失败后，定时器按 50/100/200 ms 退避，每次上电最多重试三次。重新核验所有权、复位并重发 Feature 3/5。耗尽后停用事件源，断电取消待执行重试。时间和频率阈值待硬件校准。

仅在 RESET、描述符和 Feature 写入成功后创建 IOHIDDevice 子设备。总线仍逐字节验证 665 B 描述符并解码 GXTP ID 4。对外由 [HID 描述符](core/Mt2Hid.hpp) 声明 Apple 641 所需集合。下表基于 25G342 的现役 ioreg 与本项目主机仿真，新驱动尚未加载。

|层级|现役观察|A2 策略|
|---|---|---|
|IOHIDInterface|I2C，1452:641，VersionNumber 2052，LocationID 339738624，ReportInterval 8000|由 IOHIDDevice 返回相同数值，Product 为 Magic Trackpad 2，Manufacturer 为 Apple Inc.，不沿用模拟器序列号|
|PrimaryUsagePage / PrimaryUsage 和 DeviceUsagePairs|主用途 1/2，另有 1/1、13/5、65280/12|由描述符生成，主机检查集合顺序和报告位数|
|输入容量（含 ID）|2 为 8 B，0x3f 为 17 B，0x44 为 1388 B|保留 0x3f 集合，不合成其数据。MT2 只发有效长度 22–242 B|
|AppleMultitouchDevice|Multitouch ID 339738624，Sensor Surface Width/Height 11760/6959，30 列 22 行，ActuationSupported 为真|通过 LocationID、Feature 和系统 641 默认属性生成，待 U 盘核对|

MtAdapter 在内核过滤打字时新增的触点和低置信度接触后直接进入 Mt2Encoder。机械按键边沿先送 ID 2，再送 0x44。两次 handleReport 独立，记录已交付的按键状态，若后续路径失败，故障清理会补发松键并沿用未提交的帧序号。首次上电且无待释放状态时跳过空释放，避免在 HID 发布前发包。休眠屏蔽 GPIO，释放按键和活跃触点，最后一条 BreakTouch 后追加 22 B 空尾帧。拒收时仅重试未提交部分一次，随后发送 SLEEP 并禁用控制器。FLMHStats.lift_tails 只计成功送达的抬指尾帧，FLMHDiag.step 区分 off 与 sleep_fault。D3hot 返回时每 10 ms 检查 D0，最多四次。事务中断电导致 RAW_INTR_STAT 全 1 时记录 offline，跳过清中断及总线复位写入。停止时释放事件源、子设备、会话和映射，恢复 PCI 内存解码。上机仍需验证内核匹配、真实按键和抬起行为、PM 并发、共享中断和异常退出。

### 25G342 的 Feature 握手

只读 `ioreg -r -n VoodooInputSimulatorDevice -lw0` 显示现役 HID 的 MaxFeatureReportSize 为 1，描述符只有输入集合。保留这种布局。641 的 DefaultMultitouchProperties 已含 MT Built-In、ForceSupported 和 ActuationSupported 三个真值。它们属于系统下游默认值，不能证明 GXTP 有压感或振动硬件。上游未见独立 Built-In 键。AppleTopCaseHIDEventDriver 的 Trackpad::start 在 0x5bb9 调父类，V2::newMultitouchProperties 在 AppleMultitouchDriver 0x10691、0x10830 读取默认字典和 LocationID。

[应答表](core/MtFeatures.hpp) 由本机 KDK x86_64 解码逻辑与现役 AppleMultitouchDevice 属性推导，未抓取现役驱动的动态 Feature 事务。IOHIDFamily 的 IOHIDInterface 在 0x1fb32、0x1fb60 把 ID 放在 options 低字节。V2 在 0x100e7、0x10452 使用 Feature 类型 2，0xffd8、0x10018–0x10022 为 ID 加一字节再剥离。GET 缩短 IOBufferMemoryDescriptor 到实际长度。短缓冲拒绝且不写入。

|请求 ID|实现与依据|
|---|---|
|01 SET / GET|0x10591–0x1063b 写入 01、目标 ID，读取 01、目标 ID、00、负载长度 LE16。0x23b6、0x26ed 要求状态 0 和非零长度。睡醒或重试清除选择，未选择时拒绝查询。|
|D1 / D3 GET|0x52f5、0x5322–0x5441 解出 Family ID 129、小端 1、22 行 30 列、BCD 0x0395、最大包 1378。D3 取 12 字节负载，未解释的偏移 5–7 置零。|
|D0 / A1 GET|0x51a7、0x522e 对应 Sensor Region Descriptor 和 Param，按现役属性返回 15、6 字节。|
|D9 GET|0x528b–0x52ea 读取 16 字节 Surface Descriptor，含宽高和四个有符号边界。|
|7F GET|0x5450 接受 2 或 4 字节，选 2 字节表示虚拟设备无 Critical Errors。|
|DB 及其他未知请求|0x4f39–0x4f41 批量查询失败后转 0x5089 分项读取，列表见 0x4aa4。返回 kIOReturnUnsupported。无证据的模式、电池、电源写入同样拒绝。0x2cc0 检查电源回调。底层 GXTP 的 Feature 3/5 仍由独立唤醒序列处理。|

[握手仿真](tests/features.inc) 在每次模拟启动与故障恢复后经过 HID 虚方法核对数据、长度、错误码和选择重置。真实 Apple 驱动调用顺序、接管及睡醒需独立 U 盘确认。

## 端到端仿真

[启动测试](tests/start.inc) 用单线程 IOKit 替身执行同一份 START=1 所有者代码。模拟 PCI、MMIO、PM、IRQ 和 handleReport，验证资源冲突、事件源注册失败回收、配置锁复用、所有权恢复和 FLMHDiag 快照。模拟总线检查 30 B / 665 B 读取、SET_POWER、RESET、两个 Feature 的精确字节。连续 200 轮睡醒，每轮注入滞留回调，电平风暴、连续 NACK、部分读、持续忙各 50 轮。追加 500 轮对抗睡醒，D3hot 延迟 30 ms、器件 250 ms 才就绪、RESET 期间 GPIO 73 风暴、读取 7 字节后断电、读取 7 字节后 TX_ABRT 各 100 轮。每轮断言恢复 streaming、持指按压入睡后尾帧送达及 IRQ 关闭，交替拒收首个释放报告。另测初始 NACK、取消退避和重试耗尽。检查 0–5 指、点击、疑似掌压、释放，以及停止后模拟对象归零。

模拟 handleReport 捕获的字节直接交给本机 UUID 锁定的 MultitouchSupport 路径、鼠标解析器及 MTContact 转换函数，测试端不再二次编码。6,409 个主报告另有 1,701 个空尾帧。主报告含 4,000 帧基线（11,000 条路径）、800 帧零指风暴、600 帧带按键拖拽及睡眠释放、1 帧拒收恢复、8 帧键盘联测和 1,000 帧对抗睡醒按压与释放。另核对 3,402 个 ID 2 边沿。每帧头长 22 B，每条路径 22 B。真实驱动接管、坐标标定、手势识别和点击路由仍待实机验证。

[确定性压测](tests/stress.inc) 从 I2C 长度头、ID 4 到 MT2 + ID 2，种子 0x7863。12,000 帧、33,345 条路径覆盖单指移动和按下拖拽、双指滚动和缩放、三指拖拽、四指滑动、五指交错进出、乱序与整组换 ID。按原始轨迹独立核对坐标、阶段、时间、按钮与 ID 集合，再由本机解析结果逐字节核对。另 12,000 个截断、越界、全零、异常数量、重复 ID 或保留位错误的包在进入 Apple 解析器前拒绝。另测 32 位毫秒回绕。系统私有框架本身未插桩。

## 复验

`native-input/scripts/verify_input.sh --fast` 只构建 START=1，保留 KDK ABI、虚表和三组 ASan/UBSan 测试。打包始终运行全套验证。

编译默认使用可用的 ccache，设置 `HACKTION_NO_CCACHE=1` 可关闭。并行度默认取活跃逻辑核数，最多 8 项，可用 `HACKTION_JOBS` 调低。

从仓库根目录运行。产物分别位于 native-input/build/start-0 和 start-1。

```sh
native-input/scripts/verify_input.sh
native-input/scripts/stage_usb.sh
FLMH_STAGE_ALLOW_START=1 native-input/scripts/stage_usb.sh
native-platform/scripts/verify_native_all.sh
python3 -B -m unittest matebook14-native/tests/test_references.py matebook14-native/tests/test_asset_hygiene.py
```

SDK 缺少 IOHIDPrivateKeys.h，用空头补齐 include。双模式均用 C++17、-Wall -Wextra -Werror。核对 MH_KEXT_BUNDLE、纯虚引用、KDK 导出和 328 个 IOHIDDevice、266 个 IOService 虚表槽。ASan/UBSan 主机测试覆盖 FIFO、帧边界、触点生命周期、集合分配失败、共享中断、700 次触控板所有者睡醒、100 次核心状态机睡醒和 9 个传输故障位置。另行构建普通分配器版本，用 leaks --atExit 检查主机进程。

打包脚本无参数，自动重跑双模式、ASan/UBSan、独立 TSan 和 leaks。MT2 仿真在本机进程内调用 UUID 固定的 25G342 框架解析合成数据，覆盖 0–5 指、平移、按键、拒收重试、抬起与回绕。主机仿真不触碰输入设备。默认或显式 0 只向 `/tmp/native-input-usb-stage/` 发布 START=0。仅显式 1 向 `/tmp/native-input-usb-stage-isolated/` 发布 START=1，其他值拒绝。两处均对副本做 ad hoc 签名，复核签名、KDK 依赖、导入、虚表和纯虚引用，用 SHA256SUMS 覆盖双包与 REVIEW.txt。实验目录的 REVIEW.txt 包含单测、联测、冲突清单和回退步骤。重复运行保留上一版目录。脚本不会挂载、安装或重启，全栈检查只读取默认包。


### 25G342 启动门禁

两套模式均保留非空模块入口，START=0 仍在所有者的 start 拒绝启动。每个包的 HID 和所有者分别编译元类定义，避免 Clang 合并两个构造入口。核验脚本按 SDK 的 4 字节对齐检查 kmod_info 偏移 180 / 188，并检查入口与初始化指针的本地重定位、目标函数及包元数据。

START=1 同时执行 kmutil libraries。该机将 BootKernelExtensions.kc 文件直接传给 --repository 时可能报无法打开并返回 0，因此直接以 /System/Library/Extensions 目录调用，逐项核对导入符号的实际 BootKC 来源。签名后重复检查。以上均为离线证据，实机仍需核验 FLMHKeyboard 和 FLMHTouchpad 日志中的 IRQ、RESET 和 HID 上线状态。
