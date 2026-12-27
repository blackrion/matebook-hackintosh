# Stage 3a · FLMH-XX-PCB 睡眠、显示节能与触控板

**本机 25G342，2026-12-27 17:38:10 +08:00 开始，交流电、亮屏、有负载。** 已定位 PSR 和 DC 的软件门控。尚未定位 Package 深驻留的唯一阻塞源，也未证实 FBC 硬件不兼容。当前 Apple 触控板服务经过报告转换才匹配。没有真机白果对照、静置功耗、睡眠循环或新驱动验收。

## 复测与口径

在仓库根目录使用系统 Python 3 和已安装的同版 KDK，无第三方 Python 包。

```sh
./hacktion counters
python3 -B -Werror matebook14-native/tools/native-bringup/platform-audit/audit.py
python3 -B -Werror matebook14-native/tools/native-bringup/platform-audit/test_audit.py
```

[采样器](../../matebook14-native/tools/native-bringup/platform-audit/audit.py) 先取 counters --json，再对同一 pipe、epoch 的 sysctl 作两次差分，最后读 IOService、断言、日志、内核扩展及匹配表。各源有时间差。校验通过才原子替换 `/tmp/platform-audit-out/audit.json`（0600，含本机进程和设备信息，留在本机）。离线测试覆盖字段缺失、计数回退和 epoch 切换。换代后缺少旧 sysctl 会使当前基线校验失败，届时需由原生驱动提供等价观测。

- `counters` 是首次快照，`samples` 为原始端点，`rates` 用单调时钟采样中点计时。VBlank 用 phase_stats 的 vbl.irq_to_thread 样本数，硬件帧和翻页用 frame_trace_summary 的 last_hw_frame 和 flip_n。计数回退或换代时频率为空。IRQ 样本率和翻页率均不能代替应用帧率。
- `registry` 保留路径、类、ID、子类和筛选属性，二进制为 hex。input 包含 I2C0 全子树及独立 ACPI、GPIO 服务。属性缺失或 null 表示未观察到。PCI 的 ASPMEnabled、L1SSEnabled、D3State 和 USB 的 Suspended 是可空字段。另保留原始相关键。IOPowerManagement 序号不可直接换算为 D 状态、U 状态或链路驻留。
- `pm.by_device` 只按名称筛选，须与完整 assertions 交叉看。recent_wakes 取日志末八条实际 Wake/DarkWake 或原因行，可能跨启动。kexts 记录加载，绑定以设备树为准。

## 深驻留排查顺序

本轮 Package / IA / GT 为 **44.305 / 36.754 / 1.477 W**，是 FLMH 遥测快照，非整机插座功率。PC2 累计 2175229524，PC3、6、7、8、9、10 各为 0，2.019 秒内七档增量全部为 0。没有 PC4、5 数据。idle_diag 运行约 27588 秒，16 个 CPU 的 CC6/7 有推进。E2 报 lim=8、lock=1，不能据此认定封装一定能进 PC10。

|顺序|已测证据|下一轮单变量判据（本轮未执行）|
|---|---|---|
|先控制负载与睡眠策略|SleepDisabled=1、sleep=0、displaysleep=180，两个 caffeinate 持有空闲睡眠阻止，ExternalMedia=1，PreventSystemSleep=0。最后一条为 12 月 23 日 22:56:28 Deep Idle 后 LID/Lid Open，早于本次启动|把系统睡眠资格与工作态 Package 驻留分表。待任务自然结束、同电源同亮度静置，先测 60 秒三轮的 IA 和各 PC 增量。只有机主另行恢复睡眠条件后才做合盖与唤醒验收。禁止由 sleep_dis 推导 PC3 必为零|
|1 显示域与 GT|DC 未请求，PSR 未请求。GT rc6_valid=1，rc6_raw 从 0xfcf4ed68 到 0xfd0088ed，有推进，不能说 GT 从不进 RC6。旧栈累计 fallback=768，missed_irq=0|比较静帧、局部更新、持续翻页、自然息屏。同步观察 RC6、forcewake、DC 进入次数、PC 增量。原生替换前后保持负载一致，核对提交线程唤醒、IRQ、驻留与功耗，不能预先计入旧栈退场收益|
|2 USB/XHC|XHCI 与 TXHC 绑定 AppleUSBXHCIPCI。USB Receiver、HIKSEMI、2.5G LAN 有内核 USB 断言。另见摄像头和蓝牙，五个设备 CurrentPowerState 均为 2，无明确挂起读数|独立测试环境逐件隔离外设，保持启动介质与挂载数据安全。比对断言、端口挂起、控制器电源状态及 PC 增量。断言消失但 PC 不变则降级该假设|
|3 PCIe 与音频|RP10 → PXSX 15b7:5017 → IONVMeController，两端 pci-aspm-default=2。CNVW 8086:7e40 → IOPCIEDeviceWrapper → AirportItlwm，HDEF → AppleHDAController。未见独立 Thunderbolt/USB4 类。NVMe、Wi-Fi、音频均无同名活动断言|依次对照磁盘闲忙、网络闲忙、音频流停止和外接扩展坞。需根端和端点 Link Control、L1SS 控制与驻留、PMCSR、NVMe APST 实测。当前无这些完整读数，TXHC 不能证明 TB 在线，默认值不能证明 L1.2 已生效|

