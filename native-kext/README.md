# Stage 1.3b · Tahoe 25G342 x86_64 离线骨架

在仓库根目录运行 `native-kext/scripts/verify_abi_and_build.sh`。需要匹配的系统、
KDK、Xcode 命令行工具和 Python 3。产物位于本目录的 `build/`。严禁部署本阶段产物。

## 内核证据

`abi/25G342/verify.py` 读取 KDK 的 x86_64 Mach-O。用 nm 定位 gMetaClass、
superClass 和虚表，按 otool 外部重定位或本地指针解析继承关系。下表地址指向
MetaClass 构造函数调用 OSMetaClass C2 前的 movl 指令。x86_64 的 ecx 传入
classSize，前三个参数分别为 this、类名和父类元对象。IOAccelerator、IOAccelResource2、IOAccelSubmitter2 取 C2，其余取 C1。

| 类 | movl 地址 | classSize |
|---|---|---|
| IOAccelerator | 0x24c3f | 0x88 |
| IOGraphicsAccelerator2 | 0x3a283 | 0xdd8 |
| IOFramebuffer | 0xbe55 | 0x1d0 |
| AppleGraphicsDeviceControl | 0xe0f | 0x110 |
| IntelAccelerator | 0x1f543 | 0x3740 |
| AppleIntelFramebuffer | 0x211ce | 0x9338 |
| IntelFBClientControl | 0xa59fe | 0x110 |

## 伴生类与分派

以下地址均为 IOAcceleratorFamily2 的 x86_64 未滑移地址。表内槽偏移相对虚表地址点
（表首 + 16），单位为字节。资源和显示管线只核验参考类，不派生实现。

| 类 | 父类 | movl 地址 | classSize | 核心槽 |
|---|---|---|---|---|
| IOAccelDevice2 | IOUserClient | 0xca35 | 0x188 | 0x850 externalMethod |
| IOAccelSharedUserClient2 | IOUserClient | 0x2aea1 | 0x168 | 0x850 externalMethod |
| IOAccelSubmitter2 | IOUserClient | 0x183a7 | 0x568 | 队列直接父类 |
| IOAccelCommandQueue | IOAccelSubmitter2 | 0x44377 | 0x6a8 | 0x850 externalMethod |
| IOAccelResource2 | OSObject | 0x2108f | 0x180 | 0x1b0 pageon、0x1c0 pageoff |
| IOAccelDisplayPipe | IOService | 0x491a3 | 0x318 | 0x980 framebuffer_did_power_on、0x988 framebuffer_terminated |

Family2 的 newUserClient（0x3deae）在 0x3e154 取相对跳转表 0x3e6bc。
校验器读取表项并检查分支入口的接收者与间接调用指令。

| Type | 分支入口 | callq 地址 | 槽 | Intel 工厂地址 | 离线工厂产物 |
|---|---|---|---|---|---|
| 5 | 0x3e224 | 0x3e22a | 0xa18 | 0x24842 | XeAccelDevice |
| 6 | 0x3e357 | 0x3e35d | 0xa10 | 0x2482a | XeAccelSharedUserClient |
| 8 | 0x3e2fe | 0x3e304 | 0xae0 | 0x2497a | XeAccelCommandQueue |

队列另有 7 个本地实现无法导入。按 Family2 的 0x4785a、0x47868、0x47876
分别读取 RAX、RAX、EAX 的行为，离线桩返回空任务和零 PID。0x47882 的复位通知
无操作，0x47888 的 shouldHardwareCommandNooped 离线返回 true，0x47890 的
canSubmitCommandBuffer 返回 false，0x47898 的暂停桩不睡眠。禁止进入提交循环。

## 20 个目标槽

前两项是 Family2 未导出的本地函数，接着 17 项为其纯虚槽，最后一项为 AGDC
纯虚槽。实现地址取 AppleIntelICLGraphics，最后一项取 AppleIntelICLLPGraphicsFramebuffer。
[slots.py](abi/25G342/slots.py) 保存逐槽地址和完整 Itanium 参数编码。

