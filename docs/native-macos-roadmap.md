# MateBook 14 2024 整机 macOS 原生化路线图

2026-12-29 定案 · HUAWEI `FLMH-XX-PCB` · Core Ultra 5 125H · Xe-LPG `8086:7D55` UMA · 2880×1920 @ 120 Hz 10-bit OLED · macOS Tahoe 26.7.3 `25G342`

**采用 Apple Intel ICL 的系统契约，自研 Xe-LPG 硬件后端。薄内核、重用户态。** 日常应用通过 macOS 默认服务完成计算、显示、媒体和输入。驱动处理硬件差异，用户无需预热、注入、白名单或特定启动顺序。

本页统一维护架构、优先级和验收条件。[AGENTS.md](../AGENTS.md) 规定执行边界，[代码地图](agents/CODE_MAP.md) 定位实现。模块 README 记录具体构建和实验。旧阶段号、历史兼容矩阵及其他项目的验收结论均不能覆盖本页。每次推进时更新下表的提交、运行身份和证据，旧数据留在对应实验记录。

## 当前进度与下一步

**优先验证 M2B。** 在隔离环境先核对 `XeGraphics` 和 `XeMTLDriver` 的加载身份，逐项验证队列、计算、离屏渲染和 IOSurface。普通进程默认设备通过后再扩大桌面负载。媒体发现、平台拓扑、输入和电源并行验证。

| 证据范围 | 已有事实 | 仍须验证 |
| --- | --- | --- |
| 12 月 29 日的日用启动 | `ioreg` 为 `NMXAccel` 和 `NVMTLDriver`，Finder 映射旧插件与 `libvulkan_intel`。系统报告 12 核 16 线程、睡眠禁用 | 这次启动只能用于旧栈对照。不得将其 10-bit、翻页、故障或功耗计数归给新栈 |
| [XeTier3 冷启动](../native-kext/docs/TIER3_COLD_BOOT_25G342.md) | Boot #9 有桌面、双 GT GuC 与显示事务退休记录。Boot #13 探针握手后在首次 DMA 绑定时 panic | 分别核实显示交接、GPU 命令完成和桌面持续合成。`5609b812`、`9fe652e9` 属 Boot #14 修复候选，仍缺相应实机结论 |
| [M2A 内核](../native-kext/README.md) | `44185205` 已入 main，提供动态 PPGTT、分引擎队列与 `XeBatchExec` v1。每客户端最多 4096 个资源，32 个 GuC 槽中槽 0 留给显示 | 容量是离线设计上限。实际并发、跨进程隔离、错误回调和硬件恢复未签收 |
| [M2B 插件](../native-kext/XeMTLDriver/XeMTLDevice.m) | 仅构建单一 `MTLIOAccel*` 生产插件，编译期对齐 25G342 DSC `AppleIntelICLGraphicsMTLDriver` 12 类协议与必选方法，离线覆盖 7 组 `XeBatchExec` 及 `gen125.xml` 批解码。插件默认关闭 | [进程探针](../native-kext/tests/xe_metal_live_probe.m) 逐项记录显式启用结果。另用 `--default-device` 在无开关的新进程验证系统发现，核实 Family2 硬件完成、像素回读及无旧后端调用 |
| [媒体工厂](../native-media/avd_driver/factory.c)与[整机记录](../native-platform/docs/NATIVE_POWER_SCHED_25G342.md) | 普通 AVD 工厂仍无可用能力表。Boot #6 的原生双输入有 Tier 1 只读记录 | 媒体发现与硬件输出分测。输入须实测手势、松键、睡醒，其他启动单独核对 |

`./hacktion status --json` 的 `graphics_identity` 只标明本次启动观察到的组件。即使返回 `native_mapped`，仍须完成普通应用、GPU 和显示验收。

## 1. 系统分工

