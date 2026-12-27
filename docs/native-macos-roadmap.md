# MateBook 14 2024 整机 macOS 原生化路线图

2026-12-27 · FLMH-XX-PCB · Core Ultra 5 125H · Intel Xe-LPG 8086:7D55 · macOS 26.7.3（25G342）

**目标是让普通应用、系统进程和外设都能沿 macOS 的标准路径工作。** 有现成系统服务就复用。缺少硬件支持时，在设备驱动里直接按 Apple 原生模型实现，让应用无需预热、注入、特殊启动顺序或专用配置。范围覆盖整机，包含启动、更新、故障恢复和长期待机。

**决策定调（2026-12-27 拍板）：彻底放弃旧架构向后兼容，全面启动纯原生重构。**
- 唯一目标硬件为本机 **HUAWEI MateBook 14 2024（Core Ultra 5 125H / Intel Xe-LPG `8086:7D55` UMA / `2880×1920 @ 120 Hz` OLED）**，不再背负 Arc BMG 独显、独立 Vulkan 应用、Mesa ANV、AIR→SPIR-V 转译器、`NVRM`/`NMXAccel`/`NMXAGDC` 桥接层或 `FFmpeg` 媒体包装的兼容性义务。
- 旧栈仅作为当前桌面运行态对照并**冻结新特性开发**（只修阻塞日用的 P0 崩溃/息屏）；所有新开发直接面向纯 Apple 原生终态，验收通过即整批删除旧实现，严禁为了“兼容旧代码”妥协新设计。

本文是正式重构路线图。当前旧栈整机验收未通过，缺同负载实体 Mac 对照。计划并行验证阶段 0 的系统接入与稳定性、GPU 资源生命周期，以及阶段 1.1 的独立进程原生 Metal 最小计算原型。下文的验收场景是设计要求，实测结果另行记录。

## 1. 怎样判断一层该不该留

**从用户操作定义验收目标，按 macOS 系统契约划分职责，让 Meteor Lake 的硬件特性决定底层实现。** 以合盖前正在播放的视频为例，开盖后用户应能从原位置继续播放，画面、声音和触控板都应正常，无需重开应用或重置设备。

**已确定的目标是让普通应用沿系统默认路径工作。** 优先复用系统的输入、调度、合成和媒体服务。驱动负责硬件差异，保证读写顺序、完成通知、错误传播和资源回收。

**首选设计仍需在 7D55 上验证。** 以 Apple Intel 的双 Kext、`IOGraphicsAccelerator2` 和 `MTLIOAccelDevice` 为设计基线。25G342 上观察到的类关系只说明 Apple 如何组织 ICL 驱动。还需验证 GuC 提交、UMA 一致性、显示锁存和故障恢复，不能凭类名或扩展数量判定原生体验达标。

| 处理方式 | 判断依据 | 退出条件 |
| --- | --- | --- |
| 替换 | 有明确的重复转译、额外复制、启动顺序依赖或错误的系统行为 | 新路径独立运行通过，能证明旧路径没有被调用，再删除旧实现及开关 |
| 收敛 | 系统已经提供上层服务，板级驱动、补丁或兼容层承担了部分相同工作 | 一次撤掉一个依赖，验证受影响的所有消费者。确有硬件差异就保留最小驱动并记录原因 |
| 保留 | 系统驱动已接管，或组件直接承担硬件所需功能 | 补齐真实应用、压力、睡眠恢复和升级回归，出现可复现缺口再改 |
| 待核实 | 只看到模块加载、设备枚举或仓内实现 | 先确认设备绑定、进程实际映射和调用证据，再决定改动 |

第三方代码、开源编译器和固件本身不构成缺陷。保留必要的 Intel 指令生成、内存布局和板级驱动。优先消除会改变系统语义、增加复制或掩盖失败的中间层。若平台缺少公开接口或硬件能力，列出限制和实测影响，不能把缺项算作通过。

