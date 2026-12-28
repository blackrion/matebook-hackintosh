<!-- SPDX-License-Identifier: MIT -->
# XeTier3 冷启审计 · MateBook 14 2024 · 7D55 · Tahoe 25G342

## Boot #3 真机记录

交接的黑匣子启动 UUID 为 `80ADDB3B-341F-4CBE-B6A1-DBC55CA3A50A`。
五个原生 Kext 已加载。XeFramebuffer 在 2880×1920、120 Hz 亮屏进入桌面，
`step=9, failure=0, gop_reject_reason=0`，读取两块 EDO142 EDID。
XeGraphics 通过 PCI、GOP 和显示握手，`pci_command=7, pci_pmcsr=8`，
`GMD_ID=0x0311c004`，停在 `step=4, failure=4, ggtt_ok=0`。
显示端 `graphics_bound=0, vbl_enabled=0, brightness_1024=0xffffffff`。

旧版没有记录候选窗口的 PTE 分布。两处全零检查与集成 GSM 的冷启特性冲突，
可在宿主复现拒载。本轮没有 Boot #3 的 GSM 转储，不能确定当次属于哪种分布。
驱动未完成启动足以解释绑定和 VBlank 缺失。鼠标、合成帧时间和 CPU 占用仍需实测。

## Boot #4 现场边界和修复依据

交接记录显示，456512e0 在 08:50:57 启动 logd，08:51:00 启动 logd_helper，
08:51:01 后无后续写盘，未见 tier3-diag 目录、syslogd、displaypolicyd 或 WindowServer。
最后可见的 Wi-Fi 日志只标记控制台进度。没有 panic、线程栈、MSI 计数或本次 GGTT
选窗结果，无法确认是否进入 XeGraphics，也无法把某个风险认定为本次唯一根因。

### 25G342 KDK 调用点

- Family2 的 IOGraphicsAccelerator2::start 从 0x3a752 开始。0x3a9a8 取 this+0x88，
  0x3a9b2 执行 IOLockLock。0x3aa28 同步调用 +0x9c0 configureDevice，
  0x3ace4 调 +0x9b0 populateAccelConfig。0x3af3d 取 IOSurfaceRoot，
  0x3af4e 清零第二参数，0x3af50 调 waitForService。XNU 0xffffff80009c0eb1
  将空超时转为 UINT64_MAX，0xffffff80009c0ebd 进入 waitForMatchingServiceWithToken。
  加速器锁在成功路径 0x3b821 释放。未见 start 直接获取 PCI 锁或关闭工作循环 gate。
- 0x3b098 的 +0x880 createEventMachine 经 0x3e83b 调 +0x888 newEventMachine。
  0x3b159 调 +0xa00 newDisplayMachine，0x3b1a1 初始化它。显示机另在发现 framebuffer
  时经 0xe04f → 0x3f26b 调 newDisplayPipe。0x3b2c7 创建 Family2 工作循环，
  0x3b2cc 存入 this+0xf0，0x3bd2d 调 +0x9d0 createKernelGPUTask。start 本体未见
  直接调用 +0x688 getWorkLoop、+0x860 tmpTotalVRAM、+0x868 totalTextureMemory
  或 +0x5b0 registerService。0x3ba81 是 +0x9b8 calcMaxGPUPhysicalMemoryBytes。
- AppleIntelICLGraphics 的 IntelAccelerator::start 在 0x2009e 进入，
  0x20279 连接 framebuffer controller，0x202f1 调父类，0x2032a 加锁，
  0x205a8 初始化中断桥，0x207c6 启动图形引擎，0x20883 解锁，0x209ff 发布服务。
  旧 Xe 路径允许 IRQ 工作循环先取设备锁，再进入显示锁和系统回调。Family2 持锁进入
  configureDevice 后又会取设备锁并同步启动 GT1 和 SLPC。存在交叉等待窗口，尚无证据
  证明控制器锁实际成环。新路径在无 IRQ 工作循环时消费 MODE_DONE 并完成双 GT 激活。
  configureDevice 只核验就绪条件。父类成功后才建立 IRQ 和定时器、复查挂起源、开启 tile。
  此后出现错误时配对调用父类 stop。编译产物的调用点顺序由 ABI 门禁检查。

### 有界工作和资源归属

