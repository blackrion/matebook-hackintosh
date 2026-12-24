# Workspace Agents Collaboration Protocol (T3 Code)

本文件适用于 `matebook-hackintosh` 统一大仓（Monorepo）工作区内的所有 Agent（主控 Agent 与 Codex 子 Agent），为当前主线开发的统一约束。

## 1. 工作区结构与工程原则

本仓库（`matebook-hackintosh`）是面向 HUAWEI MateBook 14 2024（Meteor Lake）的整机原生白果统一大仓。日常全局只读体检、门禁与检查统一从 [`./hacktion`](hacktion)（及 [`README.md`](README.md)）进入：

- **大仓两大核心主线模块（Active Mainline Modules）**：
  - `intelxe-mtl/`（**GPU/显示/加速/媒体驱动主力模块**）：原生 Intel Xe Meteor Lake（`8086:7D55` UMA）与 BMG 独显内核驱动（`IntelXe`、`IntelXeFB`，含 `XeMtlSwapLease` 主动帧交换保底频点与 `IntelXeFrameTrace` 硬件双节拍 VBlank 逐帧追踪环）、`NMXAccel` / `NMXAGDC`、用户态 Metal/Vulkan 栈（`NVMTLDriver`、Mesa ANV）及 `VideoToolbox` 硬件编解码（通过 `git subtree` 完整保留上游提交历史）。
  - `matebook14-native/`（**全新零包袱整机原生平台与 120 Hz 评测主力模块**）：彻底告别旧项目元脚本包袱，以零二进制入库树构建 MateBook 14 2024（`FLMH-XX-PCB`）可验证源码 ACPI（剔除遗留 `PNLF`；板级 ACPI/HWP/SMC 与集成补丁保留上游及 `blackrion` 原始版权归属做派生净树重构）、下一代板级驱动 `FLMHPlatform`（默认运行宿主核心算术/策略单测，传入 `LILU`/`MKSDK`/`VSMC_SDK` 时完整编译链接 kext）、极简硬件集成清单，以及独立新编写的对标并超越 `Snapdragon-Hackintosh` 的 **120 Hz Liquid Glass 拖窗、UMA 带宽、21 项像素契约与六层流畅度门禁套件**（`tools/frame-pacing/`、`tools/perf-suite/`、`tools/verify.py`）。
- **本地只读参考与忽略目录（Local Read-Only Reference & Gitignored Directories — 严禁入库或写入）**：
  - `Snapdragon-Hackintosh/`（只读参考仓）：`sqlsec/Snapdragon-Hackintosh` 裸机 ARM64 原生架构参考（`X1EGpuDcvsPolicy`、`X1ESurfaceFence`、`X1EFrameTrace` 与帧节拍门禁标杆）。
  - `hackintosh-matebook14-tahoe/`（已归档移除）：历史整机仓库，已于 2026-12-24 完整归档至 `/Users/rains/Archives/hackintosh-matebook14-tahoe-20261224.tar.gz`（含 `.git`、未提交改动与 `refs/t3/`）并移出工作区；保留 `.gitignore` 忽略项与 `matebook14-native` 版权来源及冻结路径防误写保护。
  - `mtl-scheduler-lab/`、`qos-study/`（只读兼容镜像）：保留原始路径以兼容本机外部脚本（如 `mtl-cpu`），主线评测统一在 `matebook14-native/tools/perf-suite/` 进行。
  - `efi-backup-*`：只读 EFI 备份目录，**严禁修改或删除**。
- `hacktion`、`fastbuild`、`.devtools/`：根工作区统一只读诊断/门禁/评测编排 CLI、带 `st_dev-st_ino` `flock` 并发互斥保护的 `clang-cache` 快速构建包装器与本地工具链缓存。

### 最高宪法：整机原生白果第一性原理（Zero-Compromise Whole-System Native Mac Parity）

本项目最高工程准则不是“能跑就行”，而是**整机全栈（不止 GPU，覆盖 CPU/调度/图形/显示/媒体/音频/输入/网络/存储/电源/休眠/系统集成）在架构与真实体感上无限逼近原生白果（Apple Silicon / Apple 原生核显 Mac）**：

