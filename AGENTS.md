# Workspace Agents Constitution (`matebook-hackintosh`)

本文件适用于 HUAWEI MateBook 14 2024（Meteor Lake `FLMH-XX-PCB`，macOS 26.7.3 Tahoe）整机原生白果大仓内所有 Agent。保持精简高信噪比，详细流程按需查阅下方拆分文档。

## 1. 工作区边界与单目标定调

- **唯一目标平台**：HUAWEI MateBook 14 2024（`FLMH-XX-PCB`，Core Ultra 5 125H，Intel Xe-LPG `8086:7D55` UMA，内屏 `2880×1920 @ 120 Hz` 10-bit OLED，macOS 26.7.3 Tahoe `25G342`）。
- **放弃旧栈兼容（强制定调）**：本仓已正式进入**纯原生 macOS 重构主线**。**不再兼容也不再维护** Arc BMG 独显、Vulkan/Mesa ANV 主路径、AIR→SPIR-V 转译器、`NVRM`/`NMXAccel`/`NMXAGDC` 桥接层、`FFmpeg` 媒体包装或历史兼容开关。旧代码仅作当前桌面应急对照与只读参考，**冻结新特性开发**，严禁为了“兼容旧栈/保 BMG 零回归”而扭曲或妥协原生新架构。
- **两大主线模块**：
  - `intelxe-mtl/`：图形与媒体模块。当前存量（`IntelXe`/`IntelXeFB`/`NMXAccel`/`NMXAGDC`/`NVMTLDriver`/Mesa ANV/`VideoToolbox`）属**待替换遗留栈**；新原生重构在此推进为 **双 Kext 同构（直接继承 `IOGraphicsAccelerator2` 的加速内核 + 含 AGDC 的 `IOFramebuffer`）+ 原生 `MTLIOAccelDevice`（`AIR Bitcode → NIR → Intel Xe-LPG ISA` 直出）+ 原生自动发现 VideoToolbox 引擎直驱**。
  - `matebook14-native/`：零二进制入库整机平台、源码 ACPI、`FLMHPlatform` 及 120 Hz / UMA / 像素契约评测套件。
- **统一入口**：日常体检/单测/门禁统一走 [`./hacktion`](hacktion)（详见 [`README.md`](README.md)）。
- **严格只读目录（严禁写入或入库）**：`Snapdragon-Hackintosh/`（原生架构参考）、`efi-backup-*`（EFI 备份）、`mtl-scheduler-lab/`、`qos-study/`。

## 2. 最高宪法：纯原生 Apple 同构第一性原理

目标不是“在旧兼容层上打补丁”，而是**整机全栈按 Apple 原生 macOS（Tahoe 26 SDK/KDK 语义）从头对齐、直接替代旧栈**：

1. **纯原生同构，拒绝兼容妥协**：
   - **架构、迁移顺序与 25G342 实测边界统一查阅[原生化路线图](docs/native-macos-roadmap.md)**。
   - **能用 macOS 系统服务与标准接口就绝不自造旁路**：图形内核直接继承 `IOGraphicsAccelerator2`（`IOMatchCategory = IOAccelerator`）并走标准 `IOAccelerator` UserClient；Metal 插件向 `MTLIOAccelDevice` 对齐，零 Vulkan、零 ANV、零 SPIR-V、编译与渲染解耦；VideoToolbox 直接对接系统自动发现与 Intel VCS/VECS 硬件引擎，零 FFmpeg、无需 Metal 预热。
   - **禁止向旧架构滑坡**：代码地图、上游 B580 文档、历史补丁和旧机型配置仅用于定位历史实现。**禁止**给旧 ANV/SPIR-V/`NMXAccel`/`NVRM`/BMG 路径加新特性或做兼容性折中，**禁止**靠降帧、降画质、禁用睡眠或破坏系统安全换取通过。
