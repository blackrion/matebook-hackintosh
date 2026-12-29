## 变更摘要

- **目标**：简述本次 PR 解决的根因或新增的原生能力。
- **涉及模块**：
  - [ ] `native-kext/`（`XeGraphics`、`XeFramebuffer`、`XeMTLDriver` 与 Family2 契约）
  - [ ] `native-metal/`（AIR 编译、Xe-LPG 指令生成与命令编码）
  - [ ] `native-media/`（VideoToolbox 发现与媒体引擎）
  - [ ] `native-input/` 或 `native-platform/`（输入、拓扑、电源与分级启动）
  - [ ] `intelxe-mtl/`（旧栈对照或紧急修复）
  - [ ] `matebook14-native/`（ACPI / `FLMHPlatform` / 120 Hz 评测与门禁工具）
  - [ ] 根目录 CLI / CI / 协作规范（`hacktion` / `fastbuild` / `.github/` / `AGENTS.md` / `docs/agents/`）

## 四源真值对齐与真实计数器自检

- [ ] **KDK / Notion 核对**：涉及 `IOAccelerator` / `IOFramebuffer` / 沙盒 / 色彩 / 电源 / Display 14 / Xe / S0ix 等改动时，已核对本机 `KDK_26.7.3_25G342.kdk` 原厂符号或 Notion 硬件研究记录（不涉及填 N/A）
- [ ] **真实运行期计数器无回归**：同步核对桌面 `vbl_miss`、`color_unhandled`、`fallback wakeups`/`missed interrupt`、`PC3–PC10` 与外设真实速率，不以单一合成基准掩盖问题

## 证据分层签收（严格区分，禁止以推测替代测量）

- [ ] **离线结果** 贴出 `./hacktion native` 或针对性测试结果，列出跳过项和缺失依赖。
- [ ] **云端 CI** 记录 `native-offline`、`verify-and-host-asan`、构建矩阵和 CodeQL 实际触发的检查及结果。SDK 编译与匹配 25G342 的 KDK 验证分开记录。
- [ ] **本机实测** 记录 7D55 启动环境、实际加载的驱动及测试结果。未实测时标注缺口。
- [ ] **涉及 Metal 时** 分开记录离线回放、显式启用的进程探针和普通进程 `--default-device` 结果。记录队列完成、错误、像素回读及驱动身份。
- [ ] **原生白果对照**：已对齐原生白果参考指标，或明确标明当前缺口：`_无 / 缺口说明_`

## 原生架构纯净度确认

- [ ] **零旧兼容包袱**：未为了兼容 BMG 独显、Vulkan/ANV、SPIR-V 转译、`NVRM`/`NMXAccel` 桥接或 FFmpeg 包装而妥协原生设计（旧栈仅允许 P0 止血修复）
- [ ] **无降格妥协**：无未授权的降帧、降分辨率、降画质、禁用睡眠或削弱系统安全/沙盒妥协

## 部署与重启影响评估

请选择本次改动对应的最小验证/部署层级：

- [ ] **0 重启 / 纯离线**：仅文档、脚本、CI、单测或评测工具
- [ ] **0 重启 / 独立进程验证**：新原生 Metal / 媒体用户态原型在独立进程内闭环验证（免 sudo / 免 `kmutil`）
- [ ] **需 AuxKC 攒批重启**：涉及 `/Library/Extensions` 内核改动，合入后统一走单次攒批重启验收
- [ ] **高风险启动层（需独立 U 盘先验）**：涉及核心 GPU Kext / `FLMHPlatform.kext` / OpenCore / ACPI SSDT

## 安全红线自检

- [ ] 未触碰 Windows EFI、未破坏系统封印、未运行时写 NVRAM、未触发自动重启
- [ ] 未修改只读参考仓（`Snapdragon-Hackintosh/`）或 `efi-backup-*`
- [ ] 高危内核路径（页表 / DPT / GGTT / DMA / `IOSimpleLock` / IRQ / `IOGraphicsAccelerator2` 契约 / 启动层）已完成单轮只读审校（未涉及填 N/A）
