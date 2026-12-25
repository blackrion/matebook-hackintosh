## 变更摘要

- **目标**：简述本次 PR 解决的根因或新增的能力。
- **涉及模块**：
  - [ ] `intelxe-mtl/`（内核 GPU / 显示 / 加速 / 用户态 Metal / Vulkan / VideoToolbox）
  - [ ] `matebook14-native/`（ACPI / `FLMHPlatform` / 120 Hz 评测与门禁工具）
  - [ ] 根目录 CLI / CI / 协作规范（`hacktion` / `fastbuild` / `.github/` / `AGENTS.md` / `docs/agents/`）

## 四源真值对齐与真实计数器自检

- [ ] **KDK / Notion 核对**：涉及 `IOAccelerator` / `IOFramebuffer` / 色彩 / 电源 / Display 14 / Xe / S0ix 等改动时，已核对本机 `KDK_26.7.3_25G342.kdk` 原厂符号或 Notion 硬件研究记录（不涉及填 N/A）
- [ ] **真实运行期计数器无回归**：同步核对桌面 `nmxaccel_vbl_miss`、`nmxaccel_color_unhandled`、`intelxe.stats`（`fallback wakeups` / `missed interrupt`）、`flmhpm.cstate_info`（`PC3–PC10`）与外设真实速率，不以单一合成基准掩盖问题

## 证据分层签收（严格区分，禁止以推测替代测量）

- [ ] **离线结果**：本地 `./hacktion test --changed`（或目标单测）/ `verify.py` 通过（附关键命令与结果）
- [ ] **云端 CI 矩阵**：GitHub Actions `verify-and-host-asan`（ACPI / OpenCore / 探针 / Python & 全量 ASAN+UBSan 宿主单测）与 `driver-full-matrix`（5 Kext + Metal/Vulkan/VT 用户态栈，如触及驱动路径）全绿
- [ ] **本机实测**：已在 MateBook 14 2024（`8086:7D55`）实机复测通过（如未实测，明确写明原因）
- [ ] **原生白果对照**：已对齐原生白果参考指标，或明确标明当前缺口：`_无 / 缺口说明_`

## 跨平台零回归确认

- [ ] **BMG 独显路径零回归**：`intelxe-mtl/` 共享热路径（页表 / GuC / VBlank / Metal / Vulkan）逐位确认未破坏 BMG（`e20b`/`e20c`/`e211`/`e212`/`G31`）逻辑（未触碰 `intelxe-mtl/` 则注明 N/A）
- [ ] **非目标配置与兼容性**：无未授权的降帧、降分辨率、降画质或关闭系统特性妥协

## 部署与重启影响评估

请选择本次改动对应的最小验证/部署层级：

- [ ] **0 重启 / 纯离线**：仅文档、脚本、CI、单测或评测工具
- [ ] **0 重启 / 进程级热注入**：用户态 `NVMTLDriver` / Vulkan 改动，可通过 `./hacktion run --plugin`（`nvmtl_interpose.dylib`）免 sudo / 免 `kmutil` 验证
- [ ] **需 AuxKC 攒批重启**：涉及 `IntelXeFB` / `NMXAccel` / `NMXAGDC` 等 `/Library/Extensions` 内核改动，合入后统一走单次攒批重启验收
- [ ] **高风险启动层（需独立 U 盘先验）**：涉及 `IntelXe.kext` / `FLMHPlatform.kext` / OpenCore / ACPI SSDT

## 安全红线自检

- [ ] 未触碰 Windows EFI、未破坏系统封印、未运行时写 NVRAM、未触发自动重启
- [ ] 未修改只读参考仓（`Snapdragon-Hackintosh/`）或 `efi-backup-*`
- [ ] 高危内核路径（页表 / DPT / GGTT / DMA / `IOSimpleLock` / IRQ / 启动层 / BMG+MTL 共享热路径）已完成单轮只读审校（未涉及填 N/A）