- 窗口为 9731 页。沿用 Boot #2 的 SURF=0xfea00000 并假设没有可接管窗口，
  旧算法检查 64512 个起点，候选 PTE 读取为 9731 + 64511 × 64 + 64512 = 4202947 次。
  新算法按 xe_probe.cpp:346 首选 0xf6c00000。遇合法 Present 即跳过该候选，
  扫描最多 29193 次，另有至多三次首项复读。未计独立 GOP 验页和预留复验。
  预算耗尽会拒绝接管，即便别处可能有可用窗口。物理 UC 延迟和实际耗时未测。
- 原三块扫描面各 22118400 字节，均请求 5400 个连续主机页。KDK 的
  IOBufferMemoryDescriptor::initWithPhysicalMask 在 0xffffff80009eaaeb 检查 0x90，
  0xffffff80009ead5f 调 IOKernelAllocateWithPhysicalRestrict。内核 dSYM 可见
  kmem_alloc_contig_guard 的回调在 0xffffff8000333019 转入 cpm_allocate。
  0xffffff80009ea980 也可能等待系统 mapper。这些分支表明存在阻塞风险，未测得当次规整。
  扫描面和 Reserve 分配的对象使用 46 位物理掩码及 kMapped 的实际分段地址。
  逐段检查长度、前进、对齐和上限，按页填 GGTT 和 DPT。Owner 的 CSS、页表池与主 CT
  仍要求单一 IOVM 段，取消 HostPhysicallyContiguous。没有绕过系统 mapper。
- 对照 IntelXe.cpp:2095、2699、2994、3280–3350、3357–3418 和 xe_core.cpp:2467。
  保留 GT0 全复位 5 s、GT1 GuC 复位 5 ms、DMA 100 ms、READY 3 s、
  MMIO 首响应 50 ms、BUSY 2 s 的超时预算。长等待先短轮询至多 100 µs，随后
  睡眠让出 CPU，GuC 终止错误立即失败。SLPC 的毫秒级等待也改用睡眠。
  每个超时独立计时，不能据此推断完整启动耗时。AUX 冷启使用 slider(level,false)，
  探测在 IOFramebuffer::start 前，失败不阻断显示。没有设置亮度或切换 HDR 模式。
- 对照 IntelXe.cpp:4604–4663 和 IntelXeFB.cpp:5068 起的确认顺序。只清理已识别的
  GT 身份和显示源，写回实际 identity。Pipe IIR 最多消费两次 VBlank，其他位保留。
  遇未知 tile、master、混合向量或仍挂起的显示源保持关闭，已入队的空回调不能再次使能。

### 冷启控制台

隔离版只在两端 start、PCI 获取、configureDevice 和 teardownDevice 打印。
先看 XeFB 的 GOP、bklt 和 online，再看 XeGFX 的 gmd、ggtt_base、扫描面 DMA、
预留、GT0、GT1、Family2、IRQ 和 register。teardown 保留复位前的双 GuC 状态与路由读回。
未到达采样点的零值不代表寄存器读数。IOLog 在实际 verbose 控制台的可见性仍待确认。

## 硬件核对

以下核对使用只读的 `intelxe-mtl/kernel/IntelXe/` 中 xe_probe.cpp、xe_probe_checks.h、
IntelXe.cpp、xe_regs.h、xe_m1a.h、xe_m4.h 和 xe_core.cpp。背光对照
`IntelXeFB/IntelXeBacklight.h` 的 Panel。系统地址为本机匹配 KDK 的未滑移地址。

