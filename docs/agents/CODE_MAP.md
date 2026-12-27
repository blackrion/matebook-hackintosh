# 全仓跨层契约与大文件速查地图 (`CODE_MAP`)

> [!IMPORTANT]
> **仅作旧栈定位参考（已冻结）**：本页记录当前存量的遗留调用链，**不代表新架构要求**。本仓已全面切入 MateBook 14 2024（`8086:7D55`）纯原生 macOS 重构（详见[整机 macOS 原生化路线图](../native-macos-roadmap.md)）：**不再兼容 BMG 独显、Vulkan/ANV、SPIR-V 转译、`NVRM`/`NMXAccel`/`NMXAGDC` 桥接与 FFmpeg 媒体包装**。严禁以本页旧链路为理由继续在旧栈叠加新特性或做兼容妥协。

本文件供 Agent 在 `<5s` 内定位存量跨进程/跨内核链路与超巨型单文件边界。本文件的所有仓库相对路径由 `matebook14-native/tests/test_references.py` 自动校验存在性。

## 1. 存量遗留编译单元（Legacy Unity Build）与检索铁律

1. **遗留 `NVMTLDriver` 是单编译单元（已冻结，待原生 `MTLIOAccelDevice` 替代）**：
   - 唯一主入口是 [`intelxe-mtl/nullmoth/plugin/NVMTLDevice.m`](../../intelxe-mtl/nullmoth/plugin/NVMTLDevice.m)，末尾依次 `#import` 了 `NVMTLDevice_contract.m`、`NVMTLObjects.m`（其内部又 `#import "NVMTLEventSync.m"`）、`NVMTLSparse.m`、`NVMTLForward.m`、`NVMTLLibraryLoad.m`、`NVMTLTile.m`、`NVMTLGL.m`、`NVMTLGLVBlank.m`、`NVMTLFreeWakeup.m`、`NVMTLEmbedded.m`、`NVMTLMetal4.m` 及 `#include "nvmtl_vk.c"`。
   - **推论**：Tree-sitter（`codebase-memory`）对被包含的 `.m` 子文件会出现 `parse_partial` / `parse_unusable`。查 `.m` 符号、ivar（如 `_air`、`_wsCaptureWait`）或日志关键字时，**必须配合 `rg -n` 或根级 `compile_commands.json`（`./hacktion refs compdb --all --write`）**。
2. **七大核心巨型文件（占核心 C/ObjC/C++ 近 80%，严禁整文件盲翻）**：
   - [`intelxe-mtl/kernel/IntelXe/xe_core.cpp`](../../intelxe-mtl/kernel/IntelXe/xe_core.cpp)：GuC 固件加载、PPGTT/GGTT 页表绑定、TLB 失效、命令提交、GT 中断与 `gucPoll` 兜底。
   - [`intelxe-mtl/nullmoth/plugin/nvmtl_vk.c`](../../intelxe-mtl/nullmoth/plugin/nvmtl_vk.c)：Metal → Vulkan（Mesa ANV）命令录制、RenderPass 依赖、Pipeline Cache（`seed.nvpc`）、IOSurface 导入与显存预算。
   - [`intelxe-mtl/nullmoth/plugin/NVMTLObjects.m`](../../intelxe-mtl/nullmoth/plugin/NVMTLObjects.m)：`MTLBuffer`/`MTLTexture`/`MTLFunction`/`MTLLibrary`/`MTLRenderCommandEncoder`/`MTLComputeCommandEncoder` 主实现。
   - [`intelxe-mtl/kernel/IntelXeFB/IntelXeFB.cpp`](../../intelxe-mtl/kernel/IntelXeFB/IntelXeFB.cpp)：Display 14（Pipe A 120 Hz）、DPT/GGTT Tile4 直扫、10-bit 色彩寄存器、VBlank 中断退休、eDP 背光与 UMA 系统页分配。
   - [`intelxe-mtl/nullmoth/kexts/NVRM/accel/nvrm-accel.cpp`](../../intelxe-mtl/nullmoth/kexts/NVRM/accel/nvrm-accel.cpp)：`NMXAccel`（`IOGraphicsAccelerator2` 子类）、`NVVidMemory`、`surfvram=2` IOSurface 零拷贝池、`PresentSlot` 翻页事务与 KDK 虚表桥接。
   - [`intelxe-mtl/kernel/IntelXe/IntelXe.cpp`](../../intelxe-mtl/kernel/IntelXe/IntelXe.cpp)：PCI 生命周期、Forcewake 分域引用（GT/Media）、SLPC 频点与 `debug.intelxe.*` sysctl。
   - [`intelxe-mtl/nullmoth/plugin/NVMTLLibraryLoad.m`](../../intelxe-mtl/nullmoth/plugin/NVMTLLibraryLoad.m)：`.metallib` 索引、`NVMTLLazyAirs`、AIR → LLVM IR → Rust translator（`SPIR-V` + reflection JSON）及多级缓存。

