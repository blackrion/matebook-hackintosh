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
- `hacktion`、`fastbuild`、`scripts/`、`.devtools/`：根工作区统一只读诊断/门禁/评测编排 CLI、带 `st_dev-st_ino` `flock` 并发互斥保护的 `clang-cache` 快速构建包装器、本地 `<2s` pre-push 护栏安装脚本（`scripts/install-hooks.sh`）与本地工具链缓存。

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

## 3. 端云双引擎 Carbon + Neon 极速协作协议（兼容 Codex 槽位切换）

面向 macOS 内核/驱动/整机原生白果开发，以 **本地 `<2s` 内循环 + GitHub 20 并发云端门禁 + 攒批单次物理重启** 实现极速研发与零黑屏/零 Panic 风险并存：

### 3.1 角色分工：主控 Gemini Carbon (High) + 执行子代理 Gemini Neon（可无缝切换 Codex）

- **主控 Gemini Carbon (High)（30 秒轻量锚点侦察 + 多路并行编排 + 跨家族复核验收）**：
  - **废除“零预读盲派”**：派发前先花 ≤30 秒用 `rg` / 目录结构做轻量侦察，锁定精确 `file:line` 锚点、关键符号与**严格无交集的文件白名单**，再一次并行派发多个独立子代理，避免子代理反复盲搜和写冲突。
  - **对话与汇报表达**：与机主对齐意图、明确验收标准与安全红线；收到子代理回传后，精炼、如实转述诊断、改动、分层证据与遗留风险。
  - **最终复核闭环**：子代理交付后，主控必须核对 `git status`、`git diff`、安全红线、逻辑自洽性与验证证据；小范围明显瑕疵直接收口，重大问题退回返工。
- **主力执行子代理 Gemini Neon（默认 `high`；切回 Codex 槽位时无缝映射 `gpt-6.3-astra`）**：
  - 凡源码/寄存器剖析、根因定位、驱动/内核/脚本/单测编写与性能优化，由主控带精确锚点与白名单派发给 `Neon`（默认 `high`；简单快查降档 `medium`；深层高危内核单轮只读闸门使用 `xhigh`/`high`）。
  - 当机主指定切换至 Codex 槽位时，同等角色无缝映射至 `gpt-6.3-astra`（默认 `reasoningEffort: "medium"`，快查 `low`，高危闸门 `high`，带客观自动化裁判的长周期攻坚按需启用 `persistent`）。
  - **子代理禁令**：严禁在本地日常开发循环中跑 50s+ 全仓全量回归或无差别触发 `kmutil`，严禁嵌套启动子代理。

| 任务类型 | Gemini Neon 默认档位 | Codex (`gpt-6.3-astra`) 映射档位 | 典型场景 |
|---|---|---|---|
| 只读快查 | `medium` | `low` | 快速查日志、搜符号、核对单点逻辑 |
| **常规剖析与编码（默认）** | **`high`** | **`medium`** | 根因排查、驱动/内核/脚本/单测实现、常规修 bug |
| 高危单次闸门 / 疑难升级 | `xhigh` / `high` | `high` | 高危内核路径单次只读终审（最多 1 轮，带 `NO_ISSUES_FOUND` 护栏）或常规档位失败升级 |
| 持续攻坚模式（按需启用） | — | `persistent` | 仅 Codex 槽位、带客观自动化裁判的长周期用户态优化/CTS/画质调优/只读地毯式审计（须守 5 条护栏） |

> 仅在机主明确指定时覆盖为其他档位。

### 3.2 端云双引擎 100x 极速研发闭环（Local `<2s` Inner Loop + GitHub 20-Way Cloud Gate）

1. **本地极速内循环（秒级、零重启优先）**：
   - **增量宿主单测（`<1s`）**：改完代码优先运行 `./hacktion test --changed`，只编译执行受改动影响的最小定向宿主单测集合。
   - **用户态零重启热注入（0 sudo / 0 `kmutil` / 0 重启）**：`NVMTLDriver` / Metal 插件改动一律走 `plugin-only` 构建 + `./hacktion run --plugin`（经 `nvmtl_interpose.dylib` 进程级热注入验证），彻底跳过 `/Library` 部署与重启。
   - **在线轻量体检**：日常状态与快速门禁统一使用 `./hacktion status`（`<0.3s`）与 `./hacktion gate --fast`（`~3s`）。
   - **严禁本地空转**：日常编码迭代中严禁反复执行 50s+ 全量回归或无差别重建 AuxKC。
