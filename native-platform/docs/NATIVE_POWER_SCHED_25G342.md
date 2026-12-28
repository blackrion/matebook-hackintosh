<!-- SPDX-License-Identifier: MIT -->
# Phase D6 · 25G342 原生 CPU 电源与调度

2026-12-28，MateBook 14 2024，125H，Tahoe 26.7.3 x86_64。此次只读观察对应任务所称 Boot #6，系统记录启动于本地 12:08:51。序号来自交接，不能由开机时间独立证明。

**结论**　原生候选将 HWP 请求交给 XNU，平台驱动只读。现机仍加载旧平台、CPUFriend、IntelHybridCores 和 CpuTscSync，不能用它签收已完全退场的调度或功耗。_CPC 消费尚无实证，维持四表，不注入推测的 CPPC 包。

## 从系统资源到 XNU

- 只读检查系统 IOPlatformPluginFamily.kext/Contents/PlugIns/X86PlatformPlugin.kext。系统目录有 Info.plist 和 Resources，无独立 MacOS 文件。25G342 KDK 同路径 Contents/MacOS/X86PlatformPlugin 的 x86_64 UUID 为 97FBAF04-1036-3082-BD97-B3D9E58D6785，与 kmutil showloaded 相同。下列偏移取自 KDK，内核地址未经运行时滑移。
- ioreg 中 X86PlatformPlugin 已 matched、active，IOProviderClass=AppleACPICPU，IOCPUNumber=0，IOResourceMatch=ACPI，CPUOnACPower=Yes。IOPPFDiagDict.ResourceName 为 Mac-E1008331FDC96864.plist。CPUPStates 共 42 项，从 4500 到 400 MHz。KDK 的 isXcpmWorthy、get_pstates_xcpm、sleepPolicyHandler 分别位于 0x9a0、0x1508、0x2a4a。列出 P-state 不等于实测频率。
- 比较资源和服务的 IOPlatformPowerProfile.FrequencyVectors，三段均各 7668 字节，每段有 2 字节不同。按索引列出 SHA-256 前 16 位，0/1 从 1f784b05acb52dd5 变为 fa7de9362fb2cf78，2 从 72ad5e099658d1b8 变为 4caffad86d923094。不能假定系统资源原样生效，也未单独归因给 CPUFriend。machdep.xcpm.mode=1，pcps_mode=2，vectors_loaded_count=1，hard/soft 上下限为 45/4 个 100 MHz 单位。加载次数与数组长度含义不同。
- KDK kernel 的 _xcpm_frequency_vector 在 0xffffff8000e01b08，_xcpm_transform_vector 在 0xffffff80004053e0。_xcpm_hwp_enable 自 0xffffff800040b030 起，0x…b047 选择 0x770、0x…b04e 写入，0x…b063 选择 0x774、0x…b068 写入。另有 _xcpm_hwp_idle_epp（0xffffff8000e026d4）。这是内核内建路径的静态证据。实机 io_epp_boost_enabled=1、epp_override=0，不提供各核当前有效 EPP，也不能证明这次启动执行了每一条指令。
- kern.sched=dualq，KDK _sched_dualq_dispatch 在 0xffffff8000eeb910。hw.nperflevels=2，Performance 为 4 物理/8 逻辑，Efficiency 为 8/8。该枚举不能区分 LP-E，也不能证明某个 QoS 线程必落在指定核。boot-args 见 -flmhpm、flmhpmepp=48、flmhpmeppbat=128、hcpower=4,4、hcboost=0。前者属于现役平台配置，后两项是混合核适配参数。不能把它们当成 Apple 的 EPP 接口。未见显式 sched 或 xcpm 参数。
- getCPUCStates 在插件 0x622e，0x6256 引用 ACST，0x627f 引用 _CST，0x62ad 有两者求值失败的诊断。内核 _xcpm_cstate_table 在 0xffffff8000e01c38，_xcpm_idle 在 0xffffff8000402440。本机 io_cst_control_enabled=1、deep_idle_count=0。该计数不能代替封装驻留 MSR。插件未检出 _CPC 字面量，也未获得运行时 _CPC 调用证据。不能由 _CST 推出 CPPC 或 EPP 接管。
- 固件侧只接受可核对的处理器对象。后续须逐 CPU 对齐 MADT、APIC、SMT、CPUID 与 _CPC 的最高、标称、最低非线性和最低能力，确认寄存器描述及包版本，再验证 Apple 消费方和实际请求变化。_CST 另查可用空闲状态、延迟和固件返回。未获得这些证据前不伪造性能数值、不改 AML、不改 PL1、空闲表及调度器。对照实验应分别隔离现役适配，参见[退场审计](../sched/dualq_audit.md)。