## 2. 五条跨层核心数据流（按跳定位）

### A. 120 Hz 零拷贝合成、翻页与 VBlank 退休链
1. **生产者提交与抓屏分流**：[`intelxe-mtl/nullmoth/plugin/NVMTLEventSync.m`](../../intelxe-mtl/nullmoth/plugin/NVMTLEventSync.m)（`nvmtlSubmitWithEvents` → `nvmtl_fold_surface_out` / `nvmtl_ws_pin_stream`；分段探针见 [`intelxe-mtl/nullmoth/plugin/nvmtl_prodtime.h`](../../intelxe-mtl/nullmoth/plugin/nvmtl_prodtime.h)）。
2. **ANV Tile4 导入**：[`intelxe-mtl/mesa/apply.sh`](../../intelxe-mtl/mesa/apply.sh) 及 `intelxe-mtl/mesa/patches/`（`VK_EXT_image_drm_format_modifier` Tile4 + `surfvram=2` 共享 backing）。
3. **加速器事务排队与退休**：[`intelxe-mtl/nullmoth/kexts/NVRM/accel/nvrm-accel.cpp`](../../intelxe-mtl/nullmoth/kexts/NVRM/accel/nvrm-accel.cpp)（`nvAccelMarkDirty` → `PresentSlot` → `IOAcceleratorFamily2` 虚表 `+0x8b0 isTransactionComplete` / `+0x8e0 signalTransactionComplete`）。
4. **硬件扫描与 VBlank 完成**：[`intelxe-mtl/kernel/IntelXeFB/IntelXeFB.cpp`](../../intelxe-mtl/kernel/IntelXeFB/IntelXeFB.cpp)（内屏双缓冲交替 arm `SURFLIVE`，下一拍 VBlank 核验 `SURFLIVE == B` 后完成 `txnB`、退休旧 `txnA`）。
5. **端到端时间线对齐工具**：[`matebook14-native/tools/perf-suite/frame_timeline.py`](../../matebook14-native/tools/perf-suite/frame_timeline.py)、[`matebook14-native/tools/perf-suite/producer_breakdown.py`](../../matebook14-native/tools/perf-suite/producer_breakdown.py)。

### B. 着色器编译与只读种子缓存链
1. **库索引与函数获取**：[`intelxe-mtl/nullmoth/plugin/NVMTLLibraryLoad.m`](../../intelxe-mtl/nullmoth/plugin/NVMTLLibraryLoad.m)（`nvmtl_index_metallib_disk`）→ [`intelxe-mtl/nullmoth/plugin/NVMTLObjects.m`](../../intelxe-mtl/nullmoth/plugin/NVMTLObjects.m)（`newFunctionWithName:` / `nvmtlEntrySpirv:`）→ 静态采样器/嵌入式参数绑定 [`intelxe-mtl/nullmoth/plugin/NVMTLEmbedded.m`](../../intelxe-mtl/nullmoth/plugin/NVMTLEmbedded.m)。
2. **只读种子与本地缓存**：[`intelxe-mtl/nullmoth/plugin/nvmtl_seed_cache.h`](../../intelxe-mtl/nullmoth/plugin/nvmtl_seed_cache.h)（`/Library/GPUBundles/nvmtl/{spvcache,aircache}`）、[`intelxe-mtl/nullmoth/plugin/nvmtl_pipeline_cache.h`](../../intelxe-mtl/nullmoth/plugin/nvmtl_pipeline_cache.h)（`seed.nvpc`）、[`intelxe-mtl/nullmoth/plugin/nvmtl_spvcache_name.h`](../../intelxe-mtl/nullmoth/plugin/nvmtl_spvcache_name.h)（`gXlateTag` 整文件 SHA-256 + 模式后缀）。
3. **Rust AIR → SPIR-V 翻译器**：[`intelxe-mtl/nullmoth/translator/wrapper/Cargo.toml`](../../intelxe-mtl/nullmoth/translator/wrapper/Cargo.toml) → `libnvmtl_translate.dylib`。

