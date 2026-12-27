# Stage 1.2b / 1.3 · Tahoe 25G342 桌面 AIR 与 IOAccel 契约

2026-12-27，本机 x86_64，`sw_vers` 为 26.7.3 / 25G342。范围是系统样本静态盘点、KDK 与共享缓存取证、下一阶段接口设计。没有加载新驱动，也没有白果对照。

**决策**　先验证 Device → Shared → CommandQueue（5 → 6 → 8），同步独立验证系统进程插件发现。只测 0/1/2/5 会漏掉实际 Metal 资源和提交路径。即使标准服务可以打开，当前证据仍不足以承诺 WebKit 能加载第三方插件。

## 二进制证据与复核入口

以下地址分别是 KDK 文件内 VM 地址或本机 DSC 未滑动地址。仅适用于这份构建。按下列命令读取，不需要 root。中间文件仅供本机复核。

```sh
D=/tmp/air-inventory-out
mkdir -p "$D/dsc"
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk/System/Library/Extensions
C=/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h
W=/System/Library/Frameworks/WebKit.framework/Versions/A/Resources/com.apple.WebKit.GPUProcess.sb
for n in IOAcceleratorFamily2 AppleIntelICLGraphics AppleIntelICLLPGraphicsFramebuffer; do
  f="$K/$n.kext/Contents/MacOS/$n"
  nm -n "$f" | c++filt > "$D/$n.nm"
  otool -rv "$f" | c++filt > "$D/$n.rel"
  otool -tvV "$f" > "$D/$n.asm"
done
for n in Metal IOAccelerator AppleIntelICLGraphicsMTLDriver; do
  ipsw dyld macho "$C" "$n" -no > "$D/$n.txt"
done
for n in Metal IOAccelerator; do
  ipsw dyld macho "$C" "$n" -x --output "$D/dsc"
  otool -tvV "$D/dsc/$n" > "$D/$n.asm"
done
nl -ba "$W" | sed -n '46,47p;208,212p;263,305p;336,337p;952p'
nl -ba /System/Library/Sandbox/Profiles/system.sb | sed -n '25,52p;184,185p;201,202p;257,259p'
```

### 内核类层次与虚函数

核实方法为 `nm` 中的 `superClass` 地址对应 `otool -rv` 外部重定位目标。内部指针按小端 QWORD 查回 `gMetaClass`。下表列的是 vptr 字节偏移，按 `vtable for X + 16 + offset` 读指针再反查符号。本机这两个加速 kext 的 __DATA 段 vmaddr 与 fileoff 相等。普通 C++ 符号不编码返回类型，表中只列核实的参数，不据此生成能加载的私有头。

| 类 → 直接基类 | superClass 地址 | 已核实的槽与参数 |
|---|---|---|
| IntelAccelerator → IOGraphicsAccelerator2 → IOAccelerator | ICL 11fcb8，Family 7b8d8 | 5c0 start(IOService*)，5c8 stop(IOService*)，778 newUserClient(task*, void*, unsigned int, IOUserClient**)，8b0 createShared(task*)，8d0 createResource(IOAccelShared2*, unsigned int)，a48 newDisplayPipe() |
| IOAccelSharedUserClient2 → IOUserClient | 77208 | 5c0 start(IOService*)，850 externalMethod，8f0 clientClose()，940 getTargetAndMethodForIndex(IOService**, unsigned int) |
| IOAccelCommandQueue → IOAccelSubmitter2 → IOUserClient | 7c808，729e8 | 850 externalMethod，9f8 processSegment(IOAccelSegmentResourceList*, IOAccelKernelCommand const*, IOAccelKernelCommand const*)，a20 processCommandBuffer(unsigned int, unsigned int)，a28 setPriority(eIOAccelCommandQueuePriority) |
| IOAccelContext2 → IOAccelSubmitter2 | 6d758 | 850 externalMethod，a08 processSidebandBuffer(IOAccelCommandDescriptor*, bool)，a58 prepareResources(IOAccelResource2**, int) |
| IOAccelResource2 → OSObject | 766b8 | 120 allocMemory(IOAccelShared2*)，138 init(IOGraphicsAccelerator2*, IOAccelShared2*, unsigned int)，140 initialize(IOAccelNewResourceArgs*, unsigned long long)，170 prepare() |
| IOAccelDisplayPipe → IOService | 7d5d0 | 850 init(IOGraphicsAccelerator2*, IOAccelDisplayMachine*, IOFramebuffer*, unsigned int)，858 initFramebufferResource(unsigned int, IOAccelResource2*)，8b8 submitTransaction(IOAccelDisplayPipeTransaction2*)，8e0 signalTransactionComplete(IOAccelEvent*) |
| IOAccelMemoryInfoUserClient → IOUserClient | 7f518 | 88 init()，5c0 start(IOService*)，850 externalMethod，8f0 clientClose() |

