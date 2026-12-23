# 资产与退出条件

2026-12-24 离线快照。仓内路径统一写相对链接。[资产测试](../tests/test_asset_hygiene.py) 在大仓根目录按工作树字节核对补丁、目录计数、13 对 IR 和链接，包含未忽略的新补丁，排除待提交的删除。

## Patch Queue

跟踪基线 145 份，去重后 144 份。按目录直接计数，库存不等于默认应用数。FFmpeg 的 AV1 CDEF 补丁与旧 OPTIONAL 副本 SHA-256 均为 `bb9b3e1b7367b4e3c0518bc657f4c07e0f85e61ea94c989cecec9baab0509994`。[路线图](../../intelxe-mtl/docs/ROADMAP.md) 和应用列表都选[正式文件](../../intelxe-mtl/videotoolbox/ffmpeg/ffmpeg-vulkan-encode-av1-enable-cdef-under-rc.patch)，旧副本仅见于排除注释。保留一个权威文件，跨队列复用由消费端指向同一份。无重复豁免。

| 目录 | 数量 | 消费入口或用途 |
| --- | ---: | --- |
| [Mesa 主队列](../../intelxe-mtl/mesa/patches) | 72 | [按基线选取并区分普通 diff 与邮件补丁](../../intelxe-mtl/mesa/README.md) |
| [Xe2 编码](../../intelxe-mtl/mesa/xe2-venc) | 18 | 同上，按指定顺序 git am |
| [compute-runtime](../../intelxe-mtl/compute/patches/compute-runtime) | 14 | [NEO](../../intelxe-mtl/compute/build-neo.sh) |
| [gmmlib](../../intelxe-mtl/compute/patches/gmmlib) | 1 | 同上 |
| [level-zero](../../intelxe-mtl/compute/patches/level-zero) | 1 | 同上 |
| [igc](../../intelxe-mtl/compute/patches/igc) | 5 | [IGC](../../intelxe-mtl/compute/build-igc.sh) |
| [opencl-clang](../../intelxe-mtl/compute/patches/opencl-clang) | 1 | 同上 |
| [intel-llvm](../../intelxe-mtl/compute/patches/intel-llvm) | 9 | [SYCL](../../intelxe-mtl/compute/build-sycl.sh) |
| [onednn](../../intelxe-mtl/compute/patches/onednn) | 2 | 同上 |
| [umf](../../intelxe-mtl/compute/patches/umf) | 2 | 同上 |
| [FFmpeg](../../intelxe-mtl/videotoolbox/ffmpeg) | 11 | [显式应用 10 份](../../intelxe-mtl/videotoolbox/ffmpeg/apply-patches.sh)，另存已被全量版本覆盖的 B 帧补丁 |
| [CTS](../../intelxe-mtl/tools/cts) | 1 | [重建 deqp-vk](../../intelxe-mtl/tools/cts/README.md) |
| [Zink](../../intelxe-mtl/zink-gl/src) | 1 | [GLFW 3.4](../../intelxe-mtl/zink-gl/README.md) |
| [电池](../drivers/integrations/battery) | 1 | [电池构建](../drivers/integrations/battery/build_battery.py) |
| [睡眠实验](../drivers/integrations/sleep-lab) | 1 | [S0ix 构建](../drivers/integrations/sleep-lab/build_s0ix.py) |
| [输入](../drivers/integrations/input) | 3 | GPIO、I2C、HID，未发现按文件名调用的仓内脚本 |
| [无线](../drivers/integrations/wireless) | 1 | API 83，未发现按文件名调用的仓内脚本 |

现存补丁均未检出行首 `Upstream-Status:`，统一记 Unknown。新增或复核时记 Pending（待送审）、Submitted（附链接）、Backport（附上游提交）、Inappropriate（注明本地约束）或 Superseded（注明替代项）。升级基线后验证消费者、应用顺序及回归结果再删除，保留上游原文和归属。

## LLVM IR 双份边界

- [tile_lower](../../intelxe-mtl/nullmoth/translator/translator/src/tile_lower.rs) 用 include_str! 读取[本地样本](../../intelxe-mtl/nullmoth/translator/translator/src/testdata)。[插件 tile](../../intelxe-mtl/user/tests/plugin/tile) 为[宿主测试](../../intelxe-mtl/user/tests/plugin/tile_host.m)保留独立输入。六组为 explicit、f32、light、misc、ms、tg，misc 的插件文件名为 t_misc.ll。
- [runtime_table_ids](../../intelxe-mtl/nullmoth/translator/translator/tests/runtime_table_ids.rs) 内嵌[七份 fixture](../../intelxe-mtl/nullmoth/translator/translator/tests/fixtures/runtime_table)。[插件链接样本](../../intelxe-mtl/user/tests/plugin/link) 随 [Metal 源](../../intelxe-mtl/user/tests/plugin/link/link.metal) 保留 apply、col_green、col_red、fs_tab、op_add、op_mul、op_neg。两个套件可分开取用。按固定配对比较原始字节，单边修改或缺失即失败。

## Parallel Change

| 双轨 | 消费者 | 收缩条件 |
| --- | --- | --- |
| 外部 mtl-cpu 与 [cpu_status](../tools/cpu_status.py) | [迁移记录](wave3-audit.md)中默认和 status 读五项 sysctl 与当前 APIC。旧 full、one-ui 仍有独立 CSV 语义 | 外部入口迁完，旧负载与 CSV 可复现或机主确认封存后退出旧链。禁止把 QoS 快测拼入旧序列 |
| [FLMHSmcSensors](../drivers/FLMHPlatform/FLMHSmcSensors.cpp) 汇总与逐域状态 | [六层门禁](../tools/perf-suite/ui_smoothness_6layer.py)仍读 age_ms，取包温、GT 温、包功耗、IA、GT 功耗和双风扇最老值，排除 BatteryTemp。[快照](../tools/perf-suite/smc_snapshot.py)供六层、[基线](../tools/perf-suite/baseline.py)和[原生门禁](../tools/perf-suite/native_mac_gate.py)读逐域状态 | 所有读者改用逐域值，缺失、过期、刷新和电池独立老化用例等价后方可撤汇总 |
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

