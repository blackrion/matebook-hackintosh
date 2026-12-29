# intelxe-mtl — Meteor Lake (`8086:7D55`) 旧图形与媒体栈（冻结）

> [!IMPORTANT]
> **新开发请转到 [native-kext](../native-kext/)（双 Kext、XeMTLDriver）、[native-metal](../native-metal/)（编译与编码）和 [native-media](../native-media/)（原生媒体）。** 本目录仅供 MateBook 14 2024 历史复现、旧桌面对照与硬件资料查证。
> - **现存旧栈已冻结**：目录中源自上游 Arc B580 的 **Vulkan / Mesa ANV（`mesa/`）**、**AIR→SPIR-V 转译器（`nullmoth/translator/`）**、**`NVMTLDriver`（`nullmoth/plugin/`）**、**`NVRM`/`NMXAccel`/`NMXAGDC` 桥接** 与 **FFmpeg 媒体包装（`videotoolbox/ffmpeg/`）** 均属**待整批替换的遗留栈**，不再添加新特性，也不再维护 BMG 独显或独立 Vulkan 兼容性。
> - **唯一演进主线**：见根仓库[整机 macOS 原生化路线图](../docs/native-macos-roadmap.md)——直接构建 Apple 同构双 Kext（`IOGraphicsAccelerator2` + 含 AGDC 的 `IOFramebuffer`）、原生 `MTLIOAccelDevice`（`AIR Bitcode → NIR → Intel Xe-LPG ISA`）与原生自动发现 VideoToolbox 媒体直驱。

## 当前目录边界（区分“待替换遗留代码”与“可复用底层硬件知识”）

| 路径 | 当前定位 | 重构去向 |
| --- | --- | --- |
| `kernel/IntelXe/` | 现有 GuC/HuC/PPGTT/SLPC/Xe 硬件代码（含旁路 xe uAPI） | 提取 7D55 硬件真值并重构为直接继承 `IOGraphicsAccelerator2` 的原生加速内核，淘汰旁路 `IOService` 与 BMG 分支 |
| `kernel/IntelXeFB/` | 现有 Display 14（120 Hz eDP / DPT / DPCD 背光 / 10-bpc） | 并入 AGDC 成为原生 `IOFramebuffer` + `DisplayPipe` 单一显示内核，直接共享加速内核 UMA 页 |
| `nullmoth/` | **遗留已冻结**：`NVMTLDriver` + AIR→SPIR-V + `NMXAccel`/`NMXAGDC` | 待原生 `MTLIOAccelDevice` 与双 Kext 验收通过后整批删除 |
| `mesa/` | **遗留已冻结**：Mesa ANV Vulkan 驱动及 92 份旧补丁 | 不再作为 Metal 后端；新编译器仅按需直接复用上游 Intel NIR→ISA 编译器模块 |
| `videotoolbox/` | **遗留已冻结**：依赖 FFmpeg 与 Vulkan Video 的编解码包装 | 待原生自动发现 + VCS/VECS 零拷贝直驱验收通过后整批删除 |
| `vulkan/` | **遗留已冻结**：可选 Wine/DXVK Vulkan 提供者 | 不再维护，随旧栈退出 |
| `firmware/`、`tools/`、`docs/` | 固件拉取脚本、MTL 工具与历史设计记录 | 仅按 7D55 原生需求保留和演进 |

---

*历史说明：如需查阅原始上游 Arc B580 / ANV 项目的完整 README 与测量数据，请使用 `git show 2e57ee6:intelxe-mtl/README.md`。历史文档仅用于溯源，不构成本仓架构约束。*

## Hardware references and licence

Linux `xe`、i915、Intel `media-driver` 与 Mesa Intel 编译器仅作为 **Meteor Lake Xe-LPG（`8086:7D55`）** 硬件规格与编译后端参考。新重构代码不再维护 BMG 独显或独立 Vulkan 路径，统一按[整机 macOS 原生化路线图](../docs/native-macos-roadmap.md)验收。

## Reporting a problem

Use `./hacktion status` and `./hacktion counters` from the monorepo root to collect read-only diagnostics. Remove serial numbers, UUIDs, MAC addresses and user names before sharing logs.

## Licence

- **Our code:** MIT (`LICENSE`).
- **PolyForm Noncommercial 1.0.0:** 遗留 `nullmoth/` 与 `kernel/IntelXeFB/IntelXeFB.cpp`.
- **LGPL-3.0-or-later:** 遗留 `nullmoth/translator/`.
- **GuC/HuC firmware:** Intel's `LICENSE.xe`; not in the repository (`firmware/fetch.sh` downloads it).

详情见 `docs/LICENSING.md` 与 `NOTICE`。

## Credits

- Linux `xe`、i915、`media-driver`（Intel）与 [Mesa](https://mesa3d.org)（硬件文档与 Intel 编译器参考）。
- 遗留旧栈历史致谢：[nullmoth](https://github.com/nullmoth/nvidia-macos-driver)、[metal2vulkan](https://github.com/steelbrain/metal2vulkan)、[widlarizer/mesa](https://github.com/widlarizer/mesa) 与 FFmpeg（随旧栈退出）。

Intel, Arc, Apple, macOS and Metal are trademarks of their owners.
