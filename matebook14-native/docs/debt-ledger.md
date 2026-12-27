# 资产与退出条件

2026-12-27 工作树清单。仓内路径统一写相对链接。[资产测试](../tests/test_asset_hygiene.py) 在大仓根目录按工作树字节核对补丁、目录计数、13 对 IR 和链接，包含未忽略的新补丁，排除待提交的删除。

## Patch Queue

跟踪基线 111 份（已删除被 `-all` 取代的重复 FFmpeg B 帧补丁；Wave 2 裁剪上游非主线外围资产时移除了 `compute/*` 35 份与 `zink-gl/src` 1 份补丁）。按目录直接计数，库存不等于默认应用数。FFmpeg 的 AV1 CDEF 补丁与旧 OPTIONAL 副本 SHA-256 均为 `bb9b3e1b7367b4e3c0518bc657f4c07e0f85e61ea94c989cecec9baab0509994`。[应用脚本](../../intelxe-mtl/videotoolbox/ffmpeg/apply-patches.sh)选用[正式文件](../../intelxe-mtl/videotoolbox/ffmpeg/ffmpeg-vulkan-encode-av1-enable-cdef-under-rc.patch)，旧副本仅见于排除注释。保留一个权威文件，跨队列复用由消费端指向同一份。无重复豁免。

| 目录 | 数量 | 消费入口或用途 |
| --- | ---: | --- |
| [Mesa 主队列](../../intelxe-mtl/mesa/patches) | 74 | [按基线选取并区分普通 diff 与邮件补丁](../../intelxe-mtl/mesa/README.md) |
| [Xe2 编码](../../intelxe-mtl/mesa/xe2-venc) | 18 | 同上，按指定顺序 git am |
| [FFmpeg](../../intelxe-mtl/videotoolbox/ffmpeg) | 11 | [显式应用 11 份](../../intelxe-mtl/videotoolbox/ffmpeg/apply-patches.sh) |
| [CTS](../../intelxe-mtl/tools/cts) | 1 | [重建 deqp-vk](../../intelxe-mtl/tools/cts/README.md) |
| [电池](../drivers/integrations/battery) | 1 | [电池构建](../drivers/integrations/battery/build_battery.py) |
| [睡眠实验](../drivers/integrations/sleep-lab) | 1 | [S0ix 构建](../drivers/integrations/sleep-lab/build_s0ix.py) |
| [输入](../drivers/integrations/input) | 3 | GPIO、I2C、HID，未发现按文件名调用的仓内脚本 |
| [无线](../drivers/integrations/wireless) | 2 | [无线说明](../drivers/integrations/wireless/README.md)，含 `laobamac-upstream.patch` 与 `api83.patch`（均有 `Upstream-Status:`） |

除上述无线双补丁、[按需初始化媒体队列补丁](../../intelxe-mtl/mesa/patches/0112-anv-mtl-defer-media-companions.patch)与 [MTL 码控实验补丁](../../intelxe-mtl/mesa/patches/0111-anv-mtl-huc-brc.patch) 外，其余历史补丁尚未检出行首 `Upstream-Status:`，统一记 Unknown。新增或复核时记 Pending（待送审）、Submitted（附链接）、Backport（附上游提交）、Inappropriate（注明本地约束）或 Superseded（注明替代项）。升级基线后验证消费者、应用顺序及回归结果再删除，保留上游原文和归属。

## LLVM IR 双份边界

- [tile_lower](../../intelxe-mtl/nullmoth/translator/translator/src/tile_lower.rs) 用 include_str! 读取[本地样本](../../intelxe-mtl/nullmoth/translator/translator/src/testdata)。[插件 tile](../../intelxe-mtl/user/tests/plugin/tile) 为[宿主测试](../../intelxe-mtl/user/tests/plugin/tile_host.m)保留独立输入。六组为 explicit、f32、light、misc、ms、tg，misc 的插件文件名为 t_misc.ll。
- [runtime_table_ids](../../intelxe-mtl/nullmoth/translator/translator/tests/runtime_table_ids.rs) 内嵌[七份 fixture](../../intelxe-mtl/nullmoth/translator/translator/tests/fixtures/runtime_table)。[插件链接样本](../../intelxe-mtl/user/tests/plugin/link) 随 [Metal 源](../../intelxe-mtl/user/tests/plugin/link/link.metal) 保留 apply、col_green、col_red、fs_tab、op_add、op_mul、op_neg。两个套件可分开取用。按固定配对比较原始字节，单边修改或缺失即失败。

