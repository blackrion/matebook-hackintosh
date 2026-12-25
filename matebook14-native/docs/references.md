# 本地资料与源码定位

从工作区根目录运行。工具只读现场文件，无网络、索引或缓存文件。默认清单是 JSON。

```sh
./hacktion refs
./hacktion refs find 'def compile_tool'
./hacktion refs find 'flmhpmepp' --limit 8
./hacktion refs find 'class IOService :' --framework Kernel
./hacktion refs find CAMetalLayer --framework QuartzCore
./hacktion refs find MTLCommandBuffer --framework Metal
./hacktion refs find IOSurfaceRef --sdk
```

`find` 按区分大小写的字面量匹配，每行输出绝对路径、从 1 开始的行号和原文，默认最多 30 行。命中返回 0，无命中返回 1，参数错误或缺少所需工具返回 2。默认搜根目录的 `hacktion`、`fastbuild` 和 `matebook14-native` 源码、测试、配置、补丁及文档。指定 `--framework` 后只搜该框架头文件，可重复指定。`--sdk` 扫清单内全部框架，指定框架更快。

`inventory` 与无参数命令等价。用 `sw_vers` 的系统 build 精确匹配 `/Library/Developer/KDKs/KDK_*_<build>.kdk`。查看 `xnu`、`matching_kdks` 中的 kernel 和 DWARF 路径。空数组表示未找到匹配，缺失项为 null。SDK 来自 `xcrun --sdk macosx`，版本可与系统不同。符号化前另核对现场 UUID，清单只检查 build 与路径。

## 给 clangd 生成编译数据库

```sh
db=$(mktemp -d)
./hacktion refs compdb > "$db/compile_commands.json" &&
  xcrun clangd --compile-commands-dir="$db" --check="$PWD/matebook14-native/tools/perf-suite/placement.c"
```

输出仅走 stdout。按 [verify.py](../tools/verify.py) 的 `tools/*/*.[cm]` 和 [build.sh](../drivers/FLMHPlatform/build.sh) 的宿主 C++17 单测生成。显式指定 SDK，保留编译标志，使用 `-c`，省去链接专用的 `-framework` 和可执行文件输出。未生成依赖外部 SDK 的 kext 编译命令。切换 SDK、增删探针后重新生成，修改构建参数时同步核对。

## 问题与测试地图

| 问题 | 定位入口 | 对照或测试 |
|---|---|---|
| 拖窗迟到、滚动丢帧 | QuartzCore 的 CAMetalLayer、`native_window_drag.m`、KDK `IOAcceleratorFamily2`（4,707 符号） | [帧时间线](../tests/test_frame_timeline.py)、[六层门禁](../tests/test_native_mac_gate.py) |
| 显示色彩、10-bit、PSR/FBC | KDK `AppleIntelICLLPGraphicsFramebuffer`（18,511 符号）与 `AppleIntelICLGraphics`（5,440 符号） | [EDID 色彩审计](../tests/test_edid_color_audit.py) |
| 纹理像素、UMA 带宽 | Metal、IOSurface 头文件与 KDK `IOGraphicsFamily.kext.dSYM` | [像素契约](../tools/perf-suite/metal_pixel_regression.m)、[带宽探针](../tools/perf-suite/gpu_uma_bw.m) |
| HWP、调度、SMC、音频 | [HWP 与 SMC 算术](../drivers/FLMHPlatform/hwp_math.h)、KDK `kernel.dSYM` / `IOAudioFamily.kext.dSYM` | [宿主单测](../drivers/FLMHPlatform/tests/test_flmh_platform.cpp) |
| ACPI、板级配置 | `board/flmh-2024`、`tests/namespace.dsl` | [整机单测](../tests/test_suite.py) |
| 内核服务与硬件真值 | Kernel/IOKit 框架、本机匹配 `KDK_26.7.3_25G342.kdk` 及机主 Notion「Hackintosh Research Lab」硬件研究库 | 动手前先核对 KDK 原厂契约与 Linux 上游固定快照 |

驱动源码位于工作区根目录 `intelxe-mtl/`；本工具聚焦 `matebook14-native/`、根工作区脚本与 Apple SDK/KDK，不遍历旧仓或 EFI 备份。

## 低 Token 源码 / KDK / 文档检索工具链

- **大仓符号与调用图**：`codebase-memory-mcp`（已接入 T3 MCP `codebase-memory`，支持 `codebase-memory-mcp cli search_graph --project Users-rains-hacktion ...`）。
- **本机 KDK Mach-O 与伪 C 逆向**：`ipsw macho info --symbols --arch x86_64 <kext>` 与 `ghidra-headless-mcp` / `ghidra-cli`（已接入 T3 MCP `ghidra-headless`，指向 `/Users/rains/Applications/ghidra_12.2_PUBLIC`）。
- **本地 Markdown 摘要检索**：`qmd search <query>`（已接入 T3 MCP `qmd`，内置 `native-docs`、`agent-docs`、`mtl-docs` 集合）。
- **实时底层计数器红黑榜**：`./hacktion counters`（`<0.2s` 6 行紧凑视图，支持 `--save` / `--diff` / `--json`）。