[70 个文件](../../intelxe-mtl/user/tests/inv)全部保留。根仓路径历史仅见 2e57ee6 合入 subtree，split bc5d377 侧见 3001ccd 初始导入和 cd0ff72 更新视频测试。没有逐轮废弃记录。

本台账加入前，全仓非忽略文本按完整文件名排除自身后，仅路线图点名 [videotest](../../intelxe-mtl/user/tests/inv/videotest.sh)。其余 69 项不能据此推定不可达。[用户说明](../../intelxe-mtl/user/README.md)按程序名和通配符引用 present、采样、OpenCL、GL 及全部 19 个 final 脚本（无后缀、7–22、21b、23v）。后期脚本切换 Mesa、驱动与视频负载，不能证明新版覆盖旧版。

仅列供机主决定的归档候选，未发现仓内按脚本名调用。截屏实验 [exp](../../intelxe-mtl/user/tests/inv/exp.sh)、[exp2](../../intelxe-mtl/user/tests/inv/exp2.sh) 依赖旧机器路径。[lat](../../intelxe-mtl/user/tests/inv/lat.sh)、[lat9](../../intelxe-mtl/user/tests/inv/lat9.sh)、[lat10](../../intelxe-mtl/user/tests/inv/lat10.sh)、[lat11](../../intelxe-mtl/user/tests/inv/lat11.sh) 对照不同 fix 构建。外部调用、动态拼名与历史复现实验无法排除。未执行这些脚本。

## 核心生产文件拆分蓝图与表征前置条件

以下是拆分前需固定的行为，未在本轮改动驱动。先记录现有实现的返回值、事件顺序和失败路径，再逐轴提取。MTL 与 BMG 分别保留黄金向量，离线通过后仍须实机复核。

| 文件 | 独立变化轴 | 提取前门禁 |
| --- | --- | --- |
| [xe_core.cpp](../../intelxe-mtl/kernel/IntelXe/xe_core.cpp) | BO 与 VM 生命周期、队列与 fence、UMA 共享、平台内存区域 | 回放分配失败及逆序释放、等待期间销毁与槽位复用、超时后 fence 错误传播。逐位比对 MTL 系统内存与 BMG 显存的映射和 ioctl 返回 |
| [nvmtl_vk.c](../../intelxe-mtl/nullmoth/plugin/nvmtl_vk.c) | Vulkan 资源回收、提交与同步、稀疏绑定、诊断计数 | 模拟提交失败、跨队列完成乱序和延迟销毁，核对序号、水位、引用计数和错误码。对照 CTS 与像素结果 |
| [NVMTLObjects.m](../../intelxe-mtl/nullmoth/plugin/NVMTLObjects.m) | Metal 对象与 heap 驻留、IOSurface 导入、读回同步、扫描输出绑定 | 表征重复导入、最后引用释放、GPU 写后 CPU 读、解绑忙与重试。分别验证 UMA 零拷贝及独显像素、释放次数 |
| [IntelXeFB.cpp](../../intelxe-mtl/kernel/IntelXeFB/IntelXeFB.cpp) | 显示代际与端口、GGTT/DPT 生命周期、VBlank 与翻页、只读 sysctl | 对照 MTL eDP 与 BMG 五口寄存器向量，注入映射失败，回放迟到、重复中断及睡醒序列，核对退休顺序、计数与字段单位。实机复核 120 Hz 无轮询 |

### Wave 4 并发调度归因边界

本机只读快照中，`kern.sched=dualq`，P/E 各 8 个逻辑 CPU。`kern.bootargs` 含 `-flmhpm hcpower=4,4 hcboost=8`（分散出现），无 `-hctput`。IntelHybridCores 0.5.1 的 `debug.hc_tput=0`、`hc_mode=4`、`hc_smt=1`，`debug.hc_stat` 报告 P 0xfe01、E 0x1fe、累计 bg E/P 1769510/546799。FLMHPlatform 1.0.0 的 `debug.flmhpm.on=1`、`route=1`、`ac=1`、`epp=48`、`epp_bat=128`。吞吐开关已关闭，系统累计后台计数也有大量 E 核记录，无法从中还原单次采样窗口。

[placement.c](../tools/perf-suite/placement.c) 依次创建 UI、BACKGROUND、UTILITY 线程并立即 join，每 8 次 CPUID 采样休眠 100 µs。BACKGROUND 请求有返回码检查，99.4% 表示该线程采样点命中 P 核的比例，不代表全系统后台驻留时间。未记录有效 QoS 或等待期间的优先级提升。[并发探针](../tools/perf-suite/mixed_criticality_bench.py) 同时运行音频与 placement，8 个 CPU 和 1 个读盘进程只调用 `nice(+10)`，未显式请求 BACKGROUND。73.7% 是干扰下 UI 线程的独立采样比例，不能据此认定这些进程抢占了 P 核。

下一步保持启动参数和评分阈值不变。分别对照立即 join 与采样结束后再 join、nice 与显式后台 QoS，记录线程请求及有效优先级、每阶段 hc_stat 增量与热状态，交错重复空载和负载组。现有数据能确认采样口径，尚不能唯一归因到调度策略或等待者提权。