1. **原生同构优先，零旧包袱**：任何架构决策、性能优化与缺陷修复都以苹果原生 macOS（Tahoe 26 SDK/KDK 与苹果官方软硬件接口语义）的第一性原理为准；**绝不把旧项目的历史补丁堆叠、绕路或兼容性包袱搬进新机代码**，也不接受靠降帧、降分辨率、降画质、降采样率或关闭系统特性换稳定/流畅的妥协方案。
2. **整机六大原生白果标尺**：
   - **图形与 120 Hz 显示**：跨进程零拷贝 Tiled `IOSurface`（App → WindowServer → Display 共享同一物理分块内存，CPU 访问按需懒同步/解块）；亚毫秒热路径分配与高效缓存维护（`CLFLUSHOPT`、有界复用池、严格一致性 PAT）；纯 GPU 侧同步与硬件翻页，120 Hz 全程零轮询回退、零迟到翻页。
   - **全栈原生计算与媒体**：Metal / MPS / Vision / CoreImage / VideoToolbox（硬解硬编）全契约达标，冷启动首帧与稳态帧节奏均以白果为标尺。
   - **CPU 调度与响应（Meteor Lake 大小核）**：前台交互、窗口合成、浏览器主线程与音频实时线程优先获得 P-core/高响应保障，后台任务合理归位，无调度抖动与无谓内核态开销。
   - **音频与外设输入**：CoreAudio 实时零 overload / 零迟到，触控板高回报率原生手势、键盘、亮度/背光、摄像头与传感器丝滑准确。
   - **网络、存储与 I/O**：Wi-Fi（802.11ax）/ 蓝牙 / NVMe / USB-C / Thunderbolt 吞吐、延迟与抗干扰稳定对齐白果。
   - **电源管理、温控与休眠唤醒**：空闲低功耗、负载升频线性、无断崖式热节流；休眠/唤醒后显示、GPU、音频、网络、外设全链路干净恢复（任何引导/电源策略改动须经机主明确授权并遵循安全红线）。
3. **证据分层与诚实签收**：所有结论严格区分 **离线结果**、**本机实测** 与 **白果原生对照**；缺乏白果实机对照的指标明确标明缺口，绝不以推测替代测量。
4. **跨平台零回归**：改动 `intelxe-mtl/` 时保持 BMG 独立显卡等既有路径逐位正确、零回归。

## 2. 安全红线（精简强制）

1. 保护未提交工作和个人数据；未经机主明确授权，不对外发布、不回滚/清理他人未提交改动、不改引导或电源策略。
2. `/Library` 更新须经审校与离线验证、做好备份后再部署，手动重启留给机主；高风险启动层改动先用独立 U 盘验证。
3. **绝对禁止**：触碰 Windows EFI、破坏系统封印、运行时写 NVRAM、触发自动重启。

## 3. T3 Code 白果内核定制协作协议（Neon 对话表达与复核审查 + Astra 6.3 全权剖析编码 + 分级闸门）

面向 macOS 内核/驱动/整机原生白果开发，职责清晰分离，兼顾**极低等待时间**与**零黑屏/零 Panic 风险**：

- **主控 Gemini 4 Neon（对话沟通 + 汇报转述 + 派发编排 + 复核审查）**：
  - **不做底层预剖析**：主控不再亲自深翻源码、查寄存器或做底层性能/根因剖析，所有代码调查、剖析、诊断、编写与调试统一委派给 Codex `gpt-6.3-astra`。
  - **对话与汇报表达**：负责与机主对齐意图、拆解明确的目标/白名单/红线/验收标准并派发给 Codex；收到 Codex 回传后，精炼、如实地向机主转述表达 Codex 的诊断、改动、验证证据与风险。
  - **跨家族复核审查**：Codex 交付后，主控负责最终复核审查（核对 `git status`、`git diff`、安全红线、逻辑自洽性与验证证据是否属实；小范围明显瑕疵可直接收口，重大问题退回 Codex 返工）。
- **主力执行 Codex `gpt-6.3-astra`（默认 `reasoningEffort: "medium"`）**：
  - 凡源码/寄存器剖析、根因定位、正式驱动/内核/脚本/单测编写与性能优化，经 `delegate_task`（线程首次前核对 `orchestrator_capabilities`）派发给 `gpt-6.3-astra` 自主完成，日常默认 **`medium`**（不无故升档 `high`；仅当 `medium` 多次失败或遇深层硬件/并发疑难时按需升级）。
  - **子 Agent 仅跑最小定向单测与增量构建**（如 `./hacktion build --only fb` + 目标单测），严禁每次改动跑全仓全量回归，严禁嵌套启动子 Agent。
- **持续攻坚模式（`reasoningEffort: "persistent"`）强制护栏**：
  - 仅用于**有客观、可重复、无需重启的自动化裁判（Verifier）**的长周期任务（如用户态 `NVMTLDriver` 像素/UMA 带宽闭环优化、Vulkan/ANV CTS 刷绿、VideoToolbox VMAF/BD-Rate 调优、纯离线宿主单测算法或高危内核只读地毯式审计）；**严禁**用于需部署 `/Library` + 重启验证的内核改动或日常小修补。
  - 执行 `persistent` 任务必须同时满足 5 条铁律：
    1. **Worktree 与构建隔离**：写任务一律使用 `isolation: "worktree"` 且指定独立构建输出目录（如 `/tmp/xe-persistent-*`），禁止与主工作区争抢 `fastbuild` 缓存或污染未提交工作；
    2. **不可篡改裁判**：严禁修改测试/门禁/裁判脚本及断言（如 `matebook14-native/tools/`、`tools/cts/skip.txt`、`tools/quality/`）；
    3. **显式目标与停手预算**：Brief 中写死量化验收指标与退出条件（如连续 3 种独立策略无正向收益即回退至最佳提交并输出实验报告停止）；
    4. **零系统写入**：严禁写 `/Library`、EFI、NVRAM、执行 `sudo` 或触发重启，只交付干净 commit/patch 与实验日志；
    5. **主控复核验收**：结束后由主控执行复核审查与本机复测，通过后再按既定流程处理后续集成/部署。
