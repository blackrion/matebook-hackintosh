<!-- SPDX-License-Identifier: MIT -->
# MateBook 14 2024 深度空闲与合盖睡眠

## Tier 2E 首次 Deep Idle 实测（2026-12-28，25G342）

**本次平台与输入恢复正常，显示恢复失败，深度包驻留未达标。** 无 CpuTscSync。交流电下 21:08:50 +0800 进入 Software Sleep，21:10:29 由 RTC/Alarm 从 Deep Idle 唤醒，历时 99 秒。S0ixStandby 的 Sleep count 和 PCI generation 均为 1。这是一次定时唤醒，合盖和开盖尚待验证。无白果对照。

- 三个 MIT 驱动本轮均正常（3/3）。FLMHPlatformNative 的 wake_count 从 0 增至 1，背光恢复未报错，HWPVerified 为真。FLMHTouchpad 回到 streaming，重试增量为 0，输入和解码失败均为 0。FLMHKeyboard 的 led_syncs=2，recoveries 与 unknown_scans 增量均为 0。两个输入驱动未发布独立 wake_count。
- 现役 IntelXeFB 显示路径在唤醒后约 35 秒发生 WindowServer watchdog 超时，进程崩溃重启。21:11:03 的崩溃报告记载 DisplayID 0x23c001d8 未就绪，Active SurfaceID: 15，On Glass SurfaceIDs: 15。此次 GPU 故障计数无增量，无法凭这些计数排除显示恢复故障或定位具体驱动函数。
- 同次启动的睡前快照与醒后实测差分为 PASS。两端各 320,000 次 mach_absolute_time 采样均无倒退，跨窗口顺序正常。PASS 仅覆盖脚本检查项，显示恢复、深度驻留和全程内核日志另行判断。TSC 日志仅查最近 15 分钟（log_truncated=true），超出 5 秒标 log_timeout=true，日志读数为 null。Tier 2 独立验收仍要求内核 TSC 正证据。

### S0ixStandby 上一次睡眠硬件记录

Last C-state percent 显示 PC2=98%，PC6、PC8、PC9、PC10 均为 0%。Last halt C-state percent 中启动核 CC7=98%，PC2=98%。本次未发布 PC3、PC7，不能补零。Last IOE-P diagnostics 的 sleep 和 wake 两个 ungated 列表均含 TCSS。

|设备|PCI 地址|设备 ID|Last PCI D-states|
|---|---|---|---|
|GPU|00:02.0|7d55|D0 → D0|
|Wi-Fi|00:14.3|7e40|D0 → D0|
|VPU|00:0b.0|7d1d|D0 → D0|
|HECI|00:16.0|7e70|D0 → D0|
|XHCI|00:14.0|7e7d|D3hot → D3hot|
|TXHC|00:0d.0|7ec0|D3hot → D3hot|
|HDA|00:1f.3|7e28|D3hot → D3hot|

七个已记录设备中，前四个是本轮 D0 阻断排查对象。两个采样点均为 D0，与深度驻留为零同时出现。各设备的独立因果贡献还需逐项隔离验证。探针将最近一次硬件记录放在 `s0ix`，差分见 `after.s0ix`。缺少记录时 `d0_blockers` 为 `unknown`，清醒期 sysctl 差分单独报告。

## 早前清醒基线（以下为 Tier 2D 时段）

2026-12-28 14:37–14:42 +0800，FLMH，Tahoe 25G342，接交流电、开盖、亮屏、外接 HIKSEMI。仅观察。**本次启动禁止系统睡眠，未发生睡眠转换。当前包 C 状态缺测，无法复证历史 PC3–10 零增量，更无法归因到某个 PCI 设备。** 无白果对照。

从仓库根执行，JSON 仅输出选取的属性，不保存完整注册表或启动参数。

```sh
./hacktion counters
python3 -B native-platform/power/sleep_probe.py
python3 -B native-platform/acceptance/verify_tier2_live.py --stage 2d
```

## 早前清醒期实测

### 系统策略与睡眠路径