| 环节 | 核对结果与下一次真机观察项 |
| --- | --- |
| GGTT | 独占 PCI 并核实 GOP 后，从 0xf6c00000 起按 64 MiB 间隔向下选窗，窗口末端不超过 0xfee00000，避开整个 GOP。任何合法 Present 都拒绝，包括整窗重复映射。统一值必须不指向 GOP 的 DPA，排除全一读数。非统一值要求 bits 63:54 非零项严格过半。预留阶段重读 SURF、LIVE、GOP 首项和整个窗口，清零后执行屏障和全窗读回。安装要求全零，卸载逐项比对 PA 与 PAT 后回零。 |
| Forcewake | GT 请求和应答为 0xa188 / 0xdfc，GT0 同时使用 Render 0xa278 / 0xd84。GT1 的低位 GSI 加 0x380000。保留超时、撤销和重试。GT0 使用完整复位，GT1 只写 GDRST 的 GRDOM_GUC，确认 MIA 复位。 |
| WOPCM | 0xc050 LOCKED 与 0xc340 VALID 必须一致。已锁布局在 8 MiB 内验证并保留，未锁仅用 4 MiB，保留 36 KiB 上下文和 24 KiB GuC 开销。GT1 未锁时按本机 HuC 8.5.4 镜像 561152 字节向上对齐并加 16 KiB 保护区，GuC 基址 0x90000，回读 agent 位。未执行 HuC DMA 或认证。 |
| GuC 70.53.0 | 双 GT 在复位后写 MTL PAT、Global MOCS 和 L3 表。补全 ADS 两个 WA KLV，控制标志 GT0 为 0x400800，GT1 为 0x400000。保留 FEATURE 20、禁用日志、设备参数 0x7d550008、SHIM 0x8602。核对 CSS DMA 319936 字节、RSA 指针 0xc200、0xc300–0xc314、WOPCM 目的偏移 0x2000 及 GUC_STATUS 的 READY 字节 0xf0。 |
| CT | 六个 SELF_CFG KLV、CONTROL_CTB、4 KiB H2G 与 128 KiB G2H 匹配。GT0 和 GT1 的 VF 标志分别为 0x190240 / 0x190310，通知为 0x1901f0 / 0x190304，均使用绝对地址。通知写 0 沿用完整驱动的 mmioSend 与 ctSend。保持每个上下文独立核对 MODE_DONE。 |
| Media 与 SLPC | Wa_22016122933 要求 Media 13.00 的 ADS、CT 和 SLPC 共享页使用 CPU 无缓存及 GGTT PAT 2。GT1 的 8 KiB SLPC 紧随 CT，GT0 和上下文保持 PAT 3。核对 0x13816c、0x138000、0x138020、0x13800c、RESET 和 RUNNING=3。原生路径要求同步 CT 回复，参考驱动部分电源命令使用 FAST_REQUEST。GT1 最低频率参数和同步回复须实测。仅启动电源 GuC，未开放媒体队列。 |
| IRQ | Tile / master 为 0x190008 / 0x190010，GuC 共享使能和双掩码为 0x190038 / 0x1900e8。保留 RCS0、BCS0、CCS0 用户中断以及 0x44200 和 Pipe A 的 0x44404/08/0c。未知身份拒绝清除。优先 MSI-X，再选 MSI。参考驱动也要求消息中断，只有共享 INTx 时拒绝启用。 |
| Family2 | KDK 的 IOGraphicsAccelerator2::start 入口 0x3a752。双 GT 激活后调用父类，路由启用后再 registerService。XeGraphics 仍为 0x1070，XeFramebuffer 增加通知指针后为 0x358。虚表验证不能证明 IOKit 回调或系统 Metal 可用。 |
| EDO142 | 优先 0x340–343 能力、0x344 bit 4 和 0x354 小端 nits，缺能力时回退 VESA 0x700–724。Intel 使用参考默认 400 nits，活动读值更大时扩到该读值。未启用或零读值按参考返回 1024，不能据此推断实测亮度。探测不写面板。显式设置先写亮度，再按位切换模式，Intel 写四字节。滑块零保持最低亮起，最多五步逐步读回，失败尝试还原。 |

### 新黑匣子读法

- 先核对加载 UUID。优先读取服务，失败时检查 GFX0 上的 39 项 XeGraphicsDiag。
  `ggtt_base` 是选中或最后检查的候选。扫描早退时两个计数只覆盖已读部分，
  完成预留时 `ggtt_valid_present` 与 `ggtt_invalid_high` 才是清零前整窗页数。
  `ggtt_ok=1` 只表示预留和全窗读回完成。
- 两组 `wopcm_size / wopcm_offset / guc_status` 保留锁位和状态位，GT1 加 `media_`。
  结合 `fw_gt0_ok / fw_gt1_ok / guc_stage` 判断是否已采样。未到达时零值不代表硬件返回零。
  `irq_reg / irq_value` 保留路由准备或使能末次读数。复位、恢复掩码和服务退出不会覆盖失败读数。
- 实机签收需双端 Online、无失败、`guc_stage=4`、有效消息中断、`graphics_bound=1`、
  `vbl_enabled=1`、有效背光和真实亮度变化，再核对 VBlank 计数、帧节奏与指针响应。
  Boot #4 没有可用于确认实际阶段的驱动快照。

### Boot #4 后离线复核

双 START 零警告，均通过 2868/2868 槽、模块入口、纯虚引用和导入检查。
隔离产物与审查包的 XeGraphics UUID 为 `7CD6E24F-F1DC-32B2-B663-4AB2A3519845`，
XeFramebuffer UUID 为 `C0E5FB40-74CA-3AF3-A085-6E8C69D9912B`。

