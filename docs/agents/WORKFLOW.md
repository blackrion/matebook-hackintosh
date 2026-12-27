# 研发内循环、构建隔离与云端 CI 规范

本文件由根 [`AGENTS.md`](../../AGENTS.md) 拆分，供执行构建、单测、热注入、提 PR 与部署时按需查阅。

## 1. 本地 `<2s` 极速内循环（零重启优先）

- **增量宿主单测（`<1s`）**：改完代码优先执行 `./hacktion test --changed`，只跑受改动影响的最小宿主单测集合。
- **新原生原型优先独立进程验证（0 sudo / 0 `kmutil` / 0 重启）**：
  - 新原生 Metal（`AIR Bitcode → NIR → Intel Xe-LPG ISA`）、VideoToolbox 自动发现 stub、原生 `IOAccelerator` 原型优先在独立进程/独立测试二进制中闭环验收，不污染当前桌面也不依赖旧栈的 `plugin-only` / `nvmtl_interpose.dylib` 机制；
  - 旧 `NVMTLDriver` / `nullmoth/translator/`（SPIR-V）/ `mesa/`（ANV）已进入**冻结状态**（仅允许修阻断当前日用的 P0 崩溃或息屏），严禁因旧构建流程便利而继续把新需求往旧栈里塞。
- **在线轻量体检**：日常状态、真计数器红黑榜与快速门禁统一使用 `./hacktion counters`（`<0.2s` 6 行紧凑快照，支持 `--save`/`--diff`/`--json`）、`./hacktion status`（`<0.3s`）与 `./hacktion gate --fast`（`~3s`）。
- **低 Token 四源检索工具链（已接入 T3 Code 懒加载 MCP + `~/.local/bin` CLI）**：
  - `codebase-memory`（`codebase-memory-mcp`）：Tree-sitter SQLite 符号与调用图索引（1,489 文件 / 38k+ 节点），定位大文件精准函数行号与调用链；
  - `ghidra-headless`（`ghidra-headless-mcp` / `ghidra-cli`，指向 `~/Applications/ghidra_12.2_PUBLIC`）+ `ipsw`：定向查本机 `KDK_26.7.3_25G342.kdk` Mach-O 符号、伪 C 反编译与 xref；
  - `qmd`（`@tobilu/qmd`）：本地 Markdown 混合检索（已建 `native-docs`、`agent-docs`、`mtl-docs` 集合，可扩展本地 Notion 导出）。
- **禁止本地空转**：日常编码循环中严禁反复执行 50s+ 全仓全量回归或无差别重建 AuxKC。

## 2. `fastbuild` 共享缓存与构建输出隔离

- 并行构建可安全共享 `.devtools/cas`（`LLVM_CACHE_CAS_PATH`），但**必须隔离构建输出目录**：通过 `--output <独立路径>`、`FASTBUILD_OUT=<独立路径>` 或 `FASTBUILD_AUTO_OUT=1` 自动隔离，避免触碰 `.devtools/build` 默认输出 `flock` 锁冲突（exit 75）。
- `FLMHPlatform/build.sh` 与 `verify.py` 的隔离输出目录须落在 `/tmp/matebook14-native-*` 白名单前缀下。
- 可通过 `scripts/install-hooks.sh` 安装本地 `<2s` pre-push 护栏。

## 3. GitHub 20 并发云端门禁（`macos-26-intel`）

重型构建与全量校验统一卸载至 `.github/workflows/`（原生 `x86_64` macOS Tahoe 26.7.3 独立池，单 PR 约 90s，已开启 `concurrency.cancel-in-progress: true`）：

| 工作流 | 职责 |
|---|---|
| `ci.yml` | `verify-and-host-asan`（ACPI `iasl`/`acpiexec`/`ocvalidate` + 12 探针 + Python 单测 + 全量 C/C++/ObjC `ASAN+UBSan` + `test_xe_mtl.sh`）；`driver-full-matrix`（存量驱动与新原生构件的构建与归档，随旧栈退场同步精简） |
| `toolchain-artifacts.yml` | 云端预编译旧栈工具链及 `MacKernelSDK` 快照推送至滚动 Release `toolchain-cache`（仅为构建缓存加速；旧 `libnvmtl_translate.dylib` 与 `Vulkan-Headers` 随原生 Metal 替换后一起退役） |
| `codeql.yml` | 云端 C/C++ 内核静态安全审计（越界、空指针、未初始化内存） |
| `release.yml` | 推送 `v*` tag 或手动触发，全量构建并发布分层 Release 与 `SHA256SUMS` |

## 4. Worktree PR 并行与攒批重启列车（Batch Reboot Train）

- 独立特性/修复走独立 `worktree` 分支提 PR，统一使用 T3 原生 `pull_request_*` + `watch_pull_request` + `ci_logs` 自动看护 CI（显式指定仓库 `blackrion/matebook-hackintosh`）。
- 多个内核 PR 在云端双路全矩阵 CI + CodeQL 全绿后再一次性合入；**本机只做 1 次 `/Library` 备份部署 + 1 次手动物理重启验收**（将根因修复 + 故障现场只读 sysctl + 日志降噪 + 宿主黄金向量单测同批打包，杜绝频繁重启）。
- 历史参考：旧仓 `hackintosh-matebook14-tahoe` 已于 2026-12-24 完整归档至 `/Users/rains/Archives/hackintosh-matebook14-tahoe-20261224.tar.gz`；`mtl-scheduler-lab/` 与 `qos-study/` 仅保留只读兼容路径，主线评测统一在 `matebook14-native/tools/perf-suite/`。