共用参数为 `externalMethod(unsigned int, IOExternalMethodArguments*, IOExternalMethodDispatch*, OSObject*, void*)`。未找到名为 `IOAccelMemoryInfo` 的独立虚表。Family 3e19e 创建 type 33 的 MemoryInfoUserClient，51b9a 按 7ff80 分派 0 gather_memory_data、1 gather_memory_data_totals、2 purge_all_vid_memory，另见 IOAccelMemoryInfoAllocTotals。不要把统计结构当基类，也不要在只读探针中调用 purge。

Framebuffer KDK 的 ece98 指向 IOFramebuffer::gMetaClass，f1d38 指向 AppleGraphicsDeviceControl::gMetaClass，对应 AppleIntelFramebuffer 与 IntelFBClientControl。二者同处 AppleIntelICLLPGraphicsFramebuffer。AGDC 是该驱动内的伴生类。

### 连接号与消息号必须分开

Family `newUserClient` 起点 3deae，3e154 取 3e6bc 的有符号 32 位相对跳表。ICL 的 vtable 位于 11fcc0。下面是静态解出的分支，参数 type 为十进制。

| type | 分支、vptr 槽与类 | 用户态交叉证据 |
|---|---|---|
| 0 | 3e164 → a30 newSurface → IGAccelSurface | IOAccelSurface 基类，和 type 32 的 IOAccelSurfaceMTL 分开 |
| 1 | 3e1da → a58 newContext(1) → 3ea59 → a20 newGLContext → IGAccelGLContext | IOAccelGLContextCreate 在 7ff80f46c549 传 1 |
| 2 | 3e298 → a38 new2DContext → IGAccel2DContext | 3e2be 调用 IOAccelContext2::init |
| 5 | 3e224 → a18 newDevice → IGAccelDevice | IOAccelDeviceCreateWithAPIProperty 在 7ff80f46bf96 传 5 |
| 6 | 3e357 → a10 newSharedUserClient → IGAccelSharedUserClient | IOAccelSharedCreate 在 7ff80f46c453 传 6 |
| 8 | 3e2fe → ae0 newCommandQueue → IGAccelCommandQueue | IOAccelCommandQueueCreateWithQoS 在 7ff80f46d405 传 8 |
| 4 / 9 | 3e254 DisplayPipeUserClient2（有条件） / 3e2c8 GLDrawableUserClient | IOAccelDisplayPipeCreate 传 4，另见 7ff80f46fe72 传 9 |

WebKit GPU profile 271–301 依连接名匹配，没有按 type 列三元组。YES 分支 277–280 还对三类操作有 report/telemetry 的 allow，不能把后面的显式编号直接当作所有其他消息都会拒绝的证明。下表按 283 和 287 合并去重。★ 表示只出现在非 arm64 增补项。单元格是可定位的处理入口，省略类名前缀及静态包装 s_。空格用 — 表示在这些类中未定位，不能据此新造 selector。实际执行仍受客户端状态、参数与权限检查约束。