2. **GitHub 公开仓 20 并发云端卸载（0 本机阻塞）**：
   - 将所有重型验证卸载到 `.github/workflows/` 免费 `macos-26-intel`（原生 `x86_64` macOS Tahoe 26.7.3 独立池，零 `arm64` 队列拥塞）高密度并行跑完（单次 PR 仅占 2 台 macOS VM，总墙钟目标 ~90s，且开启 `concurrency.cancel-in-progress: true` 新 push 秒杀旧跑）：
     - `ci.yml`：`verify-and-host-asan`（ACPI `iasl`/`acpiexec`/`ocvalidate` + 12 探针 + Python 单测 + 全量宿主 C/C++/ObjC 单测 `ASAN+UBSan` + `test_xe_mtl.sh`）、`driver-full-matrix`（5 大 Kext 全量并行编译符号校验 + `NVMTLDriver.bundle` + `nvmtl_interpose.dylib` + Vulkan provider + `vtdec` 及双 Artifact 归档；PR 仅在触及驱动/构建路径时触发）。
     - `toolchain-artifacts.yml`：云端预编译 `x86_64` Release 版 `libnvmtl_translate.dylib` 及 `MacKernelSDK` / `Vulkan-Headers` 快照并推送到滚动 Release `toolchain-cache`；本机通过 `./hacktion bootstrap --from-github` 秒拉，无需本地维护 Rust 工具链。
     - `codeql.yml`：云端免费 C/C++ 内核静态安全审计（越界、空指针、未初始化内存），零本机开销。
     - `release.yml`：推送 `v*` tag 或手动触发，全量构建 Kext + Userspace + ACPI SSDT 并打包发布分层 Release 与 `SHA256SUMS`。
3. **多 Worktree PR 并行 + 攒批单次物理重启（Batch Reboot Train）**：
   - 独立特性/修复走独立 `worktree` 分支提 PR，统一使用 T3 原生 `pull_request_*` + `watch_pull_request` + `ci_logs` 自动看护 CI（仓库显式指定 `blackrion/matebook-hackintosh`）。
   - 多个内核 PR 在云端双路全矩阵 CI + CodeQL 全绿后再一次性合并，**本机只执行 1 次 `/Library` 备份部署 + 1 次物理重启打包验收**（将“根因修复 + 故障现场只读 sysctl + 日志降噪 + 宿主黄金向量单测”打包在同一批，杜绝频繁重启）。

### 3.3 分级闸门与持续攻坚护栏（杜绝套娃复审）

- **普通路径（0 轮独立审校）**：用户态 `NVMTLDriver`、评测/门禁脚本、CI 配置、只读 sysctl、日志降噪、单测 → 执行子代理实现 + 主控跨家族复核验收闭环。
- **高危内核路径（严格 1 轮只读终审闸门）**：涉及 **页表/DPT/GGTT/DMA、`IOSimpleLock`/IRQ 中断上下文、AuxKC/EFI/ACPI 启动层、BMG/MTL 共享热路径** → 仅开 **1 轮**只读高档位（Neon `xhigh`/`high` 或 Codex `high`）终审，只查 Panic / 竞态 / 越界 / BMG 回归 / 安全红线，并强制附带 **`NO_ISSUES_FOUND` 防吹毛求疵护栏**；小发现一次性收口，**禁止第 2/3/4 轮复审套娃**（除非出现 Blocker 或机主明确要求）。
- **持续攻坚模式（`persistent`，仅 Codex 槽位按需启用）5 条铁律**：
  1. **Worktree 与构建隔离**：写任务一律 `isolation: "worktree"` 且指定独立输出目录（如 `/tmp/xe-persistent-*`），禁止污染主工作区；
  2. **不可篡改裁判**：严禁修改测试/门禁/裁判脚本及断言（如 `matebook14-native/tools/`、`tools/cts/skip.txt`、`tools/quality/`）；
  3. **显式目标与停手预算**：Brief 中写死量化验收指标与退出条件（连续 3 种独立策略无正向收益即回退至最佳提交并停手）；
  4. **零系统写入**：严禁写 `/Library`、EFI、NVRAM、执行 `sudo` 或触发重启，仅交付干净 commit/patch 与实验日志；
  5. **主控复核验收**：结束后由主控执行复核审查与本机复测，通过后再走集成/部署流程。

