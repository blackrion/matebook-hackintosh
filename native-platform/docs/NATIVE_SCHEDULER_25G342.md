<!-- SPDX-License-Identifier: MIT -->
# 25G342 混合核调度退场实验

2026-12-28 本机 125H，kmutil 显示 IntelHybridCores 0.5.1 已加载，kern.bootargs 含 hcpower=2,2。
旧电源记录中的 4,4 属于另一窗口。sysctl 显示 dualq、两个 perflevel（4C/8T、8C/8T）。
匹配 KDK 的 kernel 经 nm 确认 _sched_dualq_dispatch 位于 0xffffff8000eeb910。
符号和拓扑均不足以证明 XNU 单独提供异构放置。

从仓库根运行 `native-platform/scheduler/qos_placement_bench.py`。两个线程分别设置并回读 QoS，
每次等待 1 ms，测 mach_wait_until 返回相对目标的迟到，含定时器合并和调度开销。
测量后用 CPUID.1 的初始 APIC ID 夹读 CPUID.1A，0x40 计 P，0x20 计 E，迁移或未知计 unknown。
无法分辨 LP-E、采样前迁移或往返迁移。计数代表唤醒后采样点，无法推算驻留时间。
编译和执行共用 1.85 s 超时预算，超时整轮作废。本次含编译 0.800 s，单位 µs。

|QoS|P/E/未知|p50|p95|p99|抖动 p99−p50|
|---|---|---:|---:|---:|---:|
|USER_INTERACTIVE|78/50/0|507.396|525.746|564.254|56.858|
|BACKGROUND|119/9/0|506.548|524.212|63226.292|62719.744|

本轮后台 P 采样更多且出现长尾。128 点的 p99 仅为第二大值，不能据此评估插件收益或直接退场。

## 判据（B/C 未执行）

* A 保持 2,2。按[实验设计](../sched/dualq_audit.md)分 AC 和电池，在冷启动稳定后固定温度、负载和 120 Hz。重复 A 预登记 p99、抖动、前台 P 与后台 E 占比、任务耗时和能耗的波动范围。
* B 仅撤 IntelHybridCores，保持 HWP、CPUFriend、TSC 及 ACPI 不变。另行授权后在独立 USB 做至少三组 A/B/B/A。逐核核对 APIC、SMT、CPPC、XCPM。拓扑变化则分开建基线。只有各组中位数和最差轮均未超出 A 的不利波动范围，且真实线程轨迹、帧延迟、音频 overload、睡醒及热保护均通过，才可退场。缺轨迹、时钟异常或新增故障均不签收。
* C 仅在 B 可复现退化时试验 MIT 用户态提示。对自有交互任务和维护队列分别声明系统 QoS，沿用 B/C/C/B 同判据。禁止改系统线程、绑定 APIC 或替换内核调度器。提示无法覆盖 WindowServer 等第三方线程。B 已通过则无需引入 C。