| 所有者 | 负责的契约 | 边界 |
| --- | --- | --- |
| Apple 系统服务 | Metal.framework、Core Animation、WindowServer、CoreDisplay、IOSurface、VideoToolbox、XNU、IOHIDFamily | 复用系统发现、权限、对象生命周期与调度。SDK/KDK 或框架版本变化时重新核实私有 ABI |
| [XeMTLDriver](../native-kext/XeMTLDriver/) | 按 ICL 对齐 `MTLIOAccelDevice`、`MTLIOAccelCommandQueue`、`MTLIOAccelCommandBuffer`、`MTLIOAccelBuffer`、`MTLIOAccelTexture`。核对初始化、建队列、提交、纹理导入和销毁的实际覆写 | 复用父类资源列表和完成协议，保留设备相关的布局、资源引用与命令编码。区分系统选择器和驱动内部命令 |
| [native-metal](../native-metal/README.md) | AIR Bitcode → NIR → Intel BRW → Xe-LPG ISA。用户态负责库、反射、特殊化、Pipeline、Render/Compute/Blit 编码和缓存 | 编译与渲染解耦。测冷编译、热命中、缓存失效和并发。保留所需 Mesa 编译组件，禁止 ANV、Vulkan、SPIR-V 或每进程冷启加载全量 LLVM |
| [XeGraphics](../native-kext/XeGraphics/) | 直接继承 `IOGraphicsAccelerator2`，`IOMatchCategory = IOAccelerator`。Family2 标准 UserClient 接收准备好的资源与批，内核持有 PPGTT、DMA、驻留、GuC、IRQ、Fence、复位及电源状态 | 用户态描述依赖，内核保证访问权限、隔离、完成顺序、错误传播与回收。禁止增加应用专用入口、样例调度或 Shader 白名单 |
| [XeFramebuffer](../native-kext/XeFramebuffer/) | `IOFramebuffer` 内置 AGDC，管理显示模式、DPT、VBlank、锁存、背光和色彩，与加速器共享 UMA 分配 | 只有满足格式、布局、权限和同步条件的表面可直翻。其他表面由系统合成，单独记录复制成本 |
| [native-media](../native-media/README.md) | VideoToolbox / AVFoundation → 系统选择的驱动 → VCS/VECS，按硬件需要使用 HuC，直接交换 IOSurface | 独立于 Metal 启动顺序。AppleGVA/AVD 是候选入口，系统选用和硬件执行都要取证 |

**内核接口尚未冻结。** [提交格式](../native-kext/XeMTLDriver/Segment.h)中的 `XeBatchExec` 仅用于驱动内部。当前路径检查范围和批末尾，依赖提交后用户态不再改写批内存。旧 `XeInlineMI` 快照探针通过不能证明通用批受保护。冻结前要验证在途命令完整性、任务隔离、资源授权与回收、超时复位、进程退出及睡醒恢复。未证明这些条件前只在隔离环境评估候选。

## 2. 执行顺序与旧实现退出

| 阶段 | 交付与通过条件 |
| --- | --- |
| 1 · M2A 内核基础 | 独立启动介质冷启，核对双 Kext UUID、GuC 与真实硬件提交。把任务、资源、完成戳和 IRQ 对上，验证多队列、失败回调和恢复。离线实现已合入，实机验收继续 |
| 2 · M2B 默认 Metal | `MTLCreateSystemDefaultDevice()` 返回目标设备。普通进程建队列，真实 metallib 执行向量加法和离屏三角形，逐元素和逐像素比对，异步完成或失败只回调一次。补齐采样、混合、深度、MSAA 和复制 |
| 3 · 桌面接管 | 两个进程共享表面后，由 WindowServer 默认合成。验证登录、注销、Finder、Dock、Liquid Glass、透明、模糊、阴影、内存压力及异常退出。Safari GPU 进程单列 |
| 4 · 显示与性能 | 内屏原生分辨率、120 Hz、10-bit、P3、HDR、HiDPI，验证 Tile4、DPT、硬件直翻和事件同步。连续可见动画核对实际锁存与扫描，目标零轮询回退、零迟到翻页。同步测 RC6、PSR2、FBC、DC5/6 与续航 |
| 5 · 媒体与计算 | 按硬件能力逐项测 H.264、HEVC、AV1 编码和解码。Core Image 滤镜、MPS 矩阵、Vision OCR、Core ML 推理、WebGL2、WebGPU、Final Cut Pro 记录输出、执行设备、首帧及稳态延迟 |
| 6 · 整机与升级 | 按下表在接电、电池、并发与睡醒场景验收。用独立介质验证冷启动、恢复、系统小版本升级和回退，保留实体 Mac 对照缺项 |

