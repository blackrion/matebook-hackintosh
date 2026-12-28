<!-- SPDX-License-Identifier: MIT -->
# FLMH 25G342 · Tier 2B / 2C / 2D 逐项退场

当前只签收 2A 的 17 项快照。以下顺序供独立测试盘后续实验使用。每次保留上次已验启动组合、配置差异、启动时间和原始 JSON。每轮只变更一行，CPUFriend 与其数据提供者视为一个功能单元。出现回滚条件即中止，由机主选回上一已验组合，复测相同负载。脚本只读，无自动回滚或电源操作。

## 实机证据与读法

在仓库根先执行 `./hacktion counters`，再按实际启动阶段选择一条命令。

```sh
python3 -B -Werror native-platform/acceptance/verify_tier2_live.py
python3 -B -Werror native-platform/acceptance/verify_tier2_live.py --stage 2b
python3 -B -Werror native-platform/acceptance/verify_tier2_live.py --stage 2c
```

2A 将三项放在 observations，ok 表示对应退场判据，未满足不影响原 17 项。2B、2C 将其纳入 checks，共 20 项。probe_errors 记录读取错误，缺证不能签收。当前 2A 反测 2B 失败两项（向量、TPDX），2C 再失败调度项。旧驱动命中仍优先返回 LEGACY_BOOT_DETECTED。

- 2026-12-28 本机 26.7.3，board-id 为 Mac-E1008331FDC96864。复用 IOService 的唯一 X86PlatformPlugin，等价读取 `ioreg -r -c X86PlatformPlugin -lw0` 中的 IOPlatformPowerProfile.FrequencyVectors。系统对照位于 `/System/Library/Extensions/IOPlatformPluginFamily.kext/Contents/PlugIns/X86PlatformPlugin.kext/Contents/Resources/Mac-E1008331FDC96864.plist`。每段 7668 字节，以下是 SHA-256 前 12 位，JSON 保留完整摘要、顺序及重复段。

| 来源 | 0 | 1 | 2 |
|---|---|---|---|
| 系统 | 1f784b05acb5 | 1f784b05acb5 | 72ad5e099658 |
| 运行中及 cf-frequency-data | fa7de9362fb2 | fa7de9362fb2 | 4caffad86d92 |

CPUFriend 已加载且注入数据吻合，故判 patched_by_cpufriend。仅非原版且来源不符记 nonstock_unknown，缺数据记 unavailable。native_apple_stock 只说明向量符合原版。还须 CPUFriend 与提供者均未出现在 kmutil 且无 cf-frequency-data 才认定运行时退场。无代码的提供者可能不列入 kmutil，本次即未列出，不能据此推断 EFI 开关。

- kern.sched=dualq，hw.nperflevels=2，level0 物理/逻辑 4/8，level1 为 8/8，machdep.xcpm.mode=1，平台 CPUID 4P+8E/16。CPUFriend、IntelHybridCores、CpuTscSync、NVMeFix、S0ixStandby 均在。native_dualq_candidate=false。该字段即使为真也仅说明枚举、频率向量和目标插件退出条件满足，未证明 QoS 放置、LP-E 去向或无其他干预。
- IOService 实见 I2C0@15 → FLMHLpss → FLMHTouchpad → IOHIDInterface → AppleMultitouchTrackpadHIDEventDriver → AppleMultitouchDevice，IOACPIPlane 的 GPI0 为 INTC1083。TPDX 仍在，TPL1 未见。BatteryDeciKelvin 一次采样 3070。LID 的 acpi-wake-gpe 与 acpi-wake-s0-gpe 均为 110，PWRB 的 acpi-wake-type 为 1。AppleClamshellState 和 AppleClamshellCausesSleep 均为 false，仅验证布尔属性存在。EC、USBX 可见，睡眠/唤醒供电声明均为 5100，端口限流均为 2100。
- IORegistry 只能证明效果，无法唯一识别 AML 文件或 PRW0 来源。DEEPIDLE 方法不可由本快照确认。当前 sleep_dis=1、wake_count=0，睡醒试验尚未进行。无真实睡眠条件时暂停相关轮次，不改策略，不把息屏计作入睡。

