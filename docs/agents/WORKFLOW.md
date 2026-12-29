# 研发内循环、构建隔离与云端 CI 规范

遵守根 [AGENTS.md](../../AGENTS.md)。开发阶段和验收目标以[原生化路线图](../native-macos-roadmap.md)为准，源码入口见[代码地图](CODE_MAP.md)。

## 1. 原生开发与分层验证

验证前先跑 `./hacktion counters`，需要差分时用 `--save <文件>` 和 `--diff <文件>`。用 `./hacktion status` 核对启动环境与加载版本。旧桌面上的计数器和 `./hacktion gate --fast` 快照只说明该次启动的状态。

| 场景 | 仓库根目录命令 | 结果边界 |
|---|---|---|
| 修改 `native-*` 后 | `./hacktion native --changed` | 相对 HEAD 的改动。提交后没有命中模块时，按模块选择明确的验证用例 |
| 快速离线检查 | `./hacktion native --fast` | 源码检查、小型宿主测试 |
| 原生门禁 | `./hacktion native --gate` | 编译数据库、AST、改动模块和受影响的 Clang 静态分析 |
| 完整原生检查 | `./hacktion native` | 五模块编译、宿主测试和 Clang 静态分析。匹配 25G342 系统与 KDK 时再查链接 ABI |
| Python 单测 | `./hacktion native --all-tests` | 按模块隔离板级、平台、Kext 与工具链单测，核对发现和实跑 ID，列明跳过项 |
| 仓库回归 | `./hacktion check` | 板级验证和旧栈宿主测试。独立于原生检查 |

独立进程验证 Metal ABI、编译、批回放和媒体工厂，无需 `sudo`、`kmutil` 或重启。只有在隔离启动并核对目标双 Kext、插件与硬件后，才验证普通应用自动发现、GPU 完成与像素、WindowServer 合成、睡醒恢复。媒体冷启动单独验收，不预热 Metal。宿主测试与 CI 均不能替代实机结果。

`./hacktion test --changed` 按其宿主测试清单选例。`./hacktion build` 和 `./hacktion run` 对应旧栈构建和插件注入。历史 P0 日志及旧实现仅供只读对照。不得把旧命令的成功当作原生门禁通过。

按需用 `ipsw class-dump` / `ipsw dyld` 解析本机 `25G342` 共享缓存（`Metal`、`AppleIntelICLGraphicsMTLDriver`、`AppleGVA`、`VideoToolbox`），用 `llvm-objdump` / `nm` / `ghidra-cli` 对照 `KDK_26.7.3_25G342.kdk`，用 Mesa `brw` 与 `gen125.xml` 批解码器核验 GPU 指令包，用 `qmd` 查板级资料，仓内直接用 `rg`、`ast-grep` 与 Clang `compile_commands.json` 定位。避免反复全仓重建或无差别重建 AuxKC。

### 原生编译环境和增量验证

使用 Python 3.10+、Xcode Metal Toolchain、`ast-grep`、`iasl` 和 `pkg-config`。快速检查无需安装 BRW。下例使用 `uv` 创建本地隔离环境。已有环境可跳过第一行，也可用 Python 的 `venv` 和 `pip` 安装同一份依赖。

```sh
uv venv --python python3 .devtools/prebuilt/native-compiler
uv pip sync --python .devtools/prebuilt/native-compiler/bin/python native-metal/scripts/requirements.txt
./hacktion native
./hacktion refs compdb --write
./hacktion native --gate --json
```