阶段号说明依赖关系。第 5 阶段的自动发现和第 6 阶段的整机适配从现在并行。主机可免重启做 ABI、编译、编码、模拟提交与离线预检。硬件结论以实际加载候选的启动会话为准，分开记录探针、普通应用和桌面，前一步失败就保留现场。

**退出规则。** `intelxe-mtl/` 的 BMG、IntelXe/IntelXeFB、NVRM/NMXAccel/NMXAGDC、NVMTLDriver、ANV、AIR → SPIR-V、FFmpeg 及旧开关仅作历史对照。禁止引入 LinuxKPI、i915/DRM 运行时或独立 Vulkan 兼容目标。逐项列出旧消费者和回退产物，切断旧依赖后重跑同组场景，确认无旧插件映射、旁路提交或静默代算，再清理对应依赖与补丁。黑屏、数据错误、看门狗、设备丢失或功耗明显退化时停止切换。不得降帧、降画质、禁睡或降低系统保护。

## 3. 全部子系统的迁移清单

| 子系统 | 应保留的系统职责与本机验收 |
| --- | --- |
| CPU、时间与 QoS | 按 125H 的 4P + 8E + 2 LP-E、14 核 18 线程核对固件、ACPI、APIC、CPUID 与在线状态。查明 16 线程的差异，不能据此认定缺哪两条。保留 XNU 与 XCPM，核实系统是否实际使用 HWP、CPPC。`dualq` 本身不能证明 P/E 落核。测前台、WindowServer、音频和后台并发时的落核、尾延迟、优先级反转、跨核及睡醒时钟单调性 |
| 电源、温控与平台 | [native-platform](../native-platform/README.md) 配合 [matebook14-native](../matebook14-native/README.md) 维护源码 ACPI、EC、SMC、电池、温度、风扇、背光和合盖事件。区分活跃与静置、锁屏与息屏、合盖与真睡眠。采集 PC3–PC10 驻留增量、S0ix、唤醒源、待机耗电和恢复首帧 |
| 输入 | [native-input](../native-input/README.md) 保留 `8086:7E78` 最小 LPSS I2C + `PNP0C50` 传输，将 `GXTP7863` 报告交给 IOHIDFamily 与 `AppleMultitouchTrackpadHIDEventDriver`。测多指、掌拒、拖动、惯性、触摸屏、键盘组合键、Fn、背光、松键及睡醒首键 |
| 音频、摄像头与传感器 | CoreAudio 双向通话、耳机切换、采样率变化和并发负载下零迟到与过载。验证 AVFoundation 权限、采集帧率、睡醒重开、环境光及自动亮度 |
| Wi-Fi、蓝牙 | 优先 IO80211Family、Skywalk 与系统蓝牙服务。分测双向吞吐、丢包、时延、漫游、重连、耳机共存、AirDrop、接力与睡醒恢复。链路协商速率单列 |
| 存储与外设 | 优先 IONVMeFamily 和 AppleUSBXHCI，测 NVMe 数据完整性、持续读写、空闲与恢复。逐端口测供电、方向、速率、热插拔、USB-C、DP Alt Mode、扩展坞和雷电隧道，缺设备或不支持单列 |
| 启动与信任 | 追溯每项 OpenCore、Lilu、ACPI 覆盖与系统消费者，逐项验证撤除影响。核对签名、默认沙盒、进程实际映射与拒绝日志。保留必要硬件适配 |

### 同一张 IOSurface 从写入到回收

1. 覆盖 BGRA、RGB10A2、LA08、NV12、P010 及支持的线性和 Tile4 布局。记录同一底层分配、各平面布局、任务权限、提交号与复制字节数。逐帧变更像素，验证生产者完成后消费者才能读取。
2. 分开标记 GPU 写完、合成、显示锁存和扫描结束。最后一次硬件访问及软件引用结束后才可复用。屏幕关闭期间的取消与完成不计可见翻页。分别验证跨进程零拷贝、直翻、像素正确和性能。
3. 测生产者退出、取消、超时、息屏和复位。每笔请求只有一个终态，旧通知不得释放新队列的资源。核对等待时间、带宽、功耗与内存是否持续增长。