2. **整机六大白果标尺**：
   - **图形与 120 Hz 显示**：跨进程零拷贝 Tiled `IOSurface`（BGRA/10-bit/LA08/NV12/P010/Tile4）、纯 GPU 同步与硬件直翻、真 10-bit/色彩管线完整落地、全程零轮询回退与零迟到翻页。
   - **计算与媒体**：Metal / MPS / Vision / CoreImage / VideoToolbox 全契约达标，普通进程冷启直接可用，首帧与稳态帧节奏对标白果。
   - **CPU 混合架构调度**：把调度权尽量还给 XNU `dualq` 与准确拓扑/CPPC，前台交互、WindowServer、音频实时线程优先占 P 核，后台归 E 核，无调度抖动与无谓内核拦截。
   - **音频与输入**：CoreAudio 零 overload/迟到；触控板保留最小 LPSS I2C + `PNP0C50` 传输层并直连原生 `AppleMultitouchTrackpadHIDEventDriver`，键盘/背光/摄像头/传感器准确丝滑。
   - **网络、存储与 I/O**：Wi-Fi 6 / BT / NVMe / USB-C / Thunderbolt 吞吐与延迟对齐白果，尽量由系统原生类驱动接管。
   - **电源、温控与休眠**：空闲深度低功耗（`PC3–PC10` + Display PSR2/FBC/DC5-6）、风扇安静、真息屏与真休眠唤醒全链路干净恢复。
3. **单一目标极致纯净**：所有新增与重构代码仅面向 MateBook 14 2024（`8086:7D55`）原生 macOS 目标，**彻底解除 BMG 独显、独立 Vulkan 应用与旧兼容开关的约束**；每完成一项原生替代并验证通过，立即清理对应旧依赖，不留长期双轨。
4. **证据分层与诚实签收**：严格区分 **离线结果 / 云端 CI / 本机实测 / 白果对照**，缺对照项明示，绝不以推测替代测量。

## 3. 四源真值对齐前置闭环（动手前必查，禁止盲猜与止疼药）

1. **macOS 系统契约 → 先查本机 KDK**：本机已装逐位匹配的 [`/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk`](file:///Library/Developer/KDKs/KDK_26.7.3_25G342.kdk)（含 `IOAcceleratorFamily2`、`AppleIntelICLLPGraphicsFramebuffer`、`AppleIntelICLGraphics`、`kernel.dSYM`/`kernel.kasan`）。涉系统契约时优先经 `ghidra-headless` MCP / `ghidra-cli` 查单函数伪 C 与 xref，或用 `ipsw macho` 查符号，避免裸读海量汇编。
2. **Meteor Lake 硬件真值 → 先查 Notion + 本地 `qmd`**：经 `qmd`（已索引本仓文档，支持本地化 Notion 摘要）或 MCP `notion__notion-search` 检索「Hackintosh Research Lab｜黑苹果研究实验室」，避免重复摸黑与全页刷屏。
3. **超大源码精准定位 → 优先 `codebase-memory` MCP**：查 `xe_core.cpp`/`nvmtl_vk.c`/`IntelXeFB.cpp` 等大文件符号与调用链优先用 `codebase-memory` 拿精准行号区间再局部读取，减少整文件盲读。
4. **真实底层计数器门禁（去伪存真）**：每次验证先跑 `./hacktion counters`（`<0.2s` 6 行紧凑快照，支持 `--save`/`--diff`），盯死 `vbl_miss`、`color_unhandled`、`fallback wakeups`/`missed_irq`、`PC3–PC10`、`bpc10`/`PSR2`/`FBC` 与 Wi-Fi 真实速率。

## 4. 安全红线（强制）

1. 保护未提交工作和个人数据；未经机主明确授权，不对外发布、不回滚他人未提交改动、不改引导或电源策略。
2. `/Library` 更新须经审校与离线验证、做好备份后再部署，手动重启留给机主；高风险启动层改动先用独立 U 盘验证。
3. **绝对禁止**：触碰 Windows EFI、破坏系统封印（SSV）、运行时写 NVRAM、触发自动重启。

## 5. 按需查阅文档

- **全仓跨层契约地图、Unity Build 边界与五大核心数据流速查**：[`docs/agents/CODE_MAP.md`](docs/agents/CODE_MAP.md)
- **构建、本地 `<2s` 内循环、`fastbuild` 隔离、云端 CI 与攒批重启**：[`docs/agents/WORKFLOW.md`](docs/agents/WORKFLOW.md)
- **多 Agent / 跨模型编排（Gemini / Codex）、高危单轮审校、`persistent` 护栏与交接模板**：[`docs/agents/ORCHESTRATION.md`](docs/agents/ORCHESTRATION.md)