- kmutil 可见 FLMHPlatformNative、FLMHKeyboard、FLMHTouchpad，未见旧 FLMHPlatform、Voodoo*、CPUFriend 或其数据提供者。仍有 IntelXeFB、AirportItlwm 2.4.0、NVMeFix 1.1.3、S0ixStandby 0.11.3。
- pmset -g 与 IOPMrootDomain 均报 SleepDisabled=1。IOSleepSupported=true，AppleClamshellState=false、AppleClamshellCausesSleep=false。当前开盖且合盖触发未启用，单次采样不能验证开合事件是否送达。
- pmset -g custom 的 AC / 电池分别为 displaysleep 180 / 2 分钟，两者 sleep=0、standby=0、hibernatemode=0、lidwake=1、powernap=0、tcpkeepalive=1。自动空闲睡眠计时关闭。开盖唤醒、合盖入睡和写盘休眠各需独立验收。
- assertions 中 PreventUserIdleSystemSleep=1，caffeinate PID 3488、12051。PreventSystemSleep 和 PreventUserIdleDisplaySleep 均为 0。UserIsActive 来自 WindowServer 和 bluetoothd。不能把空闲断言解释为强制睡眠必败或持续亮屏锁。ExternalMedia=1，日志尾有 USB 0x4、HIKSEMI 14700000 和 IODisplayWrangler。
- pmset -g log 最近一对为 **12 月 23 日** 22:55:53 Clamshell Sleep → 22:56:28 Wake from Deep Idle，LID/Lid Open。历史日志跨启动。今日 S0ixStandby Sleep count=0、Total residency us=0，没有本轮唤醒失败样本。
- S0ixStandby 匹配 PNP0D80，注册 Sleep / Quiesce / Active / Wake 动作。FADT LOW_POWER_S0_IDLE=yes，DSM enabled，LPIT ok、8197 Hz，EC filter 开、EC GPE 0x6e enabled、EC wake 独立选项关，Deep Idle LTR ignore=0x2000000 (IOE_PMC)，D3 unbound devices=false。GPU 自报仅支持 Gen11/12，此路径不接管 7D55 显示恢复。上述为配置或累计值，未证明休眠动作执行成功。
- PKG_CST_CONFIG_CONTROL=0x74008008，驱动解码上限 C10、锁定。C-state meter=true 未提供清醒期 PC 增量。debug.flmhpm.cstate_info 缺失，探针与 counters 同报 unknown。LPIT、包 C 状态和显示 DC 分开计量。[历史窗口](NATIVE_POWER_SCHED_25G342.md) 12 月 27 日 PC2 不动且 PC3–10 为零，不能与本次跨启动作差。

### ACPI 与唤醒

IOACPIPlane 共 18 个目标节点。此机使用 LID、XHCI 命名。所有行均未直接发布 _PRW、_S0W。空位表示未发布；除 PWRB 外无 wake-type，除 LID 外无 wake-s0-gpe。PM 为本平面 Current/Max，0/2 行 CapabilityFlags 均为 0。

|节点|acpi-wake-gpe（十六进制）|PM|其他实证|
|---|---|---|---|
|LID|6e|—|S0 GPE 6e，S0ix 读取 _PRW 与 PRW0 均 6e|
|PWRB|—|—|type=1，S0ix 报 _PRW none、PRW0 6e|
|XHCI / TXHC|89 / 80|0/2|均绑定 AppleUSBXHCIPCI|
|RP01–04 / RP05|c0 / c1|0/2|共享号不能定位唤醒源|
|RP06、07、12 / RP08|6f / 0c|0/2|同上|
|RP09 / RP10、11|c2 / c7|0/2|RP10 下接 SN740|
|I2C0 / GPI0|— / —|0/2 / —|I2C0 服务侧另见 D0|

### PCI、电源与链路

IOService 全部 20 个 IOPCIDevice 的 Current/Max 均为 2/3、CapabilityFlags=258。下表另列子服务 PM。仅 RP10 和 PXSX 公开 pci-aspm-default=2。其余 18 个无此键，不足以判定禁用或适用性。无逐设备 L1SS 活动计数。25G342 KDK IOPCIFamily 可见 setPCIPowerState 和 setASPMState 独立入口。IOPM 序号不能直接换算 PMCSR 或链路驻留。

|设备@地址|DID（除 SN740 均 8086）|子服务 Current/Max 或额外证据|S0ix 报告的 D 态|
|---|---|---|---|
|MC@0|7d14|—|未知|
|GFX0@2|7d55|IntelXe 1/1，Framebuffer、Pipe 2/2|未知|
|TCPU@4|7d03|—|未知|
|RP10@6|7eca|IOPCI2PCIBridge 2/3，ASPM 2|未知|
|PXSX@0|15b7:5017|IONVMeController 2/2，ASPM 2|D0 pre-notify，仅为路径描述|
|pci@A|7d0d|—|未知|
|VPU0@B|7d1d|—|未知|
|TXHC@D|7ec0|AppleUSBXHCIPCI 2/3|未知|
|XHCI@14|7e7d|AppleUSBXHCIPCI 3/3|未知|
|pci@14,2|7e7f|—|未知|
|CNVW@14,3|7e40|Wrapper、AirportItlwm 1/1|未知|
|I2C0@15|7e78|FLMHLpss 1/1|D0|
|I2C1@15,1|7e79|—|D3|
|HECI@16|7e70|—|未知|
|UA00@1E|7e25|—|D3|
|SPI0@1E,2|7e27|—|D3|
|LPCB@1F|7e02|—|未知|
|HDEF@1F,3|7f50|AppleHDAController 2/2|未知|
|SBUS@1F,4|7e22|—|未知|
|pci@1F,5|7e23|—|未知|

SN740 的 apst=true，SMART Verified，16.0 GT/s x4。S0ix 睡眠计划 00:06.0 → 01:00.0，CTL1 40723c01/40720001、CTL2 29、阈值 116000 ns。尚无睡眠期 L1.2 进入或唤醒恢复证据，APST 开关也无法证明 NVMe 进入特定 PS。Wi-Fi、音频、主 XHCI、显示子服务均在各自最高报告档，采样时系统有活动。

