# Workspace Agents Constitution (`matebook-hackintosh`)

本文件适用于 HUAWEI MateBook 14 2024（Meteor Lake `FLMH-XX-PCB`，macOS 26.7.3 Tahoe）整机原生白果大仓内所有 Agent。保持精简高信噪比，详细流程按需查阅下方拆分文档。

## 1. 工作区边界

- **两大主线模块**：
  - `intelxe-mtl/`：Intel Xe MTL（`8086:7D55` UMA）与 BMG 内核驱动（`IntelXe`/`IntelXeFB`）、`NMXAccel`/`NMXAGDC`、用户态 Metal/Vulkan（`NVMTLDriver`/`nullmoth/translator`/Mesa ANV）及 `VideoToolbox`。
  - `matebook14-native/`：零二进制入库整机平台、源码 ACPI、`FLMHPlatform` 及 120 Hz / UMA / 21 项像素契约评测套件。
- **统一入口**：日常体检/单测/门禁/热注入统一走 [`./hacktion`](hacktion)（详见 [`README.md`](README.md)）。
- **严格只读目录（严禁写入或入库）**：`Snapdragon-Hackintosh/`（原生架构参考）、`efi-backup-*`（EFI 备份）、`mtl-scheduler-lab/`、`qos-study/`。

## 2. 最高宪法：整机原生白果第一性原理

目标不是“能跑就行”，而是**整机全栈在架构与体感上无限逼近原生白果（Apple Silicon / Apple 原生核显 Mac）**：

1. **原生同构优先，主动架构破局**：以苹果原生 macOS（Tahoe 26 SDK/KDK 语义）第一性原理为准，不搬运旧仓补丁包袱，不靠降帧/降画质/关特性换稳定。
   - **严禁把上游既有架构当成不可挑战的前提**：`intelxe-mtl/README.md` 等上游说明（如“尽量不改 Mesa ANV”）仅代表上游来源，不限制本仓演进；遇结构性瓶颈（多跳着色器编译链、`libLLVM` 文本往返、沙盒重复编译、Vulkan/Metal 语义摩擦等），**必须主动提出整栈更优架构方案**（只读预热缓存、常驻编译服务、Rust 直读 AIR Bitcode、ANV 私有扩展等），绝不停留在战术补丁里“打地鼠”。
2. **整机六大白果标尺**：
   - **图形与 120 Hz 显示**：跨进程零拷贝 Tiled `IOSurface`、纯 GPU 同步与硬件直翻、真 10-bit/色彩管线完整落地、全程零轮询回退与零迟到翻页。
   - **计算与媒体**：Metal / MPS / Vision / CoreImage / VideoToolbox 全契约达标，冷启首帧与稳态帧节奏对标白果。
   - **CPU 混合架构调度**：前台交互、WindowServer、音频实时线程优先占 P 核，后台归 E 核，无调度抖动与无谓内核拦截。
   - **音频与输入**：CoreAudio 零 overload/迟到，触控板原生高回报手势、键盘/背光/摄像头/传感器准确丝滑。
   - **网络、存储与 I/O**：Wi-Fi 6（2×2 满速率）/ BT / NVMe / USB-C / Thunderbolt 吞吐与延迟对齐白果。
   - **电源、温控与休眠**：空闲深度低功耗（`PC3–PC10` + Display PSR/FBC/DC5-6）、风扇安静、休眠唤醒全链路干净恢复。
3. **跨平台零回归**：改动 `intelxe-mtl/` 时按代/按能力模块化隔离，保持 BMG 独显既有路径零回归，不以保守兼容阻挡 MTL 架构演进。
4. **证据分层与诚实签收**：严格区分 **离线结果 / 云端 CI / 本机实测 / 白果对照**，缺对照项明示，绝不以推测替代测量。

## 3. 四源真值对齐前置闭环（动手前必查，禁止盲猜与止疼药）

1. **macOS 系统契约 → 先查本机 KDK**：本机已装逐位匹配的 [`/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk`](file:///Library/Developer/KDKs/KDK_26.7.3_25G342.kdk)（含 `IOAcceleratorFamily2`、`AppleIntelICLLPGraphicsFramebuffer`、`AppleIntelICLGraphics` 完整符号及 `kernel.dSYM`/`kernel.kasan`/`IOGraphicsFamily.dSYM`/`IOAudioFamily.dSYM`）。涉 `IOAccelerator`/`IOPresentment`/`IOFramebuffer`/色彩/gamma/UMA/电源/XNU ABI，动手前先用 `nm`/`otool` 核对苹果原厂契约。
2. **Meteor Lake 硬件真值 → 先查 Notion + Linux 源码**：优先经 MCP `notion__notion-search` / `notion__notion-fetch` 检索机主「Hackintosh Research Lab｜黑苹果研究实验室」（已沉淀 `NMTrust`、i915 `PSR`/`DC3CO`/`intel_display_power`/`XELPDP Type-C`、PMC MUX、S0ix、iwlwifi/AWDL、SOF/LPSS/GPIO 等分证据级对照），避免重复摸黑。
3. **用户态原生形态 → 对照 Apple 框架 + `Snapdragon-Hackintosh`**：着色器编译/预热缓存、编译服务、21 项像素契约与 6 层帧节拍以苹果框架与参考仓已验证工程为标尺。
4. **真实底层计数器门禁（去伪存真）**：不以单一合成基准绿灯结项，必须同步盯死真实运行期计数器——桌面错帧 `nmxaccel_vbl_miss`、色彩丢弃 `nmxaccel_color_unhandled`、内核兜底/丢中断 `intelxe.stats`（`fallback wakeups`/`missed interrupt`）、深度省电 `flmhpm.cstate_info`（`PC3–PC10`）及外设真实速率（如 Wi-Fi `2402 Mbps`）。

## 4. 安全红线（强制）

1. 保护未提交工作和个人数据；未经机主明确授权，不对外发布、不回滚他人未提交改动、不改引导或电源策略。
2. `/Library` 更新须经审校与离线验证、做好备份后再部署，手动重启留给机主；高风险启动层改动先用独立 U 盘验证。
3. **绝对禁止**：触碰 Windows EFI、破坏系统封印（SSV）、运行时写 NVRAM、触发自动重启。

## 5. 按需查阅文档

- **构建、本地 `<2s` 内循环、`fastbuild` 隔离、云端 CI 与攒批重启**：[`docs/agents/WORKFLOW.md`](docs/agents/WORKFLOW.md)
- **多 Agent / 跨模型编排（Gemini / Codex）、高危单轮审校、`persistent` 护栏与交接模板**：[`docs/agents/ORCHESTRATION.md`](docs/agents/ORCHESTRATION.md)
