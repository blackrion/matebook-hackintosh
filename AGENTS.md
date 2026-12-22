# Workspace Agents Collaboration Protocol (T3 Code)

本文件适用于 `matebook-hackintosh` 统一大仓（Monorepo）工作区内的所有 Agent（主控 Agent 与 Codex 子 Agent），为当前主线开发的统一约束。

## 1. 工作区结构与工程原则

本仓库（`matebook-hackintosh`）是面向 HUAWEI MateBook 14 2024（Meteor Lake）的整机原生白果统一大仓。日常全局只读体检、门禁与检查统一从 [`./hacktion`](hacktion)（及 [`README.md`](README.md)）进入：

- **大仓两大核心主线模块（Active Mainline Modules）**：
  - `intelxe-mtl/`（**GPU/显示/加速/媒体驱动主力模块**）：原生 Intel Xe Meteor Lake（`8086:7D55` UMA）与 BMG 独显内核驱动（`IntelXe`、`IntelXeFB`，含 `XeMtlSwapLease` 主动帧交换保底频点与 `IntelXeFrameTrace` 硬件双节拍 VBlank 逐帧追踪环）、`NMXAccel` / `NMXAGDC`、用户态 Metal/Vulkan 栈（`NVMTLDriver`、Mesa ANV）及 `VideoToolbox` 硬件编解码（通过 `git subtree` 完整保留上游提交历史）。
  - `matebook14-native/`（**全新零包袱整机原生平台与 120 Hz 评测主力模块**）：彻底告别旧项目元脚本包袱，以零二进制入库树构建 MateBook 14 2024（`FLMH-XX-PCB`）可验证源码 ACPI（剔除遗留 `PNLF`；板级 ACPI/HWP/SMC 与集成补丁保留上游及 `blackrion` 原始版权归属做派生净树重构）、下一代板级驱动 `FLMHPlatform`（默认运行宿主核心算术/策略单测，传入 `LILU`/`MKSDK`/`VSMC_SDK` 时完整编译链接 kext）、极简硬件集成清单，以及独立新编写的对标并超越 `Snapdragon-Hackintosh` 的 **120 Hz Liquid Glass 拖窗、UMA 带宽、21 项像素契约与六层流畅度门禁套件**（`tools/frame-pacing/`、`tools/perf-suite/`、`tools/verify.py`）。
- **本地只读参考与忽略目录（Local Read-Only Reference & Gitignored Directories — 严禁入库或写入）**：
  - `Snapdragon-Hackintosh/`（只读参考仓）：`sqlsec/Snapdragon-Hackintosh` 裸机 ARM64 原生架构参考（`X1EGpuDcvsPolicy`、`X1ESurfaceFence`、`X1EFrameTrace` 与帧节拍门禁标杆）。
  - `hackintosh-matebook14-tahoe/`（只读冻结旧仓）：历史整机仓库，已退居只读参考，不再作为主线演进目录（保留既有未提交资料不删除）。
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

## 3. T3 Code 双 Agent 分工（主控编排 + Codex 专项执行/独立审校）

- **主控 Agent（T3 主线程）**：
  - 负责需求澄清、任务拆解、上下文与红线对齐、写权限协调、最终验证与向机主汇报。
  - 小改动、简单查询与轻量修复由主控直接完成，避免无意义的委派开销。
- **Codex（`target: { providerInstanceId: "codex", model: "gpt-6.3-astra", options: { reasoningEffort } }`）**：
  - 主控在线程首次委派前通过 `orchestrator_capabilities` 核对可用配置，再经 T3 `delegate_task` 调度 Codex 承担深度编码实现、独立 Code Review、架构/方案评审、复杂日志与驱动问题定位、以及并行只读调研。
  - 作为子 Agent 时直接完成所分配任务，除非任务明确要求，否则不再嵌套启动子 Agent。

### Codex `target.options.reasoningEffort` 默认档位

| 任务类型 | `reasoningEffort` | 典型场景 |
|---|---|---|
| 默认执行 | `medium` | 常规编码实现、定向调研、日志排查、测试编写、离线验证 |
| 审查与架构 | `high` | 独立 Code Review、回归审校、架构设计、底层/内核/驱动高风险方案评审 |

> 仅在机主明确指定时覆盖为其他档位。

## 4. 并发写控制与冲突防护

由于多模块共享同一工作区根目录，默认共享工作区下必须遵守 **单写者原则**：

1. **写权限互斥**：同一时间对同一文件、同一子仓库的耦合模块，以及**共享构建输出、生成文件和部署目标**（例如 `fastbuild` 默认写入的 `.devtools/build` 与 `.devtools/cas`），仅允许一个 Agent 写入；其余并行任务必须只读，或为并行构建指定独立输出目录/串行执行。
2. **显式作用域**：每次派发给 Codex 的写任务必须明确写明「权限（只读/可写）」「允许修改的路径白名单」「禁止触碰的既有未提交改动」。
3. **独立 Review 原则**：代码审查与复核默认新开只读 `delegate_task`（`reasoningEffort: "high"`）：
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
