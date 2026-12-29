# MateBook 14 2024 整机开发约定

唯一目标为 HUAWEI MateBook 14 2024（`FLMH-XX-PCB`，Core Ultra 5 125H，Intel Xe-LPG `8086:7D55` UMA，内屏 `2880×1920 @ 120 Hz` 10-bit OLED），macOS Tahoe 26.7.3 `25G342`。

## 1. 技术路线与开发入口

**按 Apple Intel ICL 的系统契约分工，自研 Xe-LPG 硬件后端。薄内核负责保护与执行，编译和编码留在用户态。** 阶段、证据和退出条件统一维护在[整机原生化路线图](docs/native-macos-roadmap.md)。先核对当前分支、工作树和加载身份。旧 EFI、上游文档、历史阶段号和测试均不得恢复旧架构的兼容要求。

- [native-kext](native-kext/README.md) 管双 Kext 与 [XeMTLDriver](native-kext/XeMTLDriver/)。`XeGraphics` 直接继承 `IOGraphicsAccelerator2`，`IOMatchCategory = IOAccelerator`，使用标准 Family2 UserClient。内核掌管 PPGTT、驻留、DMA、权限隔离、GuC、IRQ、Fence、故障恢复和电源。`XeFramebuffer` 基于 `IOFramebuffer`，内置 AGDC，负责 DPT、VBlank、锁存、色彩和背光。禁止把样例、应用或 Shader 特例写进内核。
- [native-metal](native-metal/README.md) 管 AIR → NIR → Intel BRW → Xe-LPG ISA、缓存和通用编码。插件按本机 ICL 逐项对齐 `MTLIOAccelDevice`、队列、命令缓冲区、Buffer、Texture 的继承与覆写。M2B 先验证普通进程默认设备、计算和离屏渲染，再接管 WindowServer。仅在实机验证隔离、资源生命周期和异常恢复后冻结接口。
- [native-media](native-media/README.md) 并行验证 VideoToolbox 冷启动自动发现及 AppleGVA/AVD，按格式验证 VCS/VECS、HuC 与 IOSurface。禁止要求 Metal 预热、显式注册、注入或应用白名单。
- [native-platform](native-platform/README.md)、[native-input](native-input/README.md) 与 [matebook14-native](matebook14-native/README.md) 负责整机、电源、输入、源码 ACPI、板级服务与评测。保持板级源码仓零二进制入库。平台验证与图形并行。
- `intelxe-mtl/` 仅作日用旧栈对照和历史定位。冻结 Arc BMG、Vulkan/ANV、AIR → SPIR-V、NVRM/NMXAccel/NMXAGDC、FFmpeg 包装和兼容开关。禁止为它们开发功能、要求 BMG 零回归或引入 LinuxKPI/i915 运行时。逐项证明新路径独立覆盖全部消费者后清理旧依赖，保留可恢复的历史记录。

## 2. 证据来源和参考边界

1. **系统契约全表对账（严禁盲猜或撞错后单点打补丁）**：内核虚表与 C++ 布局先查本机 [25G342 KDK](file:///Library/Developer/KDKs/KDK_26.7.3_25G342.kdk)（`llvm-objdump`、`nm`、`otool`、`ghidra-cli`）；用户态私有类、协议（`MTL*SPI`）与方法签名必须用 `ipsw class-dump` / `ipsw dyld` 直接解析本机共享缓存 `/System/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h` 中的 `Metal`、`AppleIntelICLGraphicsMTLDriver`、`AppleGVA`、`VideoToolbox`，在编译期声明协议并由离线门禁自动全表对账，禁止使用 `+load` `class_addProtocol` 等运行时贴标签补丁。Apple IOGraphics、IOKitUser、XNU、IOHIDFamily 用于核对职责，私有 ABI 逐版本复核。
2. **硬件反汇编、仓内检索与文档纪律**：GPU 着色器 ISA 与硬件批命令通过 Mesa `brw` 反汇编及官方 `gen125.xml` 批解码器（`libintel_decoder`，仅编入宿主离线校验工具，不进上机驱动）精确核验；硬件规范查本地 `qmd` 与 Linux Xe 源码，ThinkBook 125H 对照同 PCI 设备的初始化与翻页。仓内检索与语义检查直接使用 `rg`、`ast-grep` 与基于 `compile_commands.json` 的真实 Clang 前端。模块 `README.md` 仅维护当前有效架构、ABI 真值与命令，禁止追加单次启动流水账或构建工具微基准。
3. 按[参考项目表](docs/native-macos-roadmap.md#可参考的开源实现)查阅源码。NativeXe 看插件和跨进程表面，PhxNativeMetal 看 UMA 和缓存，RX4Darwin 看桌面与 AVD，UniXNU 看 AIR 前端，Snapintosh 看完成通知。核对来源与许可，其他项目和机型的结果不得替代本机验收。

## 3. 整机验收与验证入口

- 统一使用 [`./hacktion`](hacktion)。验证先跑 `./hacktion counters`，同一启动用 `--save` / `--diff`，关注翻页逾期、色彩、回退、丢中断、深度驻留、PSR/FBC，另测无线实传。原生离线检查用 `./hacktion native --fast`，其他命令按[入口说明](README.md)选用。按离线、云端 CI、本机实测、同负载实体 Mac 对照分别报告，区分实验盘与日用桌面。
- **图形与显示**看跨进程 IOSurface 同一分配、GPU 同步、硬件直翻、真 10-bit、120 Hz 和零轮询回退。**计算与媒体**看 Metal、Core Image、MPS、Vision、VideoToolbox 在普通应用中的正确输出、首帧和稳态延迟。
- **调度**核对 P/E/LP-E 和 14 核 18 线程拓扑，保留 XNU 调度权，实测 QoS 落核、前台和音频尾延迟。**音频与输入**要求 CoreAudio 零过载与迟到、最小 LPSS I2C + PNP0C50 传输接入 Apple 原生多点触控，验证键盘、摄像头及传感器。
- **网络与存储**分测 Wi-Fi、蓝牙、NVMe、USB-C、雷电的吞吐、完整性和恢复。**电源与温控**分测接电与电池、静置与负载、真睡眠与唤醒。禁止降帧、降画质、禁用睡眠、静默软件回退或放宽系统安全换取通过。

## 4. 安全红线

1. 保护未提交工作和个人数据。未经机主明确授权，不对外发布、不回滚他人改动、不改引导或电源策略。`Snapdragon-Hackintosh/`、`efi-backup-*`、`mtl-scheduler-lab/`、`qos-study/` 严格只读，严禁写入或入库。
2. `/Library` 更新须先审校、离线验证与备份。高风险启动层改动先用独立 U 盘验证，重启由机主手动执行。
3. 严禁触碰 Windows EFI、破坏系统封印（SSV）、运行时写 NVRAM 或触发自动重启。

按需查阅[代码地图](docs/agents/CODE_MAP.md)、[构建与验证](docs/agents/WORKFLOW.md)、[协作与审校](docs/agents/ORCHESTRATION.md)。