## Parallel Change

| 双轨 | 消费者 | 收缩条件 |
| --- | --- | --- |
| 外部 mtl-cpu 与 [cpu_status](../tools/cpu_status.py) | [迁移记录](wave3-audit.md)中默认和 status 读五项 sysctl 与当前 APIC。旧 full、one-ui 仍有独立 CSV 语义 | 外部入口迁完，旧负载与 CSV 可复现或机主确认封存后退出旧链。禁止把 QoS 快测拼入旧序列 |
| [hacktion](../../hacktion) 的 _git_summary | status 经 collect_status 对有 .git 的模块独立查询，否则在根仓按模块路径查询 | 独立检出用户全部迁完，分支、脏文件和未跟踪文件归属测试通过后收缩 |

## Legacy 与诊断

按直接静态调用点计数，不含定义，不代表运行频次。

| 入口 | 用途与退役条件 |
| --- | --- |
| [nvmtl_db_legacy](../../intelxe-mtl/nullmoth/plugin/nvmtl_dbuf.c) | 3 处，绑定、更新、分配描述符集的计数与限频日志。属于诊断。缓冲模型各负载不再进入旧路径且无统计读者后随包装层退出 |
| [nvmtl_use_heap_legacy](../../intelxe-mtl/nullmoth/plugin/NVMTLObjects.m) | 1 处。NVMTL_HEAP_PIN_LEGACY=1 恢复逐成员驻留引用，判定函数另有共 3 个调用点。跨 MTL/BMG 的驻留、移动等待、销毁与性能对照通过且无人依赖 A/B 后一起退出 |

## 永久保护的硬件差异

| 资产 | 不得因相似或低频而合并的边界 |
| --- | --- |
| [Display 14](../../intelxe-mtl/kernel/IntelXeFB/IntelXeDisplayPlan.h) | 共享寄存器布局仍须分版本。14.00 的 MTL 带宽 credit 不套用到 14.01。MTL 内屏 eDP 与 BMG 的 A、TC1–4 分开处理，BMG 五口均为 C20，TC 编号不代表 Type-C 模式 |
| [FTSC1000](../board/flmh-2024/acpi/compat/SSDT-FTSC-OFF.dsl) | VoodooI2C 探测可能挂起，隔离表仅留兼容区，不自动加入日用模板 |
| [APIC/MADT](../board/flmh-2024/acpi/build_acpi.py) | [板级约束](architecture.md)要求 856 字节原表、MTL 后补五零、IDS 加 64 和 66、单 x2APIC NMI。输出 48 个 LAPIC 槽仅启用前 16 个，换 BIOS 重新核验 |
| [S0ix](../drivers/integrations/sleep-lab/README.md) | lab-s0ix 的四表、驱动及参数只供独立 USB 实验，禁止并入日用基线 |

## inv 历史审计

`intelxe-mtl/user/tests/inv/` 原含 70 个一次性 B580 历史排查脚本（根仓路径历史仅见 2e57ee6 合入 subtree，split bc5d377 侧见 3001ccd 初始导入和 cd0ff72 更新视频测试）。经机主确认转自主演进（1A）后，已在 Wave 2 随上游非主线外围资产整体移除，历史文件仍保留在 Git 提交记录中；[用户说明](../../intelxe-mtl/user/README.md) 已同步移除对应条目。

## 核心遗留文件拆分记录（已冻结，仅作旧栈退场前参考）

> 2026-12-27 定调转向纯原生 Apple 架构重构后，以下遗留旧栈文件（`xe_core.cpp`、`nvmtl_vk.c`、`NVMTLObjects.m`、`IntelXeFB.cpp` 中的 BMG/Vulkan/NVRM 兼容路径）不再新增特性，也不再承担 BMG 独显兼容义务；重构直接按[整机 macOS 原生化路线图](../../docs/native-macos-roadmap.md)推进。以下保留已完成的表征记录。

首批拆分沿用原 kext 编译单元。以下两组宿主测试先对原实现运行，提取后由 `./hacktion check --scope xe` 编译并运行同一组向量。