| 同步号 | 0 Surface | 1 GL / 2 2D | 5 Device | 6 Shared / 8 Queue |
|---|---|---|---|---|
| 0 | read_lock_options | finish | get_config | new_resource / set_notification_port |
| 1 ★ | read_unlock_options | set_client_info | get_name | delete_resource / submit_command_buffers |
| 2 | get_state | submit_data_buffers（含前台条件） | get_event_machine | page_off_resource / set_priority_and_background |
| 4 ★ | write_unlock_options | reclaim_resources | set_stereo | set_resource_purgeable / set_quality_of_service |
| 5 | surface_read | finish_fence_event | get_next_global_object_id | get_surface_info / set_get_info |
| 6 | set_shape_backing_length_ext | enableBlockFencesDispatch | get_current_trace_filter | get_resource_info / — |
| 7 | set_id_mode | set_background_rendering | get_device_info | create_shmem / — |
| 8 | set_scale | — | get_next_gid_group | destroy_shmem / — |
| 9 | newResourceDispatch | — | set_api_property | get_shared_info / — |
| 10 | legacy surface_flush 分支 | — | get_wa_table | setup_dirty_ring / — |
| 11 ★ | surface_query_lock | — | get_hw_caps | process_dirty_commands / — |
| 12 ★ | surface_read_lock | — | debug_control | allocate_fence_memory / — |
| 14 | surface_write_lock | — | telemetryOperation | destroy_mtlevent / — |
| 15 | surface_write_unlock | — | telemetryInitOABuffer | get_memory_data / — |
| 16 | surface_control | — | telemetryReadOABuffer | disconnect_peer / — |
| 17 | set_shape_backing_length_ext | — | telemetryMapOABufferMemory | set_resources_purgeable / — |
| 20 ★ | — | — | get_aub_capture | set_resource_owner_identity / — |
| 24 ★ | — | — | get_hw_info | — |
| 28, 29, 30, 31, 39, 40 | — | — | — | — |
| 256 | — | set_surface / set_surface | — | depth_resolve / — |
| 257 ★ | — | set_surface_get_config_status / finish | — | getMemoryInfo / — |
| 258 | — | set_swap_rect / blit | — | color_resolve / — |
| 261 | — | read_buffer / — | — | telemetryReadOABuffer / — |
| 263 | — | — | — | icbBufferBlit / — |
| 264 | — | — | — | setDeviceSettingsUserPreferences / — |
| 267 ★ | — | — | — | — |

复核表时，旧 IOExternalMethod 每项 48 B、函数指针在 +8，IOExternalMethodDispatch 每项 24 B、函数指针在 +0。Family 的表为 7a600（Surface，另查 368ce 的 6–18 分支）、6e3a0（Context，另查 8656）、74190（GL 256 起）、6bdc0（2D 256 起）、6fbb0（Device）、77cb0 和 780a0（Shared）、7c770（Queue）。ICL 739c 将 Device 10–24 映到 11a800，71328 将 Shared 256–264 映到 12a380。GL 的 ICL 扩展从 512 起。9 同时出现在两行 SBPL。

- 异步 0（x86）在 7ff80f46d56e 清 esi 后调用 IOConnectCallAsyncScalarMethod，匹配队列通知。异步 263 和 trap 0、1、3 在所查 Intel 路径中未核实处理函数，不能沿用同步表。
- 288–295 的 AGXDeviceUserClient 专属同步 21、22、23、24、259、260、262、270 和 AppleParavirtDeviceUserClient 专属 trap 257、260、261、同步 257、259、260、262、265、266 不能外推到 Intel。302–303 另许 IOSurfaceRootUserClient，304–307 显式拒绝 IOAccelerationUserClient 和 IOFramebufferSharedUserClient。

### Metal 发现与映射边界

**已核实**　系统 AppleIntelICLGraphics.kext 的 Info.plist 给出 IOProviderClass=IOPCIDevice、IOClass=IntelAccelerator、IOMatchCategory=IOAccelerator、MetalPluginName=AppleIntelICLGraphicsMTLDriver。对应 bundle 的 NSPrincipalClass 是 MTLIGAccelDevice。DSC .map 第 8550 行的安装名为 `/System/Library/Extensions/AppleIntelICLGraphicsMTLDriver.bundle/Contents/MacOS/AppleIntelICLGraphicsMTLDriver`。本机磁盘该 MacOS 目录仅列出 libigdmd.dylib，主映像从 DSC 可读。不能由安装名推断 dyld 每次重新打开磁盘文件。

DSC ObjC 直接显示 `MTLIGAccelDevice : MTLIOAccelDevice : _MTLDevice : NSObject`。Intel 类声明 MTLDeviceSPI、MPSPlugin，覆盖 initWithAcceleratorPort:、initializeDevice:sharedRef:、newCommandQueue、newCommandQueueWithMaxCommandBufferCount:、newBufferWithLength:options:、newTextureWithDescriptor:iosurface:plane:、newFence。基类 initWithAcceleratorPort: 位于 7ff80f4757cf，581d（同一地址高位）调用 IOAccelDeviceCreateWithAPIProperty，58b2 调 GetConfig64，随后 GetPeerInfo、GetSharedMemorySize、GetGlobalTraceObjectID。另在 7ff80f47ce7b 和 7ff80f47d2c2 见 SharedAllocateFenceMemory 与 CommandQueueCreateWithQoS。IOAccelerator 位于 PrivateFrameworks，不能仅靠 SDK 的 MTLDevice 协议建立该 ABI。