### 媒体入口能覆盖哪些应用

- 按 [25G342 既有实测](../matebook14-native/docs/native-audit-20261227.md) 分开验证普通进程、编解码 XPC 和 WebKit GPU 进程。核对 AppleGVA 的 `IODVDBundleName`、`IOVARendererID`、AVD 能力表与工厂调用。单独检查 `/Library/Video/Plug-Ins` 的发现范围。XPC 权限不保证选用插件。
- [MediaExtension](https://developer.apple.com/documentation/MediaExtension/MEVideoDecoder) 的[专业应用主动注册](https://developer.apple.com/documentation/videotoolbox/vtregisterprofessionalvideoworkflowvideodecoders%28%29)与 Metal 预热仅作对照。默认组不显式加载。用 QuickTime、快速查看、Safari、AVFoundation 同步和异步导出分别记录发现、建会话、硬件完成、像素、码率、画质、拖动、并发与销毁。
- 在默认 WebKit 沙盒分别验证标准 `IOAccelerator` 消息过滤、`/Library/GPUBundles` 可执行映射及媒体目录访问。文件可读不保证可执行，普通应用成功不得外推到浏览器。平台限制保留为未通过项。

## 4. 参考与验证

### 可参考的开源实现

先核对本机 [25G342 KDK](file:///Library/Developer/KDKs/KDK_26.7.3_25G342.kdk) 中的 IOAcceleratorFamily2、AppleIntelICLGraphics、AppleIntelICLLPGraphicsFramebuffer，再对照系统 Metal.framework 与 AppleIntelICLGraphicsMTLDriver。下表用于查实现、设计实验。引用前记录版本，复用代码前逐文件核对来源、许可证、依赖和 AIR 版本。

| 参考项目 | 具体看什么 | 在本仓怎样使用 |
| --- | --- | --- |
| Apple [IOGraphics](https://github.com/apple-oss-distributions/IOGraphics/blob/main/IOGraphicsFamily/IOFramebuffer.cpp)、[IOKitUser](https://github.com/apple-oss-distributions/IOKitUser/blob/main/graphics.subproj/IOAccelSurfaceControl.c)、[Metal 同步示例](https://developer.apple.com/documentation/Metal/synchronizing-cpu-and-gpu-work) | `handleVBL`、电源通知、加速器发现、表面创建和异步完成 | 为显示锁存、跨进程共享和错误路径设计测试，私有 ABI 以匹配系统为准 |
| Apple [XNU](https://github.com/apple-oss-distributions/xnu/blob/main/osfmk/kern/sched_dualq.c)、[IOHIDFamily](https://github.com/apple-oss-distributions/IOHIDFamily/blob/main/IOHIDFamily/IOHIDDevice.cpp) | 绑定与共享运行队列、HID 描述符与带时间戳报告 | 核对调度与输入，避免自建调度钩子或手势识别器 |
| [NativeXe](https://github.com/kc0ver/NativeXe) · [对象声明](https://github.com/kc0ver/NativeXe/blob/de97a4c38366073ef66e02bbad8431fa2a22244d/native/metal/src/NXMetal.h) · [桌面记录](https://github.com/kc0ver/NativeXe/blob/main/docs/native/milestones.md#L195) | 同版 25G342 的设备发现、AIR 编译、跨进程表面引用和复制成本。作者报告 7D51 桌面约 27 分钟，同期仍有复制 | 首选用户态经验。其队列、缓冲和纹理使用 NSObject，提交依赖 i915-on-XNU。保留本仓 Family2 路径，独立测 7D55 |
| [PhxNativeMetal](https://github.com/lhdswl/mechrevo-wujie14-macos-tahoe/tree/main/native-metal) | 780M UMA 的并行编译、Pipeline 缓存、状态复用及系统图标回归 | 测启动耗时与内存压力。不移植 AMD ACO/PM4、特殊部署或进程内媒体注册 |
| [RX4Darwin](https://github.com/RX4Darwin/AMDRadeonRDNA4) · [AVD 接口](https://github.com/RX4Darwin/AMDRadeonRDNA4/blob/main/docs/avd-interface.md) | 加速器发布、WindowServer 选用、AppleGVA 能力表先于调度的检查 | 验证空能力表和真实工厂的差异。AMD 自有提交、Vulkan Video 和沙盒处理均不沿用 |
| [UniXNU NativeMetal](https://github.com/UniXNU/NativeMetal) · [Mesa](https://gitlab.freedesktop.org/mesa/mesa) | AIR → NIR 前端、命令规划与硬件后端分离，Intel 编译器及表面布局 | 用 BRW 生成 Xe 指令，复用编译组件，排除 Adreno IR3、PM4 与 ANV |
| [Snapintosh](https://github.com/Snapintosh/Snapintosh/blob/main/docs/ARCHITECTURE.md) · [SnapMetal](https://github.com/Snapintosh/SnapMetal) · [SnapAdreno](https://github.com/Snapintosh/SnapAdreno) | 设备和队列创建、硬件退休与完成通知、显示交接 | 对照事件时序。ARM 的 IOGPUFamily 与 x86 Family2 分开验证 |
| Linux Xe [GuC ADS](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/xe/xe_guc_ads.c) 与[页表](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/xe/xe_pt.c) | 寄存器保存列表、引擎上下文、页表更新顺序 | 核实 golden context 的内容与实际恢复，分配空间不证明恢复成功。仅取硬件语义 |
| [ThinkBook 14+ 125H](https://github.com/bayernliga123/xegfx-thinkbook14plus-mtl-125h)、[ArcMTL](https://github.com/longurara/ArcMTL)、[WTLIntelGfx](https://github.com/watchthelight-labs/WTLIntelGfx) | 同 PCI ID 的双 GT、固件、GOP/GGTT 交接、eDP 翻页与故障记录 | 只做硬件对照。不得照搬面板时序、停核、BIOS 设置或 Vulkan/ANV 栈 |

### 用连续的日常操作验收整机

- 触控板滚动网页并播放视频。用统一时基和事件 ID 串起 HID、应用、合成、GPU、锁存与扫描，分开报告首帧、稳态、尾延迟与未配对样本。动作到发光延迟用高速摄影复核。
- 锁屏、息屏、合盖过夜再开盖。从原进度续播，核对首张新画面、输入、音频、网络、USB 和存储，无需重开应用。连续多日交替接电、电池和内存压力，记录驻留、异常唤醒和退化条件。
- 每轮先跑 `./hacktion counters`，同一启动按窗口取差值。记录日期、系统、机型、供电、亮度、显示模式、负载、时长、提交与工作树差异、产物哈希、加载 UUID 和进程映射。保留失败轮次。离线、云端 CI、本机实测、同负载实体 Mac 对照分列，缺同条件对照时只报告本机结果。
- 升级前复核 Family2 虚表、Metal 私有选择器、签名和恢复能力。遵循[安全红线](../AGENTS.md#4-安全红线)，先审校、离线预检和备份，启动层先走独立 USB，由机主手动重启。

### 历史观测只作对照

[12 月 27 日审计](../matebook14-native/docs/native-audit-20261227.md)中的旧栈窗口彼此独立。曾有约 120 Hz 扫描但仅 97.7–98.6 次/秒翻页，LA08 像素正确仍有复制，400 个冷进程解码成功但直接硬编三次返回 `-12908`，WebGL2 清屏读回全零。息屏时的提交失败与看门狗报警没有确立重启根因。后续重测按实际加载身份记录，不把旧数值当成新栈指标。

相关记录见[验收方法](../matebook14-native/docs/reframe-native-experience.md)、[板级架构](../matebook14-native/docs/architecture.md)、[历史补丁](../matebook14-native/docs/debt-ledger.md)、[帧时间线](../matebook14-native/docs/frame-timeline.md)、[视频基线](../matebook14-native/docs/video-baseline.md)、[睡眠实验](../matebook14-native/drivers/integrations/sleep-lab/README.md)及[构建与验证](agents/WORKFLOW.md)。
