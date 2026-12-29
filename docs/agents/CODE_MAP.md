# 全仓跨层契约与大文件速查地图 (`CODE_MAP`)

## 7D55 原生开发入口

架构、阶段、参考项目与验收边界统一见[整机原生化路线图](../native-macos-roadmap.md)。下表按问题定位代码。入口存在只说明有对应实现或原型，实机进度查同一启动会话的证据。

| 问题 | 从哪里查 | 核对什么 |
|---|---|---|
| 系统能否发现设备、创建队列 | [XeMTLDevice.m](../../native-kext/XeMTLDriver/XeMTLDevice.m) → [XeGraphics.cpp](../../native-kext/XeGraphics/XeGraphics.cpp) | `MTLIOAccelDevice` 对象与 Family2 客户端的创建、失败返回和销毁 |
| 着色器与命令生成 | [AIR 解析](../../native-metal/air/air_bc.c) → [原生编译与编码](../../native-metal/README.md) → [Segment.h](../../native-kext/XeMTLDriver/Segment.h) | AIR → NIR → Intel BRW → Xe-LPG ISA。批指令、布局和依赖由用户态生成 |
| 提交、错误与回收 | [XeBatchExec](../../native-kext/README.md) → [Lifecycle.cpp](../../native-kext/XeGraphics/core/Lifecycle.cpp) → [Contexts.cpp](../../native-kext/XeGraphics/core/Contexts.cpp) | 按任务跟踪资源归属、PPGTT、GuC 队列、IRQ 完成与超时。离线批回放不证明隔离和 GPU 执行 |
| 共享表面和显示 | [Transaction.cpp](../../native-kext/XeFramebuffer/core/Transaction.cpp) 与 [DptPool.hpp](../../native-kext/XeFramebuffer/core/DptPool.hpp) | 分别确认生产者完成、跨进程授权、显示锁存、VBlank 退休和旧表面回收 |
| 视频 | [媒体入口](../../native-media/README.md) 与 [AVD 工厂](../../native-media/avd_driver/factory.c) | 普通进程冷启动，分别确认系统选用、引擎完成和输出内容 |
| 输入与平台 | [I2C 控制器](../../native-input/hw/MeteorLake.hpp)、[平台验收](../../native-platform/README.md)、[电源与调度](../../native-platform/docs/NATIVE_POWER_SCHED_25G342.md) | 区分设备枚举、实际事件、线程落核和睡醒复测。板级 ACPI 和评测工具见下文 E |

命令与验证层级见[研发工作流](WORKFLOW.md)。第 2 节 A–D 的 `intelxe-mtl/` 调用链仅供解读旧日志和对照旧桌面，不向其中回填原生功能。

## 1. 存量遗留编译单元（Legacy Unity Build）与检索铁律

1. **遗留 `NVMTLDriver` 是单编译单元（已冻结，待原生 `MTLIOAccelDevice` 替代）**：
   - 唯一主入口是 [`intelxe-mtl/nullmoth/plugin/NVMTLDevice.m`](../../intelxe-mtl/nullmoth/plugin/NVMTLDevice.m)，末尾依次 `#import` 了 `NVMTLDevice_contract.m`、`NVMTLObjects.m`（其内部又 `#import "NVMTLEventSync.m"`）、`NVMTLSparse.m`、`NVMTLForward.m`、`NVMTLLibraryLoad.m`、`NVMTLTile.m`、`NVMTLGL.m`、`NVMTLGLVBlank.m`、`NVMTLFreeWakeup.m`、`NVMTLEmbedded.m`、`NVMTLMetal4.m` 及 `#include "nvmtl_vk.c"`。
   - 对照历史实现或 `.inc` 单编译单元时，子文件在主编译单元内展开。直接用 `rg` / `ast-grep` 定位 `#import` / `#include`、ivar 或符号，并通过 `compile_commands.json` 由真实 Clang 前端核对类型与调用关系。
2. **旧栈七个大文件，按符号定位**
   - [`intelxe-mtl/kernel/IntelXe/xe_core.cpp`](../../intelxe-mtl/kernel/IntelXe/xe_core.cpp)：GuC 固件加载、PPGTT/GGTT 页表绑定、TLB 失效、命令提交、GT 中断与 `gucPoll` 兜底。
   - [`intelxe-mtl/nullmoth/plugin/nvmtl_vk.c`](../../intelxe-mtl/nullmoth/plugin/nvmtl_vk.c)：Metal → Vulkan（Mesa ANV）命令录制、RenderPass 依赖、Pipeline Cache（`seed.nvpc`）、IOSurface 导入与显存预算。
   - [`intelxe-mtl/nullmoth/plugin/NVMTLObjects.m`](../../intelxe-mtl/nullmoth/plugin/NVMTLObjects.m)：`MTLBuffer`/`MTLTexture`/`MTLFunction`/`MTLLibrary`/`MTLRenderCommandEncoder`/`MTLComputeCommandEncoder` 主实现。
   - [`intelxe-mtl/kernel/IntelXeFB/IntelXeFB.cpp`](../../intelxe-mtl/kernel/IntelXeFB/IntelXeFB.cpp)：Display 14（Pipe A 120 Hz）、DPT/GGTT Tile4 直扫、10-bit 色彩寄存器、VBlank 中断退休、eDP 背光与 UMA 系统页分配。
   - [`intelxe-mtl/nullmoth/kexts/NVRM/accel/nvrm-accel.cpp`](../../intelxe-mtl/nullmoth/kexts/NVRM/accel/nvrm-accel.cpp)：`NMXAccel`（`IOGraphicsAccelerator2` 子类）、`NVVidMemory`、`surfvram=2` IOSurface 零拷贝池、`PresentSlot` 翻页事务与 KDK 虚表桥接。
   - [`intelxe-mtl/kernel/IntelXe/IntelXe.cpp`](../../intelxe-mtl/kernel/IntelXe/IntelXe.cpp)：PCI 生命周期、Forcewake 分域引用（GT/Media）、SLPC 频点与 `debug.intelxe.*` sysctl。
   - [`intelxe-mtl/nullmoth/plugin/NVMTLLibraryLoad.m`](../../intelxe-mtl/nullmoth/plugin/NVMTLLibraryLoad.m)：`.metallib` 索引、`NVMTLLazyAirs`、AIR → LLVM IR → Rust translator（`SPIR-V` + reflection JSON）及多级缓存。

## 2. 旧桌面数据流与板级工具索引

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

## 3. 运行态与工具来源

- [`./hacktion counters`](../../matebook14-native/tools/hacktion_lib/counters.py) 与 [`./hacktion status`](../../matebook14-native/tools/hacktion_lib/status.py) 描述当前启动会话。对照候选包 UUID 和进程映射，旧桌面计数器单独归档。
- [`./hacktion refs`](../../matebook14-native/tools/references.py) 定位 SDK、KDK 和编译数据库。原生离线检查从 `./hacktion native --help` 选择。
- [旧插件运行器](../../matebook14-native/tools/hacktion_lib/plugin_run.py) 通过注入 `NVMTLDriver` 做历史对照，不能验收系统默认 Metal 插件。