**已有运行记录**　[Probe B](../../matebook14-native/tools/native-bringup/sandbox-ioaccel/README.md) 的 webkit-gpu-like 命中旧 NMXAccel，0/1/2/5 打开均成功，IntelXe 0 返回 0xe00002e2，Metal 为 nil。YES 在 sandbox_apply 阶段报 71，实际使用 NO。这里只引用既有结果。未对真实 GPUProcess 重放，也没有验证 type 6、8、消息过滤或 trap 调用。

**原因**　WebKit 自己定义 system-graphics（263），952 调用。46–47 为 version 3、deny default。336–337 只给 /Library/GPUBundles file-read*，208–212 给 /System/Library/Extensions file-map-executable，97 和 247 的映射列表不包含 GPUBundles。Probe B 的 [生成脚本](../../matebook14-native/tools/native-bringup/sandbox-ioaccel/run_matrix.sh) 第 18–39 行导入 system.sb，单独给 probe 本身映射权限，给 GPUBundles 读取。system.sb 43–50 允许系统 Extensions 映射，202 定义的 system-graphics 在 258–259 也只给 GPUBundles 读取和存在性测试。28 的 is-platform-binary 用于自动挂载，184 用于 mach-lookup。两者都没有给插件目录授予映射权限。由此可解释 open 成功、dlopen 报 file system sandbox blocked mmap()。该拒绝有明确的路径与操作依据，不能归因于缺平台签名。代码签名和 Library Validation 仍是独立条件，未测其后续结果。

**边界**　在普通进程验证标准发现和插件功能，另用真实 WebKit GPU 进程验证设备选择、映像来源、首帧和像素。只有系统支持的分发与加载授权覆盖目标进程才能签收。当前未找到保持原系统策略与 SSV 的第三方 GPUProcess 插件加载方案。重签名、注册 IOAccelerator 或仅有读取权限均不能补足该 SBPL 授权。将其列为桌面验收阻塞项，不改系统 profile、缓存或封印。

## Stage 1.3 最小骨架设计（尚未实现）

下列为建议的未来目录和接口边界。本阶段只交付设计。KDK 的 IOAcceleratorFamily2.kext/Contents 没有 Headers。仅从符号无法确定基类大小、内联字段、纯虚槽和所有返回值。首个可编译目标应将 ABI 检查与可加载产物分开。

| 未来目录 | 类与最小职责 |
|---|---|
| abi/25G342/ | 保存本机验证的基类声明、类型、槽位及布局断言，按 build 和架构拒绝错配。以独立 C++/ObjC++ 编译单元验证签名与链接符号 |
| kernel/XeGraphics/ | XeGraphics 直接继承 IOGraphicsAccelerator2。start/stop 管理 PCI 和 GuC 生命周期，沿用 Family 的 newUserClient，覆盖 newDevice、newSharedUserClient、newCommandQueue、newResource、newDisplayPipe。与上表的 IGAccel 伴生类对应，统一拥有 UMA 页、地址空间、事件和队列 |
| kernel/XeFramebuffer/ | XeFramebuffer 继承 IOFramebuffer，同一 kext 内的 XeFBClientControl 继承 AppleGraphicsDeviceControl。XeDisplayPipe 由加速侧创建，显示侧只消费共享资源、色彩状态、输入 fence 与锁存结果 |
| user/XeMTLDriver.bundle/ | NSPrincipalClass=XeMTLDevice，继承 MTLIOAccelDevice，initWithAcceleratorPort: 调 super 并校验 registryID。实现队列、buffer、IOSurface plane texture 与 fence，编译与渲染分离 |
| tests/ | 生命周期、资源一致性、双进程像素、错误提交和设备恢复测试 |

接口草案只表达 override 目标，私有工厂的返回类型须逐个验证。不要用空基类声明拼出可加载 kext。

```cpp
class XeGraphics final : public IOGraphicsAccelerator2 {
    OSDeclareDefaultStructors(XeGraphics)
public:
    bool start(IOService *) override;
    void stop(IOService *) override;
    IOAccelContext2 *newContext(unsigned int) override;
};
class XeFramebuffer final : public IOFramebuffer {
    OSDeclareDefaultStructors(XeFramebuffer)
public:
    bool start(IOService *) override;
    void stop(IOService *) override;
};
```

```objc
@interface XeMTLDevice : MTLIOAccelDevice
- (instancetype)initWithAcceleratorPort:(io_service_t)port;
- (id<MTLCommandQueue>)newCommandQueue;
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)desc
                                iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane;
@end
```

