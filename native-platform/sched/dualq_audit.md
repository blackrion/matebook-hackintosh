<!-- SPDX-License-Identifier: MIT -->
# Stage 6a · FLMH 调度与电源退场判据

**先分离调度、频率和板级服务。** 在本次 25G342 快照上，优先退场候选是未启用的 merge 分支和对全开空闲表的写入逻辑。没有证据可直接撤销 P 核 HWP 单位换算，也没有证据证明它永久必要。保留 EC、风扇、温度、键盘及供电通知消费者。没有执行任何策略切换、重启或睡醒。

## 证据边界

2026-12-27，本机 KDK 26.7.3 内核符号表有 `_sched_dualq_dispatch`。运行时 `kern.sched=dualq`、`hw.nperflevels=2`，Performance 为 4C/8T，Efficiency 为 8C/8T。这里的 4P+8E 仅指可见拓扑。已加载 IntelHybridCores、CPUFriend、CpuTscSync，不能把当前拓扑或分布归功于裸 XNU。双队列名和 perflevel 标签均不足以证明按 QoS 选核。未核验 LP-E 去向、固件 _CPC、CPPC 消费路径或正在运行的代码与源码逐字相同。

以下位置相对 `matebook14-native/drivers/FLMHPlatform/`，基线 60f6485。FLMHPlatform.cpp 未见选核、亲和性或运行队列替换。SSDT-PLUG-ALT 只提供 CP00..CP15 及 CP00 的 plugin-type 等声明，不能替代 APIC/CPPC 证据。

| 观察点 | 行为与判据 |
|---|---|
| pluginStart、onPatcherLoad，约 975–1100 | 启用后按型号和 XCPM 布局定位请求函数。route=1 表示外层接管成功。失败会在分配功耗锁、建立观测和注册 sysctl 前返回。直接去掉 route 会同时失去多项观测，实验须先分离这些依赖。 |
| flmhHwpLocalBridge、hwp_local.h | merge=0 表示只走外层后处理。可选合并路径在本地写前换算，需匹配特定布局。此机没有该路径的收益证据，可先从候选构建剔除。 |
| flmhSetReq 187–235、hwp_math.h | 原函数先执行。逐 CPU 检查 PM_ENABLE、缓存 HWP 能力、解析本地及 package 有效位，用 shadow 区分上次覆盖。on=1、turbo_max=45，rescaled_xcpm 与 rescaled_pkg 快照为 26532892、9271055，后者按 shadow 命中计数。两者仅证明发生改写。highest 大于 turbo 且小于 255 是代码启发式。只在确认请求单位失配并有稳定收益时保留 max/desired 比例换算、上限保护、包请求解析和唤醒失效处理。 |
| flmh_hwp_effective_epp、watchPowerSource | AC/电池为 48/128。更激进的 EPP 受核类型、满载请求和限频条件限制。节能方向仍可覆盖。on=0 仅令换算的 highest 为零，仍可改 EPP。将两端 EPP 都交还 XCPM 后才能隔离换算。 |
| cstSet 260、cpu_guard.h 19–36 | cst=1，实测 hint 60、40、10 均为 1，命中 ALL_ENABLED，开启请求直接成功，不写表。仅互斥布局会切换 0/2/6 项。此构建可优先移除写表逻辑。PC3–10 快照均为零，不能从 hint 推导实际驻留。 |
| updatePl1 313、applyPackageProfile 496、flmhPlatformPowerState 358 | 约 20 秒应用可选配置，唤醒时刷新供电、失效缓存并按条件重放 PL1。45 W 为读数，须和 BIOS、目标、锁位核对。默认零目标不重放，显式零恢复 BIOS 字段。独立验证撤掉覆盖，保留固件热保护。 |
| idleCheckpointLocked 447、FLMHSmcSensors.cpp | 启动和睡醒窗口采样属于诊断，可限于验证期。EC/SMC 与键盘 HID 有独立消费者，整包停用不能隔离 CPU 影响。 |

## 后续独立 USB 实验设计（需另行授权）

1. 逐逻辑 CPU 对齐 MADT/APIC、CPUID 核类型、SMT 同胞、簇、perflevel、HWP highest/guaranteed 与固件 _CPC 能力排序。确认 XCPM 接管、运行时实际请求和 LP-E 枚举。缺任何映射就暂停选核归因。先建立独立于 FLMH hook 的轨迹与功耗观测。
2. A 为原组合。每个 B 只改变一个变量，按 A/B/B/A 至少三组，逐项通过才将 B 升为下一轮 A。顺序为去 merge 分支、跳过写表、取消 PL1 覆盖、交还 EPP、停比例换算、撤外层 route。最后分别隔离 IntelHybridCores、CPUFriend、PLUG-ALT。CpuTscSync 另做跨核时钟与唤醒单调性验证。拓扑或 XCPM 挂载变化时单列实验，不能与调度结果混算。
3. AC、电池分组，固定亮度、120 Hz、温度起点、电量区间、素材和后台压力。每轮冷启稳定 5 分钟，分段采 5 分钟静置、单线程突发、前台滚动叠加后台并行负载、已有 HAL 流和授权睡醒恢复。每段同启动取起止值，保留提交、差异、产物哈希、加载 UUID、映射与无效窗口。跨启动只比各自有效窗口。
4. 按线程 QoS 和 WindowServer、音频实时线程统计 P/E 运行时间占比、迁移率及 runnable 到运行的 p95/p99。同步看 HWP 原始/有效请求、实际频率、任务耗时、可见帧 p99、漏帧分母、HAL overload、温度、能耗和包驻留增量。不能用回调次数代替选核，用峰值频率代替吞吐，或用 PC 原始值代替驻留率。
5. 先用重复 A 固定各指标波动区间与允许差值，配对报告中位数及最差轮。启动/枚举失败、时钟倒退、新增超载、失去限频或睡醒异常立即停止并恢复上一已验证组合。尾延迟、能耗或放置持续超限则复测 A，保留可复现且必要的最小适配。缺指标或基线不稳时不签收。同版本实体 Mac 只对照外部行为，异构机器不直接比较原始 MSR。