- IntelXeFB.cpp 从 7,158 行减至 7,116 行（减少 42 行）。[详细时序校验](../../intelxe-mtl/kernel/IntelXeFB/IntelXeTimingCheck.h) 保留 MTL 固定 eDP 和独显可变时序的判定顺序。[时序表征测试](../../intelxe-mtl/kernel/IntelXeFB/tests/timing_check_test.cpp) 核对拒绝字符串、缩放、像素时钟与 VRR 边界。端口训练和寄存器写入仍在原路径。
- xe_core.cpp 从 14,090 行减至 14,057 行（减少 33 行）。[内存区域查询及应答](../../intelxe-mtl/kernel/IntelXe/xe_mem_query.h) 保留原快照加锁范围。[查询表征测试](../../intelxe-mtl/kernel/IntelXe/tests/mem_query_test.cpp) 比对 MTL 系统内存 96 字节与 BMG 双区域 184 字节应答，覆盖预留量、长度探测、EINVAL 和模拟复制失败 EFAULT。宿主锁替身只核对调用顺序与次数，不验证真实并发。

| 文件 | 独立变化轴 | 提取前门禁 |
| --- | --- | --- |
| [xe_core.cpp](../../intelxe-mtl/kernel/IntelXe/xe_core.cpp) | BO 与 VM 生命周期、队列与 fence、UMA 共享、平台内存区域 | 回放分配失败及逆序释放、等待期间销毁与槽位复用、超时后 fence 错误传播。逐位比对 MTL 系统内存与 BMG 显存的映射和 ioctl 返回 |
| [nvmtl_vk.c](../../intelxe-mtl/nullmoth/plugin/nvmtl_vk.c) | Vulkan 资源回收、提交与同步、稀疏绑定、诊断计数 | 模拟提交失败、跨队列完成乱序和延迟销毁，核对序号、水位、引用计数和错误码。对照 CTS 与像素结果 |
| [NVMTLObjects.m](../../intelxe-mtl/nullmoth/plugin/NVMTLObjects.m) | Metal 对象与 heap 驻留、IOSurface 导入、读回同步、扫描输出绑定 | 表征重复导入、最后引用释放、GPU 写后 CPU 读、解绑忙与重试。分别验证 UMA 零拷贝及独显像素、释放次数 |
| [IntelXeFB.cpp](../../intelxe-mtl/kernel/IntelXeFB/IntelXeFB.cpp) | 显示代际与端口、GGTT/DPT 生命周期、VBlank 与翻页、只读 sysctl | 对照 MTL eDP 与 BMG 五口寄存器向量，注入映射失败，回放迟到、重复中断及睡醒序列，核对退休顺序、计数与字段单位。实机复核 120 Hz 无轮询 |

### Wave 4 并发调度归因边界

本机只读快照中，`kern.sched=dualq`，P/E 各 8 个逻辑 CPU。`kern.bootargs` 含 `-flmhpm hcpower=4,4 hcboost=8`（分散出现），无 `-hctput`。IntelHybridCores 0.5.1 的 `debug.hc_tput=0`、`hc_mode=4`、`hc_smt=1`，`debug.hc_stat` 报告 P 0xfe01、E 0x1fe、累计 bg E/P 1769510/546799。FLMHPlatform 1.0.0 的 `debug.flmhpm.on=1`、`route=1`、`ac=1`、`epp=48`、`epp_bat=128`。吞吐开关已关闭，系统累计后台计数也有大量 E 核记录，无法从中还原单次采样窗口。

Wave 4 原始快测的基线 BG P 核命中率为 99.4%，负载 UI 为 73.7%，得分 0.5627。本机 Darwin 25.6.0 再测原版（立即 join、nice）得 0.677550，基线 UI/BG 为 94.7750%/99.6000%，负载 80.3833%/63.1417%，音频 jitter P99 为 94.433→98.079 µs，IPC P99 为 13.138→19.225 µs，late 和 overloads 均为 0。

#### A · 等待者提权（本机）

同一临时探针仅切换等待方式，每类 12000 个 CPUID 点，每 8 点休眠 100 µs。采样中点 UI/BG/UTILITY 的请求与 pthread_get_qos_class_np 回读始终为 33/9/17。立即 join 时三者的 Mach pth_priority 和 pth_curpri 都为 31，改用原子标志和 1 ms 休眠、采完再 join 后，两项均依次为 31/4/20。由此确认等待者提权污染了测量，符合 Darwin 优先级继承行为，未直接跟踪内核 turnstile。延后后 BG 仍有 42.0000%–48.8917% 命中 P 核。