1. 对照本机构建恢复所需私有声明。先用 x86_64、-Werror、-fsyntax-only 验证接口，再核对未定义符号与实际导出、元类、对象大小和虚表。缺项阻止加载。上面 newContext 的返回值另有 Family 3ea74 日志字符串佐证。
2. 实现两份独立 personality 和最小 start/stop 失败回滚，仅匹配 8086:7D55。加速侧以 IOAccelerator 分类发布 MetalPluginName。独立验证 5/6/8 的打开、关闭及异常退出，然后验证 0/1/2 和显示 4。只报告已实现的能力。
3. 建立单分配 IOSurface 与队列事件，验证写入、跨进程读回、超时取消、进程退出和资源回收。插件从系统正常发现，先验证普通进程冷启动，再验证真实受限进程。
4. 接入显示事务和 AGDC，检查 10-bit、120 Hz、迟到翻页、睡眠恢复和电源计数器。未获目标机运行证据前不宣称任何性能达标。

## Stage 1.2b · 真实桌面 AIR 样本

[扫描器](../../matebook14-native/tools/native-bringup/air-inventory/inventory.py) 只用 Python 3 标准库。默认发现 /System/Library 下 Frameworks 和 PrivateFrameworks 内六个同名 framework 的独立 .metallib，解析真实路径并去掉符号链接别名。可传文件或目录替换默认范围。下列第二次扫描用于复核并行度无关性。

```sh
D=/tmp/air-inventory-out
A=matebook14-native/tools/native-bringup/air-inventory
mkdir -p "$D"
python3 -B -Werror "$A/inventory.py" > "$D/inventory.json"
python3 -B -Werror "$A/inventory.py" -j 6 > "$D/repeat.json"
cmp "$D/inventory.json" "$D/repeat.json"
shasum -a 256 "$D/inventory.json"
python3 -B -Werror "$A/test_inventory.py"
python3 -c 'import json,sys; print(*[f["path"] for f in json.load(open(sys.argv[1]))["files"]], sep="\n")' "$D/inventory.json"
```

本机 4 与 6 进程两次全量扫描退出码均为 0，cmp 逐字节一致。原始 JSON 的 SHA-256 为 `5cbee59a7e5ee6a7b491f65c969c06ab418b9000542192ddcfd93001d4d3f6f5`。逐文件路径、散列、切片、计数、Top 20 与错误在 files 中。摘要如下。

```json
{
  "files": 25, "files_with_errors": 0, "modules": 11293,
  "headers": {"2.9": 4742, "2.6": 1},
  "versions": {"2.8": 23014, "2.4": 75},
  "targets": {"air64_v28-apple-macosx26.7.0": 11286, "air64-apple-macosx26.7.2": 6, "air64_v24-apple-macosx12.0.0": 1},
  "direct_stages": {"vertex": 44, "fragment": 143, "kernel": 3762, "visible": 6264, "type_3": 75, "type_5": 1085, "mesh": 0, "object": 0},
  "embedded_stages": {"vertex": 253, "fragment": 9123, "kernel": 432, "visible": 1908},
  "instructions": 12893002,
  "call_resolution": {"air": 503441, "other": 337710, "unresolved": 8723}
}
```

| framework | 文件 | 模块 | 直接导出 | 嵌入导出 |
|---|---:|---:|---|---:|
| QuartzCore | 1 | 180 | vertex 37，fragment 119，kernel 24 | 9,400 |
| SkyLight | 1 | 31 | vertex 7，fragment 24 | 0 |
| CoreUI | 1 | 1 | TYPE 5 共 17 | 0 |
| CoreImage | 15 | 3,258 | visible 1,819，kernel 360，TYPE 3/5 各 75/1,068 | 2,316 |
| MetalPerformanceShaders | 7 | 7,823 | visible 4,445，kernel 3,378 | 0 |
| WebKit | 0 | 0 | 未找到独立文件，无法据此判断运行时着色器 | 0 |

统计口径为每文件内按 SHA-256 分别去重完整 MTLB 和解包的 BC，跨文件保留。FAT32 大端目录中的每个切片及普通文件都尝试定位结构有效的 MTLB 2.x，头版本计容器，VERS 前两个 UInt16 计导出，MODULE_TRIPLE 计模块。direct 表示切片或文件起点，embedded 为内部归档。QuartzCore 有 19 个切片，仅起点 MTLB 的 180 个导出与其 180 个模块对应。不能把另 9,400 个归档条目算作独立 shader。ci_filters 的 612 个 TYPE 5 共用一个模块。保留无明确阶段证据的 TYPE 3/5。TYPE 4 按 visible 分类，6/7 预留 mesh/object，后两种未采到样本验证。无原始 AIR 时报告错误，不猜测 GPU 机器码内容。