## 退场矩阵

一分钟从进入桌面或触发对应动作开始。无法启动、卡死、panic、原 17 项回归、输入丢失或设备超时均立即回滚。缺测先暂停。下表是建议判据，非已通过的实机结果。

| 顺序及风险 | 单次撤项 | 消费者及观测 | 一分钟内中止或回滚条件 |
|---|---|---|---|
| 2B-1 低 | CPUFriend.kext + CPUFriendDataProvider.kext | 提供者供给 cf-frequency-data，CPUFriend 影响 X86PlatformPlugin，XCPM 消费频率向量。保留 PLUG-ALT，查 HWPVerified、ObservedEPP、交互延迟 | 2A 失败、向量非 stock、注入残留或 XCPM 失挂。此步仍有 TPDX，查看 observations，不要求完整 2B |
| 2B-2 低 | SSDT-TPDX | 旧 GXTP7863/PNP0C50 资源节点。新驱动从 PCI 和 GPI0 获取资源。滑动、点击、双指滚动，查 streaming、RESET、input_frames_sent 增量 | TPDX 仍见、2B 未全过、移动无帧、decode/input 失败或 timeout_releases 增加 |
| 2C 中高 | IntelHybridCores.kext | 调度与拓扑干预。保持 CpuTscSync、NVMeFix、S0ixStandby 不变，对比下节 | 2C 未全过、性能级塌缩、可见核心变化、前台卡顿或音频迟到 |
| 2D-1 中 | SSDT-FTSC-OFF | Darwin 清 TPLT，影响 TPL1/FTSC1000 枚举。旧 VoodooI2C 已退，查看新绑定和总线错误 | 新争用、触控板中断异常、启动或关机挂起。单纯重现 TPL1 先记录 |
| 2D-2 中高 | NVMeFix.kext | NVMe 控制器省电与 IONVMeFamily 存储路径。比较相同文件读取、空闲功耗和恢复 | 盘消失、I/O 超时、控制器重置、唤醒卡住 |
| 2D-3 高 | CpuTscSync.kext | 跨核计时、音频与唤醒后的单调时钟。比较跨核时间序列和 CoreAudio overload | 时间倒退、漂移突变、爆音或新 overload |
| 2D-4 高 | S0ixStandby.kext | 保持所有唤醒表，单测系统入睡、实际驻留、开盖与电源键恢复 | 无入睡记录、立即误醒、开盖黑屏或输入不恢复 |
| 2D-5 高 | SSDT-DEEPIDLE | _SB.LPS0 与 _GPE.LXEN 为实验待机声明，实际调用者未确认。先验证 2D-4 | 入睡或恢复回归、唤醒风暴 |
| 2D-6 高 | SSDT-LIDWAKE | HWEC.LID._PRW，保留现有 PRW0 对照。查 LID GPE、合盖事件和开盖 | 盖状态不切换、不开机唤醒或反复唤醒 |
| 2D-7 高 | SSDT-LID-PRW0 | AppleACPIPlatform 的 LID S0 唤醒包候选，GPE 0x6E。上一步失败先恢复原组合再独立比较 | 开盖漏醒、误醒、内屏或键盘不恢复 |
| 2D-8 高 | SSDT-PWRB-PRW0 | PWRB 的 PRW0，单测实体电源键及唤醒原因。wake-type=1 不能证明包已消费 | 短按无响应、重复唤醒或事件丢失 |
| 2D-9 暂留 | SSDT-BTMP | BAT0.CBIS/CBSS 由 FLMHPlatformNative 的 Acpi.hpp 直接消费。先有等效温度来源 | 温度消失、越出 2331–3731、failure 位 32。即使 2A 容忍缺温度也回滚 |
| 2D-10 暂留 | SSDT-EC-USBX | EC 占位与 USBX 供电属性，核对 XHC、USB 设备、睡醒重枚举及供电 | EC 或供电属性丢失、设备掉线、充电或恢复异常 |