下表均按时间排序。温度为前后有效 SMC pkg_temp 快照，单位 °C。后三列为每个采样窗口的全系统 debug.hc_stat 增量，含其他任务，FG 不等同于 UI。百分比表示采样点占比，不能换算为驻留时长。

| join | UI / BG / UTILITY P (%) | °C | ΔBG E/P | ΔFG P/E | ΔUTILITY E/P |
|---|---|---|---|---|---|
| 立即 | 99.1333 / 99.3333 / 98.3333 | 94→101 | 11/0 | 45597/1011 | 35/0 |
| 延后 | 99.3333 / 48.8917 / 26.4000 | 101→100 | 1630/16 | 95374/4483 | 1645/5 |
| 延后 | 99.2000 / 45.7917 / 28.4000 | 100→94 | 1632/19 | 96946/1933 | 1636/4 |
| 立即 | 98.9333 / 99.4667 / 99.8000 | 94→94 | 55/13 | 45830/619 | 64/5 |
| 立即 | 99.5333 / 99.5333 / 99.2000 | 94→91 | 29/0 | 45265/653 | 33/2 |
| 延后 | 95.4417 / 42.0000 / 25.0667 | 91→100 | 1668/24 | 100390/2115 | 1668/8 |

#### B · 干扰进程策略（本机）

固定延后 join，每组先空载再加 8 路 CPU 和 1 路 4 KiB 随机读。首轮探索因切换脚本版本中断，以下为固定版本完整重跑。nice(+10) 的 27 个进程回读 nice=10、Darwin 后台标志=0，PRIO_DARWIN_BG 的 27 个进程为 0、1。两组 qos_class_self 均为 33。两种进程策略应分别建模，默认显式后台，保留 nice 对照。每行音频 172 周期，late 和 overloads 全为 0，两项 P99 单位 µs。

| 策略 | UI / BG / UTILITY P (%) | jitter / IPC P99 | 负载得分 | °C | ΔBG E/P | ΔFG P/E | ΔUTILITY E/P |
|---|---|---|---|---|---|---|---|
| base | 95.3750 / 45.5333 / 30.0000 | 82.274 / 13.187 | — | 99→96 | 2215/223 | 104690/5431 | 1828/50 |
| nice | 56.9917 / 24.7333 / 13.0667 | 55.063 / 19.584 | 0.520450 | 96→100 | 2158/372 | 51947/47972 | 1820/224 |
| base | 98.6000 / 52.9333 / 16.2667 | 63.766 / 9.521 | — | 100→92 | 1929/123 | 111426/4139 | 1822/48 |
| darwin-bg | 86.3167 / 53.7417 / 29.7250 | 77.045 / 15.904 | 0.755683 | 92→99 | 3417/2319 | 71923/27377 | 1508/396 |
| base | 96.3750 / 42.6750 / 29.0500 | 93.273 / 12.332 | — | 99→95 | 1874/142 | 109810/4095 | 1797/47 |
| darwin-bg | 88.5333 / 63.2750 / 43.2750 | 85.613 / 21.293 | 0.758783 | 95→99 | 3157/2167 | 77038/17594 | 1222/559 |
| base | 96.8917 / 46.7333 / 24.3333 | 89.892 / 12.202 | — | 99→94 | 1858/147 | 109812/4002 | 1854/58 |
| nice | 37.5250 / 13.3417 / 10.3500 | 88.376 / 17.579 | 0.348567 | 94→101 | 2016/336 | 54213/42877 | 1809/184 |
| base | 95.7417 / 54.0000 / 27.0667 | 75.816 / 12.850 | — | 101→100 | 1830/102 | 106639/5027 | 1776/24 |
| nice | 69.7000 / 34.0500 / 11.3417 | 79.281 / 53.410 | 0.628900 | 100→101 | 1994/528 | 61453/29761 | 1823/206 |
| base | 96.3167 / 46.3833 / 26.5333 | 68.699 / 12.486 | — | 101→96 | 1901/120 | 105520/4541 | 1796/25 |
| darwin-bg | 80.1917 / 65.0917 / 41.2667 | 76.748 / 20.555 | 0.671733 | 96→100 | 3603/1988 | 76430/18167 | 1229/561 |