CPU 侧为 dualq、XCPM mode=1、两级 Performance 4 物理/8 逻辑、Efficiency 8/8。IntelHybridCores 掩码 P=0xfe01、E=0x1fe，首次 bg E/P=5002976/49754、fg P/E=269678159/34773743、hc_boost=0。这是驱动累计分类计数，不能替代线程驻留追踪。FLMHPlatform、IntelHybridCores、CPUFriend、CpuTscSync、S0ixStandby 均加载。hwp_on=1、epp_ac=48，未见足以验证每核 _CPC 的属性，E 与 LP-E 身份及缺失线程原因仍未知。保持这些变量固定，待原生拓扑、HWP、时间同步及睡眠分别通过前后台调度和唤醒对照再逐项评估退出。

## XeFramebuffer 直接接管的验收输入

IORegistry 的 IntelXeFBModes 列出 2880×1920 @119.99 及三个其他模式，列表本身不决定当前扫描尺寸。实测 VBlank 120.36 Hz、硬件帧 120.36 Hz、Flip 75.78 Hz，effective_depth=1、two_surfaces=0。内屏 pipe 0 live=1，四通道，bpc=10、plane10=1、dither=0、DSC=0。目标保持 2880×1920、120 Hz 和十位输出。

1. **PSR2**。psr_stats 显示 eligible=1、psr2_ready=1、y_coord=1、SU 4×4、setup 55 µs、vblank 520 µs。直接门控为 opt-in-disabled、requested=0、psr2_reason=not-requested。vrr_on=0、vrr_blocked=0。没有证据把本轮停用归因于 120 Hz、VRR 或双缓冲。新驱动在 modeset 和唤醒后重读面板能力、链路训练、ALPM、选择性更新粒度和时序。以 GPU fence 完成和脏区为依据，覆盖鼠标、色表、跨进程写入和换面。静止需观测进入，更新需验证及时退出、无旧帧和 AUX 错误。
2. **FBC**。panel_snapshot 的 fbc=0 来自 [IntelXeFB.cpp](../../intelxe-mtl/kernel/IntelXeFB/IntelXeFB.cpp) 2632 行 live 时读取 0x43208 高位。1339 行将同一位交给 [IntelXeBpc10.hpp](../../intelxe-mtl/kernel/IntelXeFB/IntelXeBpc10.hpp) 296 行，现有十位准入在 FBC 已开时拒绝。此反向检查不能解释谁关闭 FBC。未见该路径提供 FBC 拒绝原因或主面压缩启用流程。原生实现应先报告可压缩面格式、stride、Tile4/DPT、旋转、压缩缓冲空间与对齐、写入失效和重压缩结果。逐项确认十位与 FBC 并行能力，分开统计 enabled、实际压缩与拒绝原因。
3. **DC5/DC6**。dmc_stats 显示 DMC 2.23 loaded=1，dc_requested=0、dc_allowed=0、dc_reason=off、dc_state_en=00000000、dc5_count=0。没有独立 DC6 驻留证据。按固件加载、管线水位、power well 引用、AUX/翻页事务排空、唤醒延迟预算逐级放行。分别导出 DC5/6 进入、退出、超时及恢复结果，失败时恢复原扫描和色彩状态。
4. 在同一固定模式先分测 PSR2、FBC、DC，再交叉验证单面/双面、VRR 关/开、静帧/滚动/视频及唤醒。每格记录像素校验、十位回读、欠载、迟到翻页、IRQ、功率及各驻留增量。没有组合实测前不声明硬件互斥或兼容，不以降帧或降位深通过。

## 触控板最小边界