| START | XeGraphics BootKC / SystemKC | XeFramebuffer BootKC / SystemKC |
| --- | --- | --- |
| 0 | 361 / 377 | 305 / 92 |
| 1 | 381 / 386 | 318 / 94 |

ASan、UBSan、TSan 通过，9 次 leaks 均为零，Metal Validation 三项 stderr 均为空。
严格 Clang SA 35 个单元无告警、失败或跳过，AST 124 个文件无违规，黑匣子 13 项通过。
仓库快速测试 335 项通过、4 项跳过。两个审查包各 12 项摘要、签名和 AuxKC 导入预检通过。
未创建 AuxKC，未安装或引导。构建门禁和独立打包共用 build/bundle.symbols，需串行运行。

### 456512e0 历史离线复核

- 使用同一张模拟的 8 MiB GSM，对照 9a5eafe8。随机保留高位和统一非 GOP scratch
  分别从拒绝变为可选。重复合法 Present 及指向 GOP 的重复非 Present 仍拒绝。
  全零窗口均可选。另对 2048 个连续滑窗逐一完整重扫，统计一致。
- 双 START 编译零警告，虚表均为 2868/2868，类大小、模块入口及依赖核验通过。
  下表按 BootKC / SystemKC 列出审查包导入数量。

| START | XeGraphics | XeFramebuffer |
| --- | --- | --- |
| 0 | 358 / 377 | 305 / 92 |
| 1 | 378 / 386 | 314 / 94 |

- ASan、UBSan、TSan 和 leaks 通过，Metal Validation 的 abi、offline、gen4 均无 stderr。
  严格 Clang SA 35 单元无告警、失败或跳过，AST 124 文件无违规。黑匣子 13 项通过。
  快速仓库测试 339 项中 335 通过、4 跳过。双包签名和 SHA-256 核对通过。
- 隔离包 XeFramebuffer 为 `0E75E4F2-EC71-37EB-BB31-C7945E9FC131`，
  XeGraphics 为 `A764D7BF-481F-3D59-9553-F83EBC78266C`。
  本轮只做 AuxKC 导入预检，未创建集合、安装或重启。以下保留前几轮审计记录。

## 现场证据

2026-12-28 的只读导出位于 `/tmp/tier3-boot1-evidence/`。该轮未装新图形栈。
`GFX0.txt` 的 IOPCIDevice 为 0:2:0，子节点 IONDRVFramebuffer 的注册表 ID
为 `0x1000004ba`。`dmesg.txt` 对同一 ID 记录四次 type 0 newUserClient
失败（`0xe00002be`）。`log.txt` 在 06:45:21 和 06:45:26 记录
CGXMappedDisplayStart 的 IOServiceOpen 失败（`0xe00002c7`）。
PID 162 的崩溃报告显示 CoreDisplay 在 CGXMappedDisplayStart+12992 断言并 SIGABRT。
这两处错误码不同，现场没有新驱动的调用栈或 Pipe A 寄存器。

## E94AD33D 启动记录与离线复现

本轮交接记录显示 XeFramebuffer 已从 AuxKC 加载，在 GOPProbe 留下
`step=3, failure=3`。该快照没有保存寄存器，无法反推是哪一个条件最先失败。
同机既有冷启日志给出的 GGTT 为 `0xfea00000`，DPA 为 `0x800000`，
物理地址为 `0x4000800000`。旧检查会用 256 MiB 限制 32 位 GGTT，
并拒绝 DDI 和 PIPE_MISC 共同表明的 8-bpc。两条路径在主机夹具中可分别复现。

[Board 夹具](../tests/Board.hpp) 按该日志构造 5400 页，末端为
`0xfff18000`（不含）。8-bpc 模拟值按掩码取 DDI `0x8a000006`、
PIPE_MISC `0`、XRGB8888 格式 `8 << 23`。GGC、WOPCM、PSMI、VRR 和
其余寄存器均为仿真输入。没有采到该次失败的逐位读数。实际引导仍须核对
GOP、GGTT、Ready、FamilyStart、Online、首帧与扫描面交还。

## 匹配与接管

- IONDRVFramebuffer 以名称 display、类别 IOFramebuffer、得分 20000 匹配。
  现役 IntelXeFB 的生成配置为 60000，另有 IntelXeReady 前提。
  新双驱动采用 KDK 的 ICL 类别、显示类掩码与分数，保留唯一主 ID `0x7d558086`。
  XeFramebuffer 在 IOFramebuffer 类别为 80000。XeGraphics 在 IOAccelerator 类别为
  1000，仅当同一节点有 XeFramebufferReady 时参与匹配。分数只影响同轮同类别候选，
  无法替换已经成功启动的驱动。仍须确认 AuxKC 收录和实机加载时序。
