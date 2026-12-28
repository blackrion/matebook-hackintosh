<!-- SPDX-License-Identifier: MIT -->
# XeTier3 首轮冷启审计

**未签收实机亮屏、睡醒或 Metal 自动发现。** 结论限定于 MateBook 14 2024、7D55、
x86_64 Tahoe 25G342。下述地址均为该版本未滑移地址。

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
  GuC ACK 可以在 Family2 启动过程中到达。configureDevice 每次等待前释放锁，
  最多等待 1000 轮，每轮 1 ms。Family2 在 0x3af50 自行等待 IOSurfaceRoot，
  仍依赖系统服务可用。离线线程测试未执行真实 IOKit 工作循环。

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