| 槽 | 实现地址 | 方法及参数 | 反汇编证据 | 离线行为 |
|---|---|---|---|---|
| 0x860 | 0x29cde | tmpTotalVRAM() | Family2 0x434aa，movl 到 EAX | 0 |
| 0x868 | 0x24658 | totalTextureMemory() | Family2 0x434b6，movq 到 RAX，Intel 用 64 位运算 | 0 |
| 0x878 | 0x23376 | getStampMemory(unsigned int*) | 写零后尾调 getMemoryDescriptor | 非空出参清零，返回空 |
| 0x888 | 0x247e2 | newEventMachine() | IGAccelEventMachine 元类 alloc | 空 |
| 0x998 | 0x28a1e | createUserGPUTask() | RAX 取已有任务或尾调 IGAccelTask::withOptions | 空 |
| 0x9b0 | 0x233bc | populateAccelConfig(IOAccelConfig*) | 写配置，Family2 0x3ace4 不消费返回值 | 无操作 |
| 0x9c0 | 0x24678 | configureDevice(IOPCIDevice*) | 0x24699 setne AL，Family2 0x3aa2e testb | false |
| 0x9c8 | 0x246d8 | teardownDevice(IOPCIDevice*) | 直接返回，无结果写入 | 无操作 |
| 0x9d0 | 0x28a14 | createKernelGPUTask() | 尾调 IGAccelTask::withOptions，Family2 0x3bd33 存 RAX | 空 |
| 0xa00 | 0x247fa | newDisplayMachine() | IGAccelDisplayMachine 元类 alloc | 空 |
| 0xa20 | 0x2485a | newGLContext() | IGAccelGLContext 元类 alloc | 空 |
| 0xa28 | 0x24872 | newCLContext() | IGAccelCLContext 元类 alloc | 空 |
| 0xa30 | 0x2488a | newSurface() | IGAccelSurface 元类 alloc | 空 |
| 0xa38 | 0x248a2 | new2DContext() | IGAccel2DContext 元类 alloc | 空 |
| 0xa40 | 0x248ba | newVideoContext() | xor EAX，Family2 0x3ea4a 尾调 | 零 |
| 0xa60 | 0x24912 | newSysMemory() | IGAccelSysMemory 元类 alloc | 空 |
| 0xa68 | 0x24972 | newVidMemory() | xor EAX，Family2 0x3e8f9 testq RAX | 空 |
| 0xa70 | 0x2492a | newResource() | IGAccelResource 元类 alloc | 空 |
| 0xa88 | 0x2495a | newMemoryMap() | IGAccelMemoryMap 元类 alloc | 空 |
| 0x850 | 0xa71f8 | vendor_doDeviceAttribute(unsigned int, unsigned long*, unsigned long, unsigned long*, unsigned long*, IOExternalMethodArguments*) | 0xa728d 调 doAttribute，0xa5cf8 等使用 32 位 IOKit 错误码 | kIOReturnUnsupported |

**证据边界**。这些非模板成员的修饰名不含返回类型。反汇编能确认寄存器宽度、
对象分配路径、错误码和调用方使用方式，无法唯一确定原始 typedef、整数符号性、
指针静态类型或仅返回零的方法原型。代码中的 void * 等只表达本地 x86_64 桩的
返回约定。没有用推断的私有类声明调用系统方法。精确源码返回类型仍待带类型信息的证据。

## 产物门禁

私有基类只提供不透明存储。脚本保留 SDK 覆盖项，将具名成员适配器放入上述指定槽，
以 KDK 重定位补齐继承项。禁止直接链接 clang 中间结果。最终对六个类逐项检查
元类 alloc 槽、分配字节数、父构造调用、实例表全部 1930 槽与尾零。两个
MH_KEXT_BUNDLE 都必须没有 pure virtual 引用。nm -ju 逐项对照 kernel、
IOGraphicsFamily、IOAcceleratorFamily2、AppleGraphicsDeviceControl 的 nm -gjU。

只匹配 8086:7D55。XeGraphics 声明 MetalPluginName 为 XeMTLDriver，未发布 GVA。
六个 start 均拒绝启动，newUserClient 清空输出并返回不支持。未提供模块启动流程。
离线未执行内核对象构造、启动集合链接、KPI 策略验证、硬件访问或显示测试。

## Metal 离线验证

本地 ad hoc 签名后用 NSBundle 加载。从 25G342 DSC 读取真实类链及实例大小。
XeMTLDevice 核验五个覆盖方法。其余八类按运行时协议递归核对全部必需实例方法编码，
包含继承协议。基类接口中的协议用于编译期声明，运行时检查以 Xe 子类为准。

| XeMTL 后缀 | DSC 直接父类 | 字节 |
|---|---|---|
| Device | MTLIOAccelDevice | 54424 |
| CommandQueue | MTLIOAccelCommandQueue | 712 |
| CommandBuffer | MTLIOAccelCommandBuffer | 768 |
| Buffer | MTLIOAccelBuffer | 376 |
| Texture | MTLIOAccelTexture | 536 |
| Library | _MTLLibrary | 64 |
| Function | _MTLFunction | 208 |
| ComputePipelineState | _MTLComputePipelineState | 128 |
| RenderPipelineState | _MTLRenderPipelineState | 328 |

本机复现过空端口导致初始化提前失败，ARC 释放半初始化对象时在 _MTLDevice dealloc
的 dispatch_release 崩溃。现在工厂先拒绝空端口和死端口，离线设备类禁止分配。
验证器检查参数错误退出 64、系统 build 不符退出 65。未创建设备、提交命令或验证
自动发现、沙盒加载与渲染。方法编码通过只代表 ABI 检查通过。