## 4. 并发写控制与冲突防护

在多路并行执行与多 Worktree PR 开发下，必须严格遵守 **正交白名单 + 共享缓存隔离输出** 原则：

1. **正交路径白名单（写权限互斥）**：同一时间对同一文件或紧耦合模块仅允许一个写者；并行派发多个子代理前，主控必须明确拆出**互不相交的路径白名单**，并注明「权限（只读/可写）」与「禁止触碰的既有未提交改动」。
2. **`fastbuild` 共享 CAS + 隔离输出规范**：
   - 并行构建可以安全共享 `.devtools/cas`（`LLVM_CACHE_CAS_PATH`），但**必须隔离构建输出目录**：通过显式 `--output <独立路径>`、`FASTBUILD_OUT=<独立路径>` 或启用 `FASTBUILD_AUTO_OUT=1` 自动分配进程/分支隔离输出目录，避免触碰 `.devtools/build` 默认输出锁冲突（exit 75）。
   - `FLMHPlatform/build.sh` 与 `verify.py` 的隔离输出目录须落在 `/tmp/matebook14-native-*` 白名单前缀下。
3. **独立 Review 原则**：高危内核审校新开**单次**只读子代理：
   - 本地未提交改动优先在共享工作区只读审校；
   - 若审校独立 worktree 改动，必须提供可达提交或完整补丁（含新增文件）及适用规则；
   - 仅在机主要求继续追问时沿原审校线程续聊。
4. **Worktree PR 隔离**：并行推进多个独立特性/PR 时使用 `isolation: "worktree"`，各自独立分支提交并通过 GitHub Actions 验证后再合入主线（注意主工作区未提交改动不会自动带入 worktree）。

## 5. 标准交接格式

### 主控（Carbon） → 执行子代理（Neon / Codex）委派单（Brief）
- **目标与验收标准**：要解决什么问题、做到什么算完成（含本地 `<2s` 最小验收命令）。
- **锚点与作用域**：主控 30 秒侦察给出的精确 `file:line` 锚点、目标仓库、**严格允许改动的路径白名单**（或明确“只读”）、需避开的并发/未提交文件。
- **约束与红线**：安全红线、BMG 零回归要求、构建输出隔离路径与依赖前置结论。
- **期望输出**：需要返回的结论结构、改动摘要与分层验证证据。

### 执行子代理 → 主控 回传（Handoff）
- **结论摘要**：直接给出结果或核心判断。
- **改动/发现清单**：
  - 写任务：列出修改文件路径与改动要点。
  - 审校任务：按严重级别（Blocker / High / Medium / Low）列出发现、精确位置及修复建议（无实质问题直接返回 `NO_ISSUES_FOUND`）。
- **验证证据**：执行的命令与真实输出，严格标注属于「离线结果」「云端 CI」「实机表现」还是「原生对照」（未覆盖的类别须明示）。
- **遗留风险与建议**：未覆盖项、潜在副作用、是否需进入本轮攒批重启列车或下一步建议。

### 主控验收闭环
- 收到写任务回传后，主控必须完成核验再向机主交付：
  - **Git 仓库内路径**：核对 `git status`、`git diff`（含暂存区与新增未跟踪文件）、确认严格未越出路径白名单，并复核关键校验结果；
  - **非 Git 管理路径**（根目录脚本、`mtl-scheduler-lab/`、`qos-study/` 等）：通过修改前后内容对比或校验值核验，确认未触碰红线与范围外文件。