- XeFramebuffer 只恢复 D0、内存译码、映射 BAR0 并借用 BAR2 描述符。
  IOFramebuffer::start 在 0x13707 通过父类虚表起点加 0x5d0 调用父类 start，
  并非通过 PCI 对象地址点调用 open。Family2 的 0x3a7a0 同理。只有 PCIBinding
  调用 PCI open。两个服务复核同一 GOP 和 GGTT 后才开启 DMA。发布 Ready 之后异步
  重匹配，停机撤销属性，连接时再次检查归属和 ready。没有同步等待同一节点的另一个驱动。
- [GFX0 夹具](../tests/GFX0.hpp) 记录 revision 08、子系统 19e5:3e71、
  BAR0 `0x4018000000` / 16 MiB 与 BAR2 `0x4000000000` / 256 MiB。
  物理地址按 64 位校验，GGTT 内的 SURF 偏移单独校验。子系统和本轮注册表 ID
  不作为硬编码匹配条件。binding 覆盖独占打开和回收，Board 用该容量、主 ID 和
  revision 走 Takeover、Reserve、Acquire，检查 GuC 参数 `0x7d550008`。

## 显示与电源

- IOFramebuffer::start 在 0x139e2 调用 copyController(1)。IOFBController
  在 0x9ec2 取 IOFBDependentID，0x9ee8 检查类型。powerStateWillChangeTo
  在 0x18c8a–0x18c8d 直接取控制器工作循环。现在先发布来自 PCI 注册表的
  64 位 ID 和 32 位索引 0，写入失败就停止。控制器实际分配仍由系统负责。
- enableController 复核实时模式。getApertureRange 仅返回校验后的线性扫描区。
  继承的 getVRAMRange 在 0x1d0d5 转交 getApertureRangeWithLength，
  不把整个 BAR2 暴露给用户态。模式数量、列表、信息、时序、像素、启动和当前
  模式、切换、单连接属性及 DDC 均在 XeFramebuffer 实现并核验槽位。
  EDID 缺失时 hasDDCConnect 为假，getDDCBlock 返回未就绪。AUX 读取失败
  本身不拒绝 start。图像仍需通过 2880×1920、120 Hz、8 或 10-bpc 链路、
  线性步幅 11520、LIVE 一致、有效 GGTT、颜色寄存器读取及 AGDC 启动检查。
  Tile4 接管后不提供伪线性 CPU 映射。
- 初始电源为 On，同态 On 不请求 XePanelStep7D55V1。缺少提供者时，
  首次 Blank/Sleep 的 Save 失败并保留运行态，不能完成休眠。未捕获真实
  固件模式、PM 回调顺序、VBlank 或 WindowServer 首帧，不能据此保证亮屏。
- IRQ 在独立工作循环处理。计时器发布、路由使能和中断处理共享递归锁，
  路由未使能时忽略回调。添加和移除事件源、父类 start 及服务注册留在锁外。
  XeFramebuffer 注册 IOSurfaceRoot 的首次匹配通知，已有服务也会回调。停机先同步移除通知，
  再撤销 Ready 属性。离线线程测试未执行真实 IOKit 工作循环。

## 加速器和插件

Family2 在 0x3b2cc 设置私有工作循环，0x4349c 的 getWorkLoop 返回该循环。
XeGraphics 通过已验证的父虚表 0x688 槽转发。Family2 在 0x3bda8 写入
IOAccelRevision=2。IntelAccelerator 在 0x209ff 调用 registerService，
XeGraphics 也在父类成功后发布。没有可加载的 GL 驱动，故不声明 IOGLBundleName。

25G342 Metal 的 getMetalPluginClassForService 在 0x7ff80f64cab9 调用
gpu_bundle_find_trusted，随后查找指定类或 bundle 主类。插件名 XeMTLDriver
和类名 XeMTLDevice 已与 bundle 及导出符号对齐。MTLIOAccelService 在
0x7ff80f64d5d3 调用 objc_alloc，初始化失败不会进入 MTLAddDevice。
当前 XeMTLDevice 的 allocWithZone: 和 newCommandQueue 均返回 nil。
离线测试明确要求直接 alloc 被拒绝，XeIOAccelerator 仅实现包传输。
本次保留该门禁。可信加载、完整原生设备和队列仍是系统 Metal 的阻断项。