## 2. 当前实机证据与 25G342 平台边界

以下为 12 月 27 日不同窗口的观察。启动会话、负载和进程可能不同，不能跨行计算性能变化。

| 场景 | 已观察到的结果 | 对迁移的约束 |
| --- | --- | --- |
| 息屏与亮屏 | 显示平面关闭 77 ms 后出现 CoreDisplay 提交失败，随后 WindowServer 看门狗报警。修复候选通过离线内核集合检查 | 核对加载的两个扩展 UUID，验证首张新画面、事务完成、旧表面回收。整机重启原因仍未确定 |
| 可见窗口拖动 | 三轮回调约 119.9 次/秒，扫描约 120 次/秒，实际翻页 97.7–98.6 次/秒 | 记录可见性、回调、呈现、锁存和扫描。分开统计首帧、稳态和无效窗口；重写用户态前先拆清 37%–73% 超期在录制、拷贝、GuC 执行与显示锁存间的占比 |
| 显示与功耗 | 一次计数器快照为 10 bpc、PSR/FBC 关闭、PC3–PC10 为零、GPU fallback 27 次，提交逾期 25,224/61,443 | 累计逾期率不能当作肉眼掉帧率。活跃窗口不能证明静置功耗或深度休眠能力 |
| 共享表面 | 同字节数的 RGBA 可共享，三种宽度的 LA08 走复制，像素仍匹配 | 像素正确与零拷贝分别取证。候选内核通过构建不足以证明已提速 |
| 视频 | 安装后 400 个新进程解码 14,000 帧全部匹配。直接创建 H.264 硬编会话仍有 3/3 返回 `-12908` | 分开验证进程冷启动、Metal 先启动、AVFoundation 异步导出和进程关闭 |
| 网页与计算 | WebGL2 曾创建上下文后丢失，绿色清屏回读全零。Core Image 七组对照最大通道差 2/255 | WebKit GPU 进程单独验收。Core Image 结果不能外推到 MPS、Vision 或所有沙盒应用 |
| 音频与网络 | 内置音频十分钟 51,680 个周期无迟到或过载。另一次并发负载下 Wi-Fi 发往有线端的 60 Mbps 流丢包 1.40% | 扩展到并发、设备切换和睡醒后的持续测试。链路协商速率与实传吞吐分别报告 |

### 25G342 系统契约实测边界（2026-12-27 核验本机系统与 KDK）

- **Apple 原生 Intel 图形同构模型**：本机 `AppleIntelICLGraphics.kext` 直接继承 `IOGraphicsAccelerator2`（`IOMatchCategory = IOAccelerator`），与内置 AGDC 的 `AppleIntelICLLPGraphicsFramebuffer.kext` 构成双 Kext 架构；用户态 `AppleIntelICLGraphicsMTLDriver.bundle` 以 `MTLIOAccelDevice` 为基类，通过 `IOAccelerator.framework` 标准 UserClient 与内核通信，并由 `MTLCompilerService.xpc` 隔离编译。
- **沙盒与 IOKit 硬边界**：`system.sb` 与 `com.apple.WebKit.GPUProcess.sb` 均只放行 `iokit-connection "IOAccelerator"`（后者启用了 `apply-message-filter`，限定标准 x86 external method 编号与 trap），**拒绝旁路 `IOService` 连接**。此外，`com.apple.WebKit.GPUProcess.sb` 仅对 `/Library/GPUBundles` 授予 `file-read*`，其 `file-map-executable` 白名单只含 `/System/Library/Extensions` 等受 SSV 保护的系统路径——这是非系统卷第三方 Metal 插件在 WebKit GPU 进程中面临的独立平台限制，必须如实建档，禁止破坏 SSV 或放宽沙盒绕过。
- **VideoToolbox 能否自动发现插件仍待验证。** 本机 `VTDecoderXPCService.xpc` 与 `VTEncoderXPCService.xpc` 均带 `com.apple.security.cs.disable-library-validation = true`。这项权限不能证明服务会搜索、选用或执行第三方编解码器。三种入口的适用范围见下表。
- **I2C 触控板原生边界**：本机触控板 `TPDX`（`GXTP7863`）挂在 Meteor Lake `pci8086,7e78` 下，声明标准 HID-over-I2C（`PNP0C50`）。系统 `/System/Library/Extensions` 中无 `PNP0C50` 驱动，且 `AppleIntelLpssI2C.kext` 的 `IOPCIMatch` 不覆盖 `0x7e78`。因此触控板需保留最小 LPSS I2C + `PNP0C50` 传输层，上层直接对接已激活的系统原生 `IOHIDFamily` 与 `AppleMultitouchTrackpadHIDEventDriver`。