## 平台驱动边界

FLMHPlatformNative 只负责板级温度、双风扇遥测、键盘背光及睡醒恢复、只读 HWP 健康和 FLMHPlatformDiag。没有 MSR 写后端、调度钩子或 EPP 目标。按启动、供电变化、唤醒事件采样，供电未知或休眠时 HWPVerified 为假。16 个逻辑 CPU 都通过身份、拓扑、能力和请求读取后才报告成功。CPU0 的 ObservedEPP 是 0x774 请求字段，epp_before/after 同源。package_epp_mask 位 i 表示该核包控制位置位且本地 EPP 有效位未置位，不能从本地字段推断生效值。各核不同不是故障。

只使用 rdmsr_carefully。未发现可供此 Kext 使用的 wrmsr_safe，内核内部有写路径不能推出第三方 KPI 可用。verify.py 对两种产物检查无裸 RDMSR/WRMSR、_kmod_info 重定位、IOService 虚表、KDK 与声明的 KPI，START=1 另用 kmutil libraries --boot-path 验 BootKC。对比同编译参数的前后对象，唯一删除的导入为 _kOSBooleanTrue，来自已去掉的交互档判断。START=0/1 分别为 288/314 导入，266 槽，纯虚引用 0。ASan、UBSan、TSan 与 leaks 为主机模拟证据。

## 复核入口

在仓库根执行。只读探测会将脱敏前的设备和进程信息写入本机私有临时目录。

```sh
./hacktion counters
sysctl kern.boottime kern.sched hw.nperflevels hw.perflevel0 hw.perflevel1 machdep.xcpm kern.bootargs
kmutil showloaded
ioreg -r -c X86PlatformPlugin -lw0
pmset -g assertions
pmset -g custom
pmset -g
python3 -B -Werror native-platform/power/blockers.py --live-assertions
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk/System/Library
P=$K/Extensions/IOPlatformPluginFamily.kext/Contents/PlugIns/X86PlatformPlugin.kext/Contents/MacOS/X86PlatformPlugin
ipsw macho info --symbols "$K/Kernels/kernel" | grep -Ei 'dualq|xcpm.*(hwp|vector|idle|cstate)|wrmsr_safe'
ipsw macho info --symbols "$P" | grep -Ei 'xcpm|cstates|sleeppolicy'
otool -tvV "$P" | grep -E 'ACST|_CST|_CPC'
```

## PC3–PC10 只读排查

[脱敏快照](POWER_25G342_BOOT6.json) 保留最后一组起止读数、各 PCI 节点暴露属性、USB 和 XCPM 状态。没有更改策略、终止进程、断开设备或使显示器睡眠。三个窗口均为 AC 活跃桌面，后两组仍有其他开发负载。包功率为两个瞬时读数，不能当作均值。

| 12 月 28 日窗口结束时间 | 时长 | 包功率起止 W | 可匹配进程数 | 进程中断唤醒合计 /s | 包空闲唤醒 /s | PC2、3、6、7、8、9、10 增量 |
|---|---:|---|---:|---:|---:|---|
| 12:17:47 输入构建中 | 5.228 s | 46.634 → 45.573 | 366 | 3021.40 | 0 | 全 0 |
| 12:26:26 总检期间 | 5.181 s | 39.647 → 33.312 | 356 | 2210.91 | 0 | 全 0 |
| 12:27:41 本轮构建后 | 5.149 s | 28.466 → 16.454 | 360 | 2006.11 | 0 | 全 0 |