本机 I2C0@15（pci8086,7e78）控制器中断为 io-apic-0，TPDX 设备中断为 GPIO，gpioPin=73、gpioIRQ=8。两者位于不同层次。[SSDT-TPDX.dsl](../../matebook14-native/board/flmh-2024/acpi/ssdt/SSDT-TPDX.dsl) 的 Darwin _STA、GXTP7863 / PNP0C50、7 位地址 0x5D、400 kHz、_DSM 描述符地址 1 与在线节点一致。源码 GPI0 0x49 为低有效电平、ExclusiveAndWake，唤醒能力仍需实测。设备树一致性不能证明本次加载的 AML 文件版本。

系统和 KDK 的 AppleIntelLpssI2C 匹配项均为 `0x80608086&0xc278ffff`。实际 ID 掩码后为 0x42788086，目标为 0x80608086。AppleIntelLpssI2CController 又要求 AppleIntelLpssI2C provider。当前两个原生驱动都未绑定。仅补 PNP0C50 无法补齐这两层。

实测 I2C0 下依次为 VoodooI2CPCIController → VoodooI2CControllerNub → VoodooI2CControllerDriver → TPDX → VoodooI2CHIDDevice → IOHIDInterface → VoodooI2CPrecisionTouchpadHIDEventDriver → VoodooI2CMultitouchInterface → VoodooI2CNativeEngine → VoodooInput → VoodooInputSimulatorDevice → IOHIDInterface → AppleMultitouchTrackpadHIDEventDriver → AppleMultitouchDevice。另有 Actuator、Trackpoint 分支，完整树见 JSON。

原始 VID/PID 为 10182/480，模拟后为 1452/641。两份 AppleTopCaseDriverV2 的 Mac SPI MT - TopCase - 641 匹配 IOHIDInterface、1452、641、UsagePage 1 / Usage 2。在线上层为 Magic Trackpad 2、Transport=I2C、TrackpadEmbedded=1、MTEventSource=1、ReportInterval=8000。此属性不能证明 Goodix 原始报告可被直接消费。先验证报告格式、触点生命周期、时间戳及 feature report，再裁转换层。

|现役组件或仓内候选|判定与退出条件|
|---|---|
|VoodooI2C 2.9.2|替换为只服务 7e78 的 PCI、电源、时钟、总线事务、超时恢复及睡醒重初始化实现。冷启和唤醒都能稳定读描述符后退出|
|VoodooGPIO 1.1|保留至 GPI0 pin 73 电平 IRQ、屏蔽、确认和唤醒恢复已由最小控制器接管，无轮询、无中断风暴|
|VoodooI2CHID 1|替换 PNP0C50 描述符、复位、电源、输入和 feature 事务，确认最大长度、短包和多指释放正确后退出|
|VoodooI2CServices 1|现有服务及日志随旧依赖保留，所有消费者迁移且无链接依赖后删除|
|VoodooInput 1.1.6|最后评估退出。先证明原始或最小转换后的 IOHIDInterface 能稳定匹配 Apple，手势、按压、掌拒、睡醒与设置持久化通过后才删除模拟设备。Actuator 与 Trackpoint 分支按实际消费者分别核销|
|AppleTopCaseHIDEventDriver、AppleMultitouchDriver|保留系统事件、设备和用户客户端，禁止重复派发|
|VoodooPS2Controller、PS2Keyboard 2.3.7、SSDT-PS2VIS|属于键盘，保留至独立键盘路径含热键、唤醒通过，不能随触控板删除|
|SSDT-TPDX|现阶段保留，直到 OEM TPD0 能提供等价父子关系、_CRS、_DSM、IRQ 且仅枚举一次|
|SSDT-FTSC-OFF|兼容区隔离 I2C1 的 FTSC1000。当前 I2C1 无子驱动，无法推断该表加载。限定 7e78 后经冷启动、关机和睡醒无误探测才可撤|
|SSDT-EC-USBX、BAT0、BTMP、RTCAWAC、PLUG-ALT|分别按 EC/USB 供电、电池、电温、RTC、CPU 插件绑定验收，均无触控板删除依据|
|sleep-lab 的 DEEPIDLE、LIDWAKE、LID-PRW0、PWRB-PRW0|实验候选，未证实加载。分别以空闲进入、开盖唤醒、盖子和电源键唤醒源对照验收，禁止混入输入迁移|

本轮没有证据支持立即卸载任一现役传输组件。最小实现可合并服务，仍需覆盖控制器、GPIO、HID-over-I2C 和经验证的上层报告契约。