### 媒体入口能覆盖哪些应用

| 入口 | 已知边界 | 仍需验证 |
| --- | --- | --- |
| `/Library/Video/Plug-Ins` 下的 `CMClassImplementations` 插件 | 本机 WebKit GPU 沙盒对视频插件目录仅放行 `/System/Library/Video/Plug-Ins` | 用最小工厂分别记录普通进程、解码 XPC 和编码 XPC 是否发现插件、是否调用工厂，以及调用发生在哪个进程 |
| `MediaExtension` 视频解码扩展 | [MEVideoDecoder](https://developer.apple.com/documentation/MediaExtension/MEVideoDecoder) 要求扩展具备专用授权与描述文件，客户端须主动调用 [VTRegisterProfessionalVideoWorkflowVideoDecoders()](https://developer.apple.com/documentation/videotoolbox/vtregisterprofessionalvideoworkflowvideodecoders%28%29)。Apple 不建议浏览器使用该接口 | 单列显式注册的专业应用结果，不外推至普通应用、Safari 或编码器。专业插件目录 `/Library/Video/Professional Video Workflow Plug-Ins/` 与上一行目录分开记录 |
| `AppleGVA` | 本机观察到 `IOAccelerator` 的 `IODVDBundleName` / `IOVARendererID` 加载路径，内建 Intel 代际只到 ICL 且不含 AV1 | 按编码格式核实 7D55 上的实际选择和硬件执行，单列不支持的格式 |

普通进程冷启动时不预热 Metal、不显式注册插件。将显式注册和 Metal 先启动分别作为对照。每种格式分开记录发现、工厂调用、会话创建、硬件执行、首帧正确性和销毁。最小工厂只能验证发现与调用。再用 QuickTime Player、访达快速查看和 Safari 播放同一素材，分别记录实际后端，无法确认时标为未知。

证据入口包括[日用体验审计](../matebook14-native/docs/native-audit-20261227.md)、[验收方法](../matebook14-native/docs/reframe-native-experience.md)、[板级架构与部署记录](../matebook14-native/docs/architecture.md)和[历史补丁清单](../matebook14-native/docs/debt-ledger.md)。审计记录与本路线图分别维护。

## 3. 全部子系统的迁移清单

### 图形、显示与媒体

| 子系统 | 现状与处理方式 | 目标与验收 |
| --- | --- | --- |
| Metal 用户态驱动 | **直接重写替换**。旧 `NVMTLDriver` 经 Vulkan/ANV 提交且另开旁路 `IntelXe` IOService（已冻结） | 保留 Metal.framework 入口，直接基于 `MTLIOAccelDevice` 与标准 `IOAccelerator` UserClient 生成 Intel Xe-LPG（12.70）原生命令。不兼容 Vulkan/ANV，独立进程完成计算、渲染和呈现 |
| 着色器 | **直接重写替换**。旧 AIR → SPIR-V → NIR 路径（已冻结） | 直接实现 AIR Bitcode → NIR → Intel Xe-LPG 指令（轻量化前端，禁止在每个沙盒进程冷启加载全量 `libLLVM`），编译与渲染解耦并做共享二进制缓存。覆盖资源绑定、精度、特殊化、原子操作与缓存失效，比较冷编译和热命中 |
| GPU 内核与同步 | **重构为双 Kext 同构**。旧 `IntelXe`、`NMXAccel`（`NVRM` 桥）、`IntelXeFB` 与 `NMXAGDC` 四分五裂 | 彻底淘汰 `NVRM`/`NMXAccel`/`NMXAGDC` 桥接：由直接继承 `IOGraphicsAccelerator2`（`IOMatchCategory = IOAccelerator`）的加速内核单一权威拥有 GuC、PPGTT、UMA 内存与同步，由内置 AGDC 的显示内核共享同一底层存储与翻页事务。跨队列依赖、取消、超时、进程退出、息屏及设备恢复均须正确 |
| IOSurface | **直接重写替换**。旧路径部分格式有整面复制 | 由 `IOGraphicsAccelerator2` 统一管理 UMA 物理页，同一分配跨进程共享。核对底层对象、复制字节数、读写顺序与像素，覆盖 LA08、BGRA、10 位、NV12/P010、线性和 Tile4 |
| 显示与合成 | **重构收敛**。旧 `IntelXeFB`、`NMXAGDC` 和 `NMXAccel` 三层拼接 | 保留 WindowServer 和 CoreDisplay，将 AGDC 直接并入显示内核并移除 `NMXAccel` 夹层。可见连续动画按硬件翻页验收，覆盖 HiDPI、色彩、锁屏、亮灭屏、外接显示与热插拔 |
| WebKit 与浏览器 | **替换**旁路路径，**核实**沙盒平台限制 | 消除旁路 `IOService` 连接以对齐 `IOAccelerator` 白名单；如实验证默认沙盒下 `/Library/GPUBundles` 的映射限制、实际绘制、读回、滚动和恢复 WebGL2，不破坏 SSV 或关闭沙盒 |
| Core Image、MPS、Vision、Core ML | **保留**系统框架，**待核实**算子覆盖 | 用滤镜、矩阵、OCR、图像推理验证正确性和执行设备。单独报告预期 CPU 执行与意外回退 |
| VideoToolbox | **直接重写替换**。旧编解码库依赖 `libavcodec`/`libavutil` 与 Vulkan，且须先初始化 Metal（已冻结） | 先实测 `/Library/Video/Plug-Ins`、`MediaExtension` 与 `AppleGVA` 自动发现边界，再直接驱动 Intel VCS/VECS 媒体引擎零拷贝读写 `IOSurface`。不兼容旧 FFmpeg/Vulkan 路径，逐编码格式核验码率、画质、延迟、色彩、并发与销毁 |
| AVFoundation、AVPlayer | **保留**系统入口 | 普通应用无需先建 Metal 设备。同步和异步导出均需完成，播放、拖动进度条、切换视频、退出均无长停顿 |

### CPU、电源、散热与板级服务

| 子系统 | 现状与处理方式 | 目标与验收 |
| --- | --- | --- |
| 混合核调度 | **收敛**。IntelHybridCores、CPUFriend、FLMHPlatform 和 X86PlatformPlugin 已加载 | 核实 P/E/LP-E 拓扑与在线线程，分别测前台、后台、音频实时线程及优先级反转。保留 XNU 调度职责，逐项评估干预 |
| 时间基准 | **待核实**。CpuTscSync 已加载 | 核验跨核迁移、长时漂移和睡醒后单调性。证实不依赖校正后才退出 |
| 电源与温控 | **收敛**。平台策略、显示待机与设备功耗相互影响 | 区分电池和接电。记录静置及负载下的功耗、温度、风扇、PC 状态和唤醒源。按硬件能力验证 PSR、FBC、显示低功耗 |
| 睡眠与唤醒 | **待核实**。S0ixStandby 已加载，快照中系统睡眠禁用 | 分别验证息屏、锁屏、合盖、系统睡眠和唤醒。检查耗电、首帧、音频、无线、USB 与存储恢复，不能用保持唤醒替代 |
| SMC、传感器、电池 | **收敛**。VirtualSMC、SMCBatteryManager、FLMHPlatform 提供板级数据 | 统一读数来源，保留必要的 SMC 接口。测充放电、温度变化、过期数据和读取成本，避免重复轮询 |
| ACPI、EC、背光 | **保留**已有 AppleACPIEC 与 AppleBacklightDisplay 接入，**收敛**板级覆盖 | 核对 BIOS 表版本、设备枚举、亮度写入、合盖和电池事件。保留有实测依据的硬件差异 |

### 音频、输入、摄像头与传感器

| 子系统 | 现状与处理方式 | 目标与验收 |
| --- | --- | --- |
| 输出与麦克风 | **待核实**。SimpleHDA 已加载，系统识别内置输入输出 | 保留 CoreAudio 服务。验证耳机切换、音量、静音、采样率、双向通话、长时并发与睡醒。按实际缺口决定是否更换设备驱动 |
| 触控板与触摸屏 | **收敛**。系统无 `PNP0C50` 原生驱动且 `AppleIntelLpssI2C` 不匹配 `0x7e78`，当前 Voodoo 栈与已激活的 `AppleMultitouchTrackpadHIDEventDriver` 共存 | 保留最小 LPSS I2C + `PNP0C50` 传输层并清理冗余/冲突设备，上层直连系统 `IOHIDFamily` 与 `AppleMultitouchTrackpadHIDEventDriver`。测多指、掌拒、拖动、滚动惯性、报告间隔与唤醒，触摸屏单列 |
| 键盘与快捷键 | **收敛**。PS/2 控制器及键盘驱动已加载 | 保留必要的物理总线支持，对接系统 HID。测组合键、Fn、媒体键、背光、长按及睡醒后首键 |
| 摄像头与环境光 | **待核实**。系统枚举出 FHD Camera | 验证 AVFoundation 采集、权限、通话、帧率及睡醒重开。独立核实环境光传感器与自动亮度，缺硬件就明确记载 |

### 无线、存储、外设与启动

| 子系统 | 现状与处理方式 | 目标与验收 |
| --- | --- | --- |
| Wi-Fi | **收敛**。AirportItlwm 与 IO80211Family 已加载 | 保留系统网络设置和连接管理。验证双向实传、时延、漫游、断线重连、并发丢包及睡醒恢复 |
| 蓝牙与连续互通 | **收敛**。IntelBluetoothFirmware、IntelBTPatcher、BlueToolFixup 已加载 | 区分必要的固件上传和可退出的兼容修正。分别验证配对、低功耗设备、耳机、Wi-Fi 共存、AirDrop 和接力 |
| NVMe | **收敛**。IONVMeFamily 与 NVMeFix 已加载 | 核实控制器与电源状态。用临时测试文件验证完整性、持续读写、空闲功耗、睡醒和超时恢复 |
| USB | **保留** AppleUSBXHCI，**待核实**端口映射 | 逐端口验证速率、方向、供电、热插拔、键鼠唤醒及集线器恢复 |
| USB-C、外接显示与雷电 | **待核实**控制器、固件及外设能力 | 分开测充电、USB 数据、DP Alt Mode、扩展坞和雷电隧道。无设备或硬件不支持时明确标记 |
| 启动与系统兼容 | **收敛**。OpenCore、Lilu、RestrictEvents 和板级配置承担兼容工作 | 建立每项改动与消费者映射。独立启动介质逐项撤除验证，覆盖冷启动、恢复、升级和回滚 |
| 驱动信任与加载 | **待核实**。AMFIPass 已加载，系统进程和新进程可能使用不同版本 | 以系统支持的签名、加载和沙盒行为为目标。核对实际映射及拒绝日志。平台限制未解决时保留缺口，禁止降低保护来换取通过 |

## 4. 原生 Metal 先验证什么

现有路线源于 Intel B580 驱动。上游提交 `3001ccd` 已包含 AIR 转译器和 ANV。2026-12-21 的 `8ab9572` 适配 Meteor Lake 统一内存，12 月 23 日由 `2e57ee6` 合入整机仓库。没有找到当时系统比较所有原生后端的决策记录。

最小计算原型验证编译与提交能力。同期核实普通进程和默认沙盒能否加载插件、打开标准 `IOAccelerator` 连接并完成一次请求。分别记录结果，避免计算已经跑通才发现目标进程无法接入。首选设计的目标数据流如下。

```text
应用 / WindowServer → Metal.framework → Intel 原生 Metal 用户态驱动 (MTLIOAccelDevice)
  着色器     AIR Bitcode → NIR → Mesa Intel 编译器 (解耦/共享缓存) → Intel Xe-LPG 指令
  命令       Metal 编码器 → Intel Batch Buffer → 标准 IOAccelerator UserClient → IntelXeGraphics (IOGraphicsAccelerator2)
  共享显示   IOSurface → 同一 UMA 物理页 (Tile4/LA08/10-bit) → IntelXeGraphicsFramebuffer (含 AGDC) → 面板
```

1. **先做最小计算任务。** 在独立进程从真实 metallib 取出 AIR，编译并执行向量加法。逐元素对照 CPU，记录编译时间、提交、完成和释放。证明未调用 Vulkan 且没有软件代算。
2. **再做离屏渲染与桌面最小特性矩阵。** 覆盖纹理采样、混合、深度、抗锯齿和复制；同时采集真实 WindowServer、Core Image 与 WebKit 的特征清单（Argument Buffers、ICB、Function Constants、Tile/Imageblock、Subgroup、Swizzle 与 10-bit/Planar YUV），以独立参考像素判定正确性。预先规定各格式的误差范围。
3. **打通跨进程呈现与标准 `IOAccelerator` 通道。** 生产者写入、消费者读取、显示锁存、最后引用释放分别留证；核对用户态提交符合沙盒 `IOAccelerator` selector 白名单，主动覆盖写入冲突、取消、进程异常退出和队列恢复。
4. **最后接入系统桌面并退场旧栈。** 先验证普通应用和沙盒进程，再验证 WindowServer。对比冷启动、稳态帧间隔、功耗和长时稳定性。**全栈仅针对 7D55（Xe-LPG 12.70 UMA、PAT 一致性、Tile4）按最简原生模型实现，不再承担 BMG 独显或独立 Vulkan 应用的兼容义务。**

直接编译与直接提交是两个独立里程碑。移除 SPIR-V 不能证明已移除 Vulkan。只有切断旧后端依赖后仍能跑完同一组场景，才能标记 Metal 独立运行。原生重构期间，**完全冻结旧 ANV/SPIR-V/`NMXAccel`/FFmpeg 路径的新特性开发**（仅允许修阻断当前日用的 P0 崩溃或息屏），新栈切入验收通过后整批删除旧代码及旧补丁队列。

### 同一张 IOSurface 从写入到回收

先用一张跨进程共享的表面说明各方在什么时候可以读、写、复用和释放。图形、显示与媒体都按同一套规则验证。

1. **验证写入对消费者可见。** 记录底层分配、写入者和提交序号。生产者完成写入并满足缓存一致性要求后，消费者才能读取。用每帧不同的像素内容检测旧帧、撕裂和覆盖。
2. **确认旧表面何时可复用。** 分别记录 GPU 写完、显示锁存、扫描输出不再引用旧表面的时刻。息屏期间完成或取消的事务单列，不能计作可见翻页。所有硬件访问结束且软件引用释放后才能回收存储。
3. **验证异常退出和恢复。** 让生产者在提交后退出，或在等待显示期间取消请求、关闭屏幕。逐笔核对请求只有一个终态，等待者能得到完成或错误，旧队列的迟到通知不会释放新队列仍在使用的资源。

**零拷贝与交互性能分别验收。** 同一分配、复制字节数和像素结果用来判断共享是否正确。再按同一负载比较 CPU 阻塞、GPU 等待、内存带宽、帧延迟和能耗。若复制减少而等待增加，先定位同步开销，不能据此宣称提速。

### 可参考的开源实现

| 项目 | 适合研究的部分 | 移植边界 |
| --- | --- | --- |
| [UniXNU/NativeMetal](https://github.com/UniXNU/NativeMetal/tree/24d15979c) | AIR 前端、命令规划和后端分离 | Adreno IR3 与 PM4 需要换成 Intel 对应实现 |
| [NVDriver](https://github.com/lzhoang2801/NVDriver) | macOS 插件与 Mesa 编译组件的边界 | NVIDIA 硬件、布局和提交接口不同 |
| [AMDRadeonRDNA4](https://github.com/RX4Darwin/AMDRadeonRDNA4/tree/62999654a) | 自研 Metal 插件与桌面合成接入 | AMD 指令集和显示引擎不同 |
| [Chlorophyll](https://github.com/ry-diffusion/Chlorophyll) | AIR → NIR 前端及 Gallium 接入的历史实现 | 面向 Adreno，仓库已有归档说明 |
| [Mesa](https://gitlab.freedesktop.org/mesa/mesa) | Intel 编译器、指令定义、表面布局与一致性测试 | 固定版本，识别依赖及上游接口变化 |

以上是设计参考。复用前逐文件核对来源、许可证、构建依赖、支持的 AIR 版本和真实工作负载。其他 GPU 的结果不能代替 7D55 实测。

## 5. 执行顺序与旧实现退出

| 阶段 | 交付内容 | 进入下一步的依据 |
| --- | --- | --- |
| 0 · 稳定、取证与边界核实 | 息屏恢复、真实加载版本、可见窗口有效样本、120 Hz 超期四段归因、VideoToolbox `/Library/Video/Plug-Ins` 与 `MediaExtension` 最小 stub 发现验证 | 失败可复现，候选与运行版本可区分，整机有可恢复基线，重负载掉帧归因和媒体发现硬边界已定论 |
| 1 · 图形 | 原生计算、渲染、共享、标准 `IOAccelerator` 同步、双 Kext 架构收敛与桌面呈现 | 独立后端通过功能、桌面最小特性矩阵、帧节奏与资源生存期验证，旧 ANV 路径可退出 |
| 2 · 媒体与计算 | VideoToolbox 原生自动发现与 VCS/VECS 零拷贝直驱，覆盖 WebKit、MPS、Vision、Core ML | 新进程和真实应用均通过，不依赖先初始化 Metal 或特定启动顺序，移除 FFmpeg/Vulkan 媒体依赖 |
| 3 · 平台 | 调度、时间、电源、温控、睡眠 | 接电和电池分别测量，完成多轮真实睡醒及并发负载 |
| 4 · 人机交互 | 输入、音频、摄像头及传感器 | 设备切换、长时使用和睡醒后无功能退化 |
| 5 · 连接与存储 | 无线、蓝牙、NVMe、USB-C 和扩展坞 | 并发传输和完整性检查通过，注明尚缺的外设 |
| 6 · 启动与清理 | 移除已证实冗余的补丁、旧后端和构建依赖 | 独立介质冷启动与恢复验证完成，原消费者均已迁移 |

各阶段可以独立验证。每项迁移都要有明确的旧路径退出条件，避免将双实现长期留在生产环境。发生数据不一致、黑屏、看门狗、设备丢失或功耗明显退化时，停止切换并保留现场。不得靠降刷新率、降画质、禁用休眠或静默软件回退通过验收。

### 用连续的日常操作验收整机

以触控板滚动为例，从真实手势开始，沿 HID 输入、应用处理、Core Animation 合成、GPU 执行、显示锁存追到屏幕变化。用同一时基和可核对的事件、帧与提交标识关联各段。无法配对时只报告分段耗时，不把时间相近的事件拼成一帧。需要验证手指动作到面板实际发光的延迟时，用外部高速拍摄补足软件观测的两端。

| 场景 | 观察重点 | 需要保留的失败证据 |
| --- | --- | --- |
| 滚动长网页，同时播放视频 | 首次响应、惯性滚动、停止后的最后一帧、音画同步 | 分开报告首帧与稳态延迟分布，保留最慢帧和未配对样本。120 Hz 回调不能代替可见内容更新 |
| 多轮锁屏、息屏、合盖过夜再开盖 | 区分显示关闭与系统睡眠，检查首张新画面、首个输入、音频、网络和外设恢复 | 记录实际电源状态、待机耗电、黑屏或旧帧、需重开应用或重连设备的次数 |
| 连续数天使用，交替接电、用电池并经历内存压力 | 重复打开与关闭相同工作负载，比较每轮静置后的驻留内存、未释放表面、功耗和风扇 | 留存随时间持续增长的资源、异常唤醒及首次出现退化的操作顺序，区分可回收缓存与未释放引用 |
| 应用异常退出或 GPU 队列故障 | 在隔离环境验证其他应用能否继续响应、桌面能否保留、失败应用能否重新提交 | 记录受影响进程、错误返回、回收时间与 WindowServer 是否重启。重新登录后恢复仍算会话中断 |
| macOS 小版本升级 | 同一组应用在升级前后重复冷启动、滚动、播放与睡醒 | 分开记录接口检查、实际加载和行为差异。能启动桌面只证明启动路径可用 |

比较前固定素材、显示模式、亮度、供电、后台负载和测量起止点。先记录同版本实体 MacBook Pro 的机型、重复次数和波动范围，再为各场景约定可接受的差异。缺少实体机数据时只报告本机结果与同机回归。

### 每次验收应留存的记录

- **环境**：日期、机型、系统构建号、供电、显示模式、启动会话、负载与测试时长。
- **身份**：源码提交、工作树差异、产物哈希、加载的 kext UUID 和进程映射。磁盘更新和运行中切换分别记录。
- **证据**：先用 `./hacktion counters` 记录起点，再记录同一启动内的结束值。保存原始输出、失败轮次、无效窗口及失效原因。跨重启重新建立基线。
- **对照**：同机旧版与候选交错运行。离线、云端、本机实测、物理 Mac 对照分别出结论；将探针打包为标准化只读采集包与固定 JSON schema，以便一次性在同版本实体 Mac 上留档基线。缺少物理 Mac 对照时不宣称白果对等。
- **升级与合规**：引入 Mesa 编译器或其他开源参考前逐文件核对许可证与仓内 `LICENSE` 兼容性。每次 macOS 小版本升级前先跑 ABI 冒烟校验（`IOAcceleratorFamily2` 虚表偏移、`MTLDeviceSPI` 私有选择器与独立 USB 引导验证）。
- **退出**：列出旧实现使用者、撤除后的验证结果、保留原因和回退产物。日用系统变更需独立审校与备份，启动层先走独立 USB，手动重启由机主执行。保护 Windows EFI、系统封印和现有工作现场。

相关流程见[代码地图](agents/CODE_MAP.md)、[构建与验证](agents/WORKFLOW.md)、[帧时间线](../matebook14-native/docs/frame-timeline.md)、[视频基线](../matebook14-native/docs/video-baseline.md)和[睡眠实验](../matebook14-native/drivers/integrations/sleep-lab/README.md)。