- **输入与历史**　历史审计目录 `.devtools/audits/20261227-0009` 的 shutdown.txt（12 月 26 日 23:39:58）列出 VoodooGPIO、VoodooI2CServices、VoodooI2C、VoodooI2CHID、VoodooInput、PS2Controller、PS2Keyboard。当前 kmutil 没有这七项，原生双输入均加载。该关机记录早于 explore-05.power 记录的 23:40:51 开机时间，不能将二者冒充同一启动的配对快照。
- **历史数值**　12 月 27 日 00:09:23 至 00:10:37，before.counters 与 before.end.counters 记录包功率 11.064 → 10.620 W，PC2 保持 3472645254，PC3–10 为零，PSR 和 FBC 均为零。00:16:30 的 explore-05.power 是 13.011 s 滚动负载，Intel 模型包功率 11.50 W，ALL_TASKS 中断/包空闲唤醒 4110.27/0 每秒，包 C2–C10 各为 0.00%。现机无提权运行 powermetrics 被拒，改取 Darwin proc_pid_rusage v0，两端按 PID 和进程启动时间匹配，排除重用、回退及不可读项。该和数不覆盖全部任务，也不等于硬件 IRQ 速率。旧快照不能与新读数计算改善百分比。缺同负载、同供电、同设备及同统计口径的 Boot #1 前后 A/B。
- **系统睡眠**　pmset -g 显示 SleepDisabled=1，custom 的两档 sleep=0、standby=0，交流 displaysleep=180，电池为 2。两个 caffeinate 持有 PreventUserIdleSystemSleep，WindowServer 有 UserIsActive，未见内核断言。这些解释系统空闲睡眠限制，无法单独证明运行态封装不降态。
- **显示**　10 bpc，PSR2 ready=1 但 requested/active=0，FBC=0。DMC 2.23 已载入，dc_requested=dc_allowed=0，dc5_count=0，dc6_count 未暴露。可以确认显示节能路径未启用。需要在同一工作负载下分离显示亮灭和各状态的影响。
- **PCIe**　20 个节点 IOPM 均为 2/3，只有 RP10@6 和 PXSX@0（15b7:5017）报告 pci-aspm-default=2，无 L1SS 属性。默认值不证明协商结果，IOPM 索引不等同 PCI D-state。未获得实际链路驻留与 LTR，不能归因于 NVMe。
- **USB**　仅见 HS10 蓝牙与 HS09 摄像头，PM 均 2/2、PowerOverrideOn=true，设备和接口未见明确挂起或远程唤醒属性。旧记录的接收器、HIKSEMI、2.5G LAN 三个外设断言本次均不在，PC3–10 依然为零。不能判定选择性挂起能力或将其中之一认定为必要阻断项。
- **CPU**　0xE2=0x74008008，lim=8、lock=1，核心 CC6/7 非零，PC2 累计 2360441772，深态累计全零。最后一窗旧平台 rescaled 增量 11766，IA 功率 23.032 → 11.511 W。高活动和仍在运行的旧策略是混杂因素。没有独立测量证明单一根因，也没有证据表明更换输入已恢复深态。

## 审查包复验

基于主干 a86b7549。输入、平台重建两种 START。图形、媒体复用本机已有主干离线包，在副本上复核签名、依赖和导入表。Tier 3 保留两份导入表、Discovery.md 和 discovery.txt。XeGraphics 的 BootKC/SystemKC 各 358/386，XeFramebuffer 各 313/97，不能只靠 BootKC 注入。只读 Tier 1 八项通过。Tier 2/3 在当前启动返回 LEGACY_BOOT_DETECTED，缺少平台及 Xe 原生服务，尚无实机签收。

| 审查包 | 已校验文件 | SHA256SUMS 的 SHA-256 |
|---|---:|---|
| Tier 1 | 12 | `56eb3a390ad37ebff12a4cf24b1a53c6571909877934384aa758d0ae339f3ebb` |
| Tier 2 | 15 | `193b52f3c2b66f46680d93cbef56e53222dedb4fcabf143f80a412de274098a3` |
| Tier 3 | 31 | `5824bca527addbade202690c35e6f568e949617c5fb7864ca81112c65a342064` |

总检 offline_ready=true、live_boot_verified=false。默认输入、平台、图形包 START=0，隔离审查包 START=1。以上摘要仅对应本轮临时目录，重建后以新清单为准。