### C. GPU 命令提交、显存 ABI 与 Fence 唤醒链
1. **用户态 → 内核 IOCTL**：[`intelxe-mtl/nullmoth/plugin/nvmtl_vk.c`](../../intelxe-mtl/nullmoth/plugin/nvmtl_vk.c)（RenderPass 屏障规划见 [`intelxe-mtl/nullmoth/plugin/nvmtl_rp_deps.h`](../../intelxe-mtl/nullmoth/plugin/nvmtl_rp_deps.h)）→ [`intelxe-mtl/kernel/IntelXe/IntelXeClient.cpp`](../../intelxe-mtl/kernel/IntelXe/IntelXeClient.cpp)（UAPI 定义见 [`intelxe-mtl/kernel/IntelXe/uapi/xe_drm.h`](../../intelxe-mtl/kernel/IntelXe/uapi/xe_drm.h)）。
2. **跨 Kext 显存与扫描契约**：[`intelxe-mtl/nullmoth/kexts/NVRM/nvrm_vram_abi.h`](../../intelxe-mtl/nullmoth/kexts/NVRM/nvrm_vram_abi.h)、[`intelxe-mtl/nullmoth/kexts/NVRM/accel/nvaccel_stubs.h`](../../intelxe-mtl/nullmoth/kexts/NVRM/accel/nvaccel_stubs.h)（`NVVidMemory::getPhysicalSegment` 虚表 `+0x158`、`getApertureMemoryDescriptor` `+0x208`）。

### D. 10-bit 色彩管线、eDP 面板与背光链
- **EDID / 链路 / 10-bpc 硬件寄存器**：[`intelxe-mtl/kernel/IntelXeFB/IntelXeEdid.cpp`](../../intelxe-mtl/kernel/IntelXeFB/IntelXeEdid.cpp)、[`intelxe-mtl/kernel/IntelXeFB/IntelXeLink.cpp`](../../intelxe-mtl/kernel/IntelXeFB/IntelXeLink.cpp)、[`intelxe-mtl/kernel/IntelXeFB/IntelXeBpc10.hpp`](../../intelxe-mtl/kernel/IntelXeFB/IntelXeBpc10.hpp)；离线色彩审计 [`matebook14-native/board/flmh-2024/display/edid_color_audit.py`](../../matebook14-native/board/flmh-2024/display/edid_color_audit.py)。

### E. 整机平台、ACPI、混合调度与功耗遥测链
- **源码 ACPI 与 OpenCore 组合器**：[`matebook14-native/board/flmh-2024/acpi/build_acpi.py`](../../matebook14-native/board/flmh-2024/acpi/build_acpi.py)、[`matebook14-native/board/flmh-2024/opencore/gen_efi_config.py`](../../matebook14-native/board/flmh-2024/opencore/gen_efi_config.py)。
- **HWP / C-State / VirtualSMC 传感器**：[`matebook14-native/drivers/FLMHPlatform/FLMHPlatform.cpp`](../../matebook14-native/drivers/FLMHPlatform/FLMHPlatform.cpp)（启动 20s `applyProfile`、EPP `48/128`、MSR `pc2–10`/`cc6–7`）、[`matebook14-native/drivers/FLMHPlatform/FLMHSmcSensors.cpp`](../../matebook14-native/drivers/FLMHPlatform/FLMHSmcSensors.cpp)（MCHBAR RAPL 毫瓦功耗、温度、双风扇）。

## 3. 高频单命令真值入口

| 目标 | 命令（仓库根目录） | 对应实现 |
|---|---|---|
| `<0.2s` 底层硬件真计数器与差分 | `./hacktion counters [--save / --diff]` | [`matebook14-native/tools/hacktion_lib/counters.py`](../../matebook14-native/tools/hacktion_lib/counters.py) |
| `<0.3s` 驱动 UUID 漂移与全栈状态 | `./hacktion status` | [`matebook14-native/tools/hacktion_lib/status.py`](../../matebook14-native/tools/hacktion_lib/status.py) |
| 生成全仓 Kext + Plugin `compile_commands.json` | `./hacktion refs compdb --all --write` | [`matebook14-native/tools/references.py`](../../matebook14-native/tools/references.py) |
| `<1s` 增量宿主单测 / 进程级零重启热注入 | `./hacktion test --changed` / `./hacktion run --plugin <bundle> -- <cmd>` | [`matebook14-native/tools/hacktion_lib/plugin_run.py`](../../matebook14-native/tools/hacktion_lib/plugin_run.py) |