- **分级闸门（0 审校 vs 仅 1 轮高危闸门，杜绝套娃复审）**：
  - **普通路径（0 轮独立审校）**：用户态 `NVMTLDriver`、评测/门禁脚本、只读 sysctl、日志降噪、单测 → `Astra(medium/persistent)` 执行 + Neon 跨家族复核审查闭环。
  - **高危内核路径（严格 1 轮只读 `high` 闸门）**：涉及 **页表/DPT/GGTT/DMA、`IOSimpleLock`/IRQ 中断上下文、AuxKC/EFI/ACPI 启动层、BMG/MTL 共享热路径** → 开启**最多 1 轮**只读 `high` 终审，只查 Panic / 竞态 / 越界 / BMG 回归 / 安全红线，并强制附带 **`NO_ISSUES_FOUND` 防吹毛求疵护栏**；审校小发现一次性收口，**禁止第 2/3/4 轮复审套娃**（除非出现 Blocker 或机主明确要求）。
- **批处理重启与单写者优先**：
  - 驱动热修复默认共享工作区单写者；仅互不耦合的跨模块切片才同轮并行派发（严格路径白名单互斥，不盲目多开 Worktree）。
  - 需要重启的内核改动将“根因修复 + 关键故障现场只读 sysctl + 日志降噪 + 宿主黄金向量单测”打包在同一轮，力争一次重启命中。

### Codex `target.options.reasoningEffort` 默认档位

| 任务类型 | `reasoningEffort` | 典型场景 |
|---|---|---|
| 只读快查 | `low` | 快速查日志、搜符号、核对单点逻辑 |
| **常规剖析与编码（默认）** | **`medium`** | 根因排查、驱动/内核/脚本/单测实现、常规修 bug |
| 高危单次闸门 / 升级兜底 | `high` | 高危内核路径单次只读终审（最多 1 轮，带 `NO_ISSUES_FOUND` 护栏），或 `medium` 失败后的疑难升级 |
| **持续攻坚模式（按需启用）** | **`persistent`** | 带客观自动化裁判的长周期用户态优化、CTS 刷绿、编解码画质调优、高危内核深度只读审计（须守 5 条护栏） |

> 仅在机主明确指定时覆盖为其他档位。

## 4. 并发写控制与冲突防护

由于多模块共享同一工作区根目录，默认共享工作区下必须遵守 **单写者原则**：

1. **写权限互斥**：同一时间对同一文件、同一子仓库的耦合模块，以及**共享构建输出、生成文件和部署目标**（例如 `fastbuild` 默认写入的 `.devtools/build` 与 `.devtools/cas`），仅允许一个 Agent 写入；其余并行任务必须只读，或为并行构建指定独立输出目录/串行执行。
2. **显式作用域**：每次派发给 Codex 的写任务必须明确写明「权限（只读/可写）」「允许修改的路径白名单」「禁止触碰的既有未提交改动」。
3. **独立 Review 原则**：需要独立审校时，新开**单次**只读 `delegate_task`（`reasoningEffort: "high"`）：
   - 本地未提交改动优先在共享工作区只读审校；
   - 若在独立 worktree 中审校，必须提供可访问的提交或完整补丁（含新增文件）以及适用的工作区规则；
   - 若机主要求与同一审校者继续讨论，再沿该子线程续聊。
4. **Worktree 隔离**：仅当单一 Git 仓库内需要独立分支/PR 或彻底隔离的大改动时使用 `isolation: "worktree"`（注意主工作区未提交改动及根目录协议文件不会自动带入 worktree）。

## 5. 标准交接格式

### 主控 → Codex 委派单（Brief）
- **目标与验收标准**：要解决什么问题、做到什么算完成。
- **范围与权限**：目标仓库、允许改动的路径白名单（或明确“只读”）、需避开的未提交文件。
- **约束与上下文**：相关红线、关键文件/符号、依赖的前置结论。
- **期望输出**：需要返回的结论结构与验证证据。

### Codex → 主控 回传（Handoff）
- **结论摘要**：直接给出结果或核心判断。
- **改动/发现清单**：
  - 写任务：列出修改文件路径与改动要点。
  - 审校任务：按严重级别（Blocker / High / Medium / Low）列出发现、精确位置及修复建议。
- **验证证据**：执行的命令、结果，并明确标注属于「离线结果」「实机表现」还是「原生对照」（未覆盖的类别需注明）。
- **遗留风险与建议**：未覆盖项、潜在副作用或下一步建议。

### 主控验收闭环
- 收到 Codex 的写任务结果后，主控必须完成核验再向机主交付：
  - **Git 仓库内路径**：核对 `git status`、`git diff`（含暂存区与新增未跟踪文件）及关键校验结果；
  - **非 Git 管理路径**（根目录脚本、`mtl-scheduler-lab/`、`qos-study/` 等）：通过修改前后内容对比或校验值核验，确认未触碰红线与范围外文件。