### 指令、调用和接口

FUNCTION_BLOCK 去掉声明、调试记录与 operand bundle，原始编号保留在 opcodes。按模块版本 2、类型表、局部参数和常量、SSA 结果、CALL 的显式类型和相对值 ID 反查 STRTAB。只统计解析到的 air. 直接调用，声明和字符串不算调用。未解析的 8,723 个中，CoreImage 的 ci_ubershader 和 ubershader_archive_bin 各 4,360，同文件各有 4,360 次 get_function_pointer_visible_function_table，提示存在间接调用，尚未逐条证明。另 3 个在 MPSNDArray。

| opcode | 静态次数 | @air.* 前十（按次数独立排序） | 调用点 |
|---|---:|---|---:|
| 20 LOAD | 2,062,518 | dot.v3f16 | 50,986 |
| 2 BINOP | 1,640,586 | write_texture_2d.v4f32 | 30,378 |
| 43 GEP | 1,614,786 | sample_texture_2d.v4f32 | 27,337 |
| 11 BR | 1,090,585 | wg.barrier | 26,345 |
| 3 CAST | 1,079,776 | is_uniform.i32 | 21,392 |
| 44 STORE | 909,097 | write_texture_2d_array.v4f32 | 21,388 |
| 34 CALL | 849,874 | sample_texture_2d.v4f16 | 17,045 |
| 27 INSERTVAL | 772,705 | fma.f32 | 16,203 |
| 16 PHI | 630,805 | fast_fabs.f32 | 14,215 |
| 28 CMP2 | 574,476 | is_uniform.i16 | 10,119 |

元数据统计 METADATA_NAME 与 MDString 字典出现次数，不能解释成参数引用次数。!air.vertex 44、fragment 143、kernel 4,068、visible 7,033、stitching_info 5,479。air.arg_type_name 11,292、arg_name 11,284、location_index 4,236、buffer 4,206、arg_type_size 与 arg_type_align_size 各 4,199、read 4,194、texture 3,379、sampler 2,720。参数属性按非返回、非函数 PARAMATTR_GRP_ENTRY 定义计数，enum.68 为 74,399，enum.11 为 48,233，enum.21 为 30,203，air-buffer-no-alias 为 14,934。数字沿用 bitcode 编号。

| 模块级信号 | 命中模块 | 判据 |
|---|---:|---|
| 纹理 / sampler | 5,125 / 4,016 | 类型、CI 标记或相关直接调用 |
| function constants | 2,136 | function_constant 等元数据 |
| threadgroup memory | 1,525 | 地址空间 3 指针或显式内存标记 |
| simdgroup | 1,001 | simdgroup 输入或 SIMD 内建 |
| atomic | 152 | 原子操作码或 air.atomic 前缀 |
| imageblock | 20 | imageblock 标记 |
| argument buffer | 16 | indirect_buffer 或 argument_buffer 标记 |

信号允许重叠，类型声明可能未使用。未做动态分支计数、可达性分析、应用内嵌资源或运行时编译采集。不能按总数推算桌面热度。比如 dot.v3f16 中 50,832 次来自 MPSNDArray。

### 实现优先级（设计建议）

- **P0 桌面出图**　MTLB 2.9、v28、FAT 选择、函数常量特化、参数位置/大小/对齐、vertex/fragment/kernel、SSA 控制流与 PHI、GEP/读写/向量转换、半精度和单精度采样、写纹理、混色及快速数学开关。以 SkyLight 31 模块和 QuartzCore 180 模块为逐函数清单。SkyLight 有 4,103 个 sample_texture_2d.v4f32 调用点。QuartzCore 的 16 个 imageblock 模块先明确标记未覆盖，若首帧使用则立即升为 P0。逐项比对像素和 alpha。
- **P1 合成与计算**　补齐 imageblock、可见函数表和 stitching、间接调用、threadgroup 内存与 barrier、simdgroup、atomic、argument buffer、数组纹理。验证 CoreImage 串联滤镜及 MPS 小矩阵的结果、同步与越界行为。缺实现时显式报错。
- **P2 长尾**　补 v24、稀有类型及尚未观测的 mesh/object 样本。建立新的 WebKit 实际负载证据后重排优先级。静态覆盖不能代替冷启动与 120 Hz 验收。