- [BRW 构建工具](../../native-metal/scripts/mesa_brw.py)按提交和补丁摘要选择静态库。`MESA_REPO` 可指定已有的 Mesa Git 对象库。未指定且本机无该提交时，首次构建会获取固定提交。发布和验证模式分开，后者拒绝 `NDEBUG`。Ninja 只在本工作树补建缺失产物。
- `refs compdb --write` 将板级和原生编译命令合并写入根目录。`--all` 另加旧驱动，标准输出或显式导出到 `/tmp` 只含所选参考条目。两种写入入口共享目录锁，保留独立的临时文件。`--gate` 会拒绝过期数据库。
- `./hacktion native --profile` 测当前工作树。`HACKTION_NO_CCACHE=1 ./hacktion native` 可独立复核。Clang 分析只接受无诊断的完整 plist，发现问题时重跑文本模式保留定位信息。
- `native-kext/build` 的写入互斥，使用现有输入的验证可并行读。`NM_STAGE_DIR` 可隔离原生 Metal 探针的输出目录。
- 可选源码缓存位于 `.devtools/prebuilt/`，不入库。`battery/vsmc.tar.gz` 对应 [VirtualSMC 锁定值](../../matebook14-native/drivers/integrations/dependencies.lock.json)。媒体参考使用 [media-driver 8d86c52](https://github.com/intel/media-driver/tree/8d86c52ce485cf134c6a6da919743273d1e34cdb) 和 [gmmlib 9bb7b2c](https://github.com/intel/gmmlib/tree/9bb7b2c24ce5b1fce3c92c6f8de7e8cf8d8ae9a1)，目录名分别为 `media-driver-8d86c52`、`gmmlib-9bb7b2c`。也可指定 `BATTERY_SDK`、`INTEL_MEDIA_SRC` 和 `INTEL_GMM_SRC`。缺少源码时以实际 `SKIP` 为准。

## 2. `fastbuild` 共享缓存与构建输出隔离

- 并行构建可安全共享 `.devtools/cas`（`LLVM_CACHE_CAS_PATH`），但**必须隔离构建输出目录**：通过 `--output <独立路径>`、`FASTBUILD_OUT=<独立路径>` 或 `FASTBUILD_AUTO_OUT=1` 自动隔离，避免触碰 `.devtools/build` 默认输出 `flock` 锁冲突（exit 75）。
- `FLMHPlatform/build.sh` 与 `verify.py` 的隔离输出目录须落在 `/tmp/matebook14-native-*` 白名单前缀下。
- 可通过 `scripts/install-hooks.sh` 安装本地 `<2s` pre-push 护栏。

## 3. GitHub 云端门禁

重型构建与全量校验由 [GitHub 工作流](../../.github/workflows/) 执行。按目标提交的实际作业、产物和系统版本记录覆盖面。缓存与旧栈作业不决定原生依赖。

| 工作流 | 职责 |
|---|---|
| `ci.yml` | `verify-and-host-asan`（ACPI `iasl`/`acpiexec`/`ocvalidate` + 12 探针 + Python 单测 + 全量 C/C++/ObjC `ASAN+UBSan` + `test_xe_mtl.sh`）；`driver-full-matrix`（存量驱动与新原生构件的构建与归档，随旧栈退场同步精简） |
| `toolchain-artifacts.yml` | 云端预编译旧栈工具链及 `MacKernelSDK` 快照推送至滚动 Release `toolchain-cache`（仅为构建缓存加速；旧 `libnvmtl_translate.dylib` 与 `Vulkan-Headers` 随原生 Metal 替换后一起退役） |
| `codeql.yml` | 云端 C/C++ 内核静态安全审计（越界、空指针、未初始化内存） |
| `release.yml` | 推送 `v*` tag 或手动触发，全量构建并发布分层 Release 与 `SHA256SUMS` |

## 4. Worktree PR 并行与攒批重启列车（Batch Reboot Train）

- 独立特性/修复走独立 `worktree` 分支提 PR，统一使用 T3 原生 `pull_request_*` + `watch_pull_request` + `ci_logs` 自动看护 CI（显式指定仓库 `blackrion/matebook-hackintosh`）。
- 多个内核 PR 在云端双路全矩阵 CI 与 CodeQL 通过后再合批。把修复、只读诊断和宿主回归一起交付。涉及引导或电源策略须有机主明确授权，高风险启动层先用独立 U 盘验证。`/Library` 更新前须审校、离线验证和备份。所有重启由机主手动执行。
- 历史参考：旧仓 `hackintosh-matebook14-tahoe` 已于 2026-12-24 完整归档至 `/Users/rains/Archives/hackintosh-matebook14-tahoe-20261224.tar.gz`；`mtl-scheduler-lab/` 与 `qos-study/` 仅保留只读兼容路径，主线评测统一在 `matebook14-native/tools/perf-suite/`。
