# Meteor Lake Xe-LPG (`8086:7D55`) 历史 Bring-up 记录

> [!IMPORTANT]
> **仅作历史状态参考（旧 ANV/NMX 栈已冻结）**：当前唯一演进主线见根仓库[整机 macOS 原生化路线图](../../../../docs/native-macos-roadmap.md)。本仓已放弃 BMG 独显、Vulkan/ANV、AIR→SPIR-V、`NMXAccel`/`NMXAGDC` 桥接与 FFmpeg 媒体包装的兼容义务；下表仅记录旧栈已验证过的硬件点亮事实，**不得作为继续给 ANV/`NMXAccel`/SPIR-V 添加特性的开发待办**。

目标设备为 Core Ultra 5 125H（`8086:7D55`，Graphics `12.70` / Media `13.00` / Display `14.00`）驱动 `2880 × 1920 @ 120 Hz` 内屏 eDP OLED。

[历史设计记录](../../design/DESIGN-meteor-lake.md) · [帧路径与验证](120hz-and-zerocopy.md) · [开发工具](../../../tools/README.md)

## 旧栈已验证的硬件能力基线（供原生重构复查硬件真值）

| 里程碑 | 遗留栈已证实的 7D55 硬件事实 | 原生重构去向（见路线图） |
|---|---|---|
| M0 | `xe_platform.cpp` 与 `mtl_guc_70.bin` / `mtl_huc_gsc.bin` 固件加载已验证 | 仅保留 7D55 硬件初始化与固件加载，剥离 BMG 分支 |
| M1 | GuC 队列提交、PPGTT/UMA 系统页映射、中断与 `xe_waitchan` 已跑通 | 重构为直接继承 `IOGraphicsAccelerator2` 的单一权威加速内核，彻底移除旁路 `IOService` |
| M2 | 遗留 `xemac` + ANV + `nullmoth/plugin` 跑通基础桌面与像素测试（已冻结） | **整批替换**：直接实现基于 `MTLIOAccelDevice` 的原生 Metal 与 `AIR Bitcode → NIR → Intel Xe-LPG ISA`（零 Vulkan / 零 ANV / 零 SPIR-V） |
| M3 | Display 14（`2880×1920@120 Hz`、DPCD 背光、DMC v2.23、10-bpc、Tile4 DPT 直扫）已点亮 | 将 AGDC 并入显示内核并淘汰 `NMXAccel` 夹层，在原生双 Kext 架构上落地真 120 Hz、色彩管线与 PSR2/FBC/DC5-6 |
| M4 | 7D55 Media GT1 硬件具备 H.264/HEVC/AV1 编解码能力（旧栈依赖 FFmpeg+Vulkan，已冻结） | **整批替换**：先验证系统级 VideoToolbox 自动发现边界，再直驱 VCS/VECS 硬件媒体引擎零拷贝读写 `IOSurface` |

## 只读运行态核查

在仓库根目录优先使用 `./hacktion status` 与 `./hacktion counters`（或 `bash intelxe-mtl/tools/mtl/xe-mtl.sh status`），核对加载 Kext UUID、实际翻页与底层硬件计数，严禁以旧合成结果代替实机证据。