2D 每步对照上一轮 JSON，只放行本轮计划改变的属性。2B/2C 固定保留项会刻意报错，不可直接拿它们签收 2D。待机耗电、热稳定、时钟漂移与反复睡醒需另做长测，一分钟只筛查明显故障。

### 继续保留

| 表 | 保护对象及异常判据 |
|---|---|
| DSDT-FLMH-SCOPE / APIC-FLMH-BSP0 | 固件命名空间、BSP/APIC 枚举。设备路径或 16 线程变化立即停止 |
| SSDT-PLUG-ALT / SSDT-RTCAWAC | CP00 的 plugin-type 与 XCPM、RTC/AWAC 选择。插件缺失、时间异常即停止 |
| SSDT-BAT0 / SSDT-PS2VIS | 电池、AC、盖状态及 PS2K/PNP0303。电量、供电通知或键盘异常即停止 |
| SSDT-PNLF | 按实验要求保留已有面板背光配置。当前未见同名源码或 PNLF 节点，不能断言加载。检查 AppleBacklightDisplay、亮度和唤醒 |

仓内 [四表清单](../acpi/verify_minimal_set.py) 仍为 BAT0、EC-USBX、PS2VIS、TPDX。这里按实机实验重新分类，未改总装器。不要用旧四表清单证明 2B 已退场。源码依据见 [ACPI 目录](../../matebook14-native/board/flmh-2024/acpi/)、[触控板](../../native-input/kext/FLMHTouchpad.cpp)、[平台 ACPI](../flmh-trim/Acpi.hpp) 和 [调度审计](../sched/dualq_audit.md)。

## 2C 对照方法

同机同供电、相近温度、相同前后台负载，分别保存 2B 与 2C 冷启、热稳、睡醒数据。每组至少五轮，记录中位数和范围。用 [response.c](../acceptance/response.c) 对比 interactive/background 的唤醒超时 p50、p95 和每秒往返次数。同步用可用的系统调度轨迹按线程 QoS、运行 CPU 和已验证的核心映射统计 P/E 驻留、就绪至上核延迟。插件退出后其计数器可能消失，缺轨迹记未测。固定同一计算任务分别用 1 和 16 个工作线程，比较用时和吞吐。若前台尾延迟、后台进展或单核/多核结果持续劣于基线波动范围，恢复 2B 交叉验证。禁止用单次跑分判定接管。

## 键盘背光

[服务](../flmh-trim/FLMHPlatformNative.cpp) 的 setProperties 先查管理员权限，只接收唯一的 KeyboardBacklightLevel 数字键，范围 0–2。运行、唤醒、空闲及传感器有效才允许操作。无 sudo 的普通进程可读，不能承诺任意用户可写。保留权限边界，无新增 KPI、UserClient 或直接 EC 写入口。

[Board.hpp](../flmh-trim/Board.hpp) 用 WMAA 6 读取 0/50/100，映射到 0/1/2。变更时用 7 写 0/2/4 后再查，同档不写。睡前只缓存最后确认值，唤醒按需恢复一次。未知值不重放。模拟覆盖三档、睡眠拒写、错回读、失败不重试与恢复。实机只读得到 acpi_kbd_bl_ok=1、level=0、BacklightRestoreFailed=false。

后续由机主用可用的实体按键逐档确认灯光，并在驱动完成采样后执行下列检查。回读是已发布快照，手动变化未刷新时不能判定硬件档位。对每档记录睡前 wake_count，真实睡醒后在同一启动内检查计数递增和档位一致。例如睡前为 0、目标档位为 2 时使用末行。过期快照、恢复失败或实际灯光不符均暂停验收。

```sh
python3 -B -Werror native-platform/acceptance/verify_tier2_live.py --expect-backlight 0
python3 -B -Werror native-platform/acceptance/verify_tier2_live.py --expect-backlight 1
python3 -B -Werror native-platform/acceptance/verify_tier2_live.py --expect-backlight 2
python3 -B -Werror native-platform/acceptance/verify_tier2_live.py --expect-backlight 2 --wake-after 0
```