### 显示

IntelXeFB 的 debug.intelxefb_{psr_stats,dmc_stats,panel_snapshot} 实读 10 bpc，DMC 2.23 loaded=1、failures=0。PSR eligible=1、psr2_ready=1、setup_us=55、vblank_us=520，但 enabled=requested=psr2_active=0，reason=opt-in-disabled、psr2_reason=not-requested。alpm=00、link=00/0 在未请求状态不足以判定面板能力。FBC 读 0x43208 bit31 为 0，未见失败原因。dc_requested=dc_allowed=dc_state_en=dc5_count=0，dc_reason=off。无 DC6 独立计数。

只读对照 IntelXeDisplayPower.hpp 的 request、psr2Plan 与 DC 门控。UMA Display 14 pipe A，EDO142 2880×1920，要求 Y 坐标、ALPM/AUX 回读有效、粒度与消隐合规、12 行覆盖 42µs 唤醒、latency < 15、四通道 HBR2/HBR3，短消隐还需 eDP rev ≥ 5。PSR2 活动且 DMC 已加载才允许请求 DC5 或 DC6。FBC 需单独验证压缩缓冲、平面格式和失效同步。

## 需实机单变量实验验证

以下仅为后续授权实验设计。固定供电、亮度、120 Hz、10-bit、负载和外设，每步保留原值，失败即恢复上一步。先补可读的原生只读包计数，分别测亮屏静置、息屏各 60 秒，三轮取起止增量。缺项或回退标未知。合盖另测，要求睡眠记录、Sleep count 增量、LPIT 增量和唤醒原因一致，复查内屏、输入、音频、网络、存储与电池消耗。

|顺序|单变量与判据|
|---|---|
|1 策略|先由所属任务正常释放两条 caffeinate，逐条复查 assertions。另轮仅解除 SleepDisabled 并复查 root 域，分别测手动和合盖。自动睡眠另轮设有限 sleep 时间，显示另轮缩短 AC displaysleep。保留原配置以便恢复。|
|2 外设|确认非启动依赖后安全弹出并移除 HIKSEMI，核对 USB 断言消失。分别隔离 Wi-Fi 流量、音频流和 I2C 活动，对照相同窗口的 PM、唤醒和包计数。|
|3 显示|原生 XeFramebuffer 接管后先验 DMC 恢复，再单测 PSR2 静帧进入和翻页退出，独立测 FBC 正确性，之后分轮允许 DC5、DC6。要求硬件计数推进且无黑屏、闪烁、漏翻、色差和恢复回退。|
|4 NVMe|单独撤 NVMeFix，复核 SMART、链路、APST、睡前与恢复后的 L1SS、存储超时。另轮撤 FTSC-OFF，观察 TPL1、I2C1 D 态和触控板中断。|
|5 四表|在下列每表独立试验中固定 S0ix 版本，AC 和电池各做三次合盖、开盖与按键唤醒。出现漏唤醒、秒醒或事件丢失就保留对应表。|
|6 S0ixStandby|原生路径具备 LPIT 与恢复观测后才独立撤除。比较 DSM、EC 事件、NVMe 恢复、深睡耗电与实际唤醒。若仅丢失仪表且无替代证据，暂缓签收。|

四表源码实际位于 matebook14-native/board/flmh-2024/acpi/sleep-lab/。

|SSDT|作用与退场门槛|
|---|---|
|DEEPIDLE|Darwin 下 _SB.LPS0 与 _GPE.LXEN 返回 1。未证明调用。去掉后仍能进入 Deep Idle 且 LPIT 推进才退。|
|LIDWAKE|提供 LID._PRW 包 (0x6e,3)。撤后须复查双 GPE 与原生开盖唤醒。|
|LID-PRW0|另设 PRW0 (0x6e,3)。保留 _PRW，确认无辅助包也能开盖且不秒醒。|
|PWRB-PRW0|另设 PRW0 (0x6e,3)。当前未见 _PRW，须独立验证电源键能从深睡唤醒。|

## 2D 验收边界

2B、2C 各 19/20，均仅混合调度失败。2D 为 19/23。dualq、XCPM=1、原厂向量 native_apple_stock、TPDX=false 均在。当前无 IntelHybridCores，仅一个性能级 16/16。2D 要求恢复该驱动、4/8 + 8/8、唯一 hcpower=2,2（本次 4,4），保留 CpuTscSync 与 S0ixStandby。NVMeFix 仍在，原生控制器和盘况正常。未见 TPL1。compat/SSDT-FTSC-OFF.dsl 在 Darwin 清 TPLT，故以唯一 TPL1/FTSC1000 重现作为解除屏蔽的正证据，缺失时拒绝通过。枚举无法证明 AML 文件已删除或触屏可用。2D 通过也不能替代睡眠实测。