修复后独立运行 `./hacktion coexist --quick` 返回 1。UI/BG/UTILITY 基线为 95.9250%/46.5750%/29.8000%，负载为 83.4667%/64.8000%/34.7333%。jitter P99 为 64.392→77.073 µs，IPC P99 为 15.696→21.543 µs，late 和 overloads 均为 0。仅 placement 未通过，0.834667 − 0.2 × 0.648 = 0.705067 < 0.95，IPC 上限仍为 1000 µs。显式后台组 UI 命中率较高，BG 命中率也较高。高温短窗、其他系统活动与顺序采样仍限制归因，未证明热节流或具体调度器缺陷，无原生 Mac 对照。

*(2026-12-25 后续实测：将 `hcboost=8` 收敛至 `hcboost=0` 后，同机 `./hacktion coexist --quick` 连续实测 `0.9725–0.9948 PASS`，`bg_p_ratio = 0.0%`，CoreAudio `p99 = 48.7–61.6 µs`，0 late / 0 overload。)*

## 2026-12-26 · Wave 1–3 复核

以下本机观测来自 FLMH 125H / 7D55 / 25G342。源码、离线验证和运行中的驱动分别记录。[状态与原生门禁](../tools/perf-suite/hardware_snapshot.py)共享只读解析，缺项保留未知。历史媒体基线和单次快照均不参与打分。

| 领域 | 已完成与证据 | 仍需实测 |
| --- | --- | --- |
| SMC | [六层门禁](../tools/perf-suite/ui_smoothness_6layer.py)已撤下驱动汇总年龄读者。回放字段由[七域快照](../tools/perf-suite/smc_snapshot.py)派生，电池独立，2000 ms 边界、缺失、失败与刷新均有测试 | [驱动](../drivers/FLMHPlatform/FLMHSmcSensors.cpp)仍输出旧字段供外部兼容，移除前核对仓外读者 |
| UMA 与色彩 | 本机 `uma_discrete=1`，描述符分配 28 次，连续池缓存、命中、未命中均为 0。10 bpc、DPT 开启，`color_unhandled=0`，无 underrun | 反复切模、关机、睡醒与 BMG 回归。仅凭池计数不能证明所有路径都无连续分配 |
| 翻页 | 本机一次 `armed=retired_live=400365`，`retired_late=0`，近期 2 个 SID | `depth=0`，另一次累计 `vbl_miss=316280/415993`。退休正常仍须独立验证真实桌面错帧 <1% 和双帧流水线 |
| 同步 | 7D55 的提交、绑定、IRQ 保护已入源码。`0104` 与新码控补丁叠加应用通过 | 本机三个开关均为 0，累计 fallback 135、missed IRQ 0。新内核与用户栅栏的联合负载仍待验证 |
| Metal | Wave 2 本机暂存驱动的 7 库冷索引中位数 4201→495 ms，索引未加载 LLVM，两轮像素各 21/21 | 首条管线仍可能加载 LLVM，须测日用进程冷首帧、预热覆盖和长期帧节奏 |
| 电源 | CC6/7、启动 PC2、RC6/MC6 和 forcewake 已可观测。DMC 2.23 已加载，PSR2 就绪 | 本机 PSR、FBC 关闭，`DC_STATE_EN=0`，PC3–PC10 计数均为 0。按 [USB 顺序](../drivers/integrations/sleep-lab/README.md)逐档验证驻留、VRR 互斥、HWP 与睡醒 |
| 媒体 | [媒体实测摘要](mtl-media-baseline.json)区分了 Metal 先启动和直接启动。[0112](../../intelxe-mtl/mesa/patches/0112-anv-mtl-defer-media-companions.patch) 只在 7D55 纯媒体设备真正需要附带渲染命令时提交其初始化。 | 继续验证普通客户端的首次硬编发现、AVFoundation 异步追加、长时关闭延迟及 BMG 回归。详见[整机审计](native-audit-20261227.md)。 |
| USB | [离线暂存工具](../tools/hacktion_lib/usb_train.py)已覆盖七档配置与回滚。实测 `run-51906082316` 32 项摘要匹配，`IntelXe.kext` 无签名，已阻断 | 需签名完整的产物、现场分区和原配置复核、启动 KC 核验及机主逐档手动启动。未写 EFI 或系统库 |
