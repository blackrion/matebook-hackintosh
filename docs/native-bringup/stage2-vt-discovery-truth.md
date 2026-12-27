# Stage 2 · 25G342 媒体自动发现边界

**唯一值得继续做双向冷启实验的候选是系统 VT 已有的 GVA 编解码器 + 受信任的 VA 驱动。尚无一条路线在 7D55 上证明满足全部条件。** 先测 AVC，再拆分 HEVC 解码和编码。现有证据不支持承诺任意第三方 VA bundle 可加载、WebKit 可用或硬件已经执行。若要求连 VT 内部也不能枚举 Metal 设备，已找到的部分路径直接不符合。

## 证据范围与复核

2026-12-27，本机 `sw_vers` 为 26.7.3 / 25G342。下文地址为十六进制，DSC 使用未加 ASLR slide 的 VM 地址，独立 Mach-O 使用文件中 VM 地址。用 `ipsw dyld extract` 从 `/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h` 提取 macOS 映像，配合 `nm -nm`、`xcrun llvm-objdump --macho -d --no-show-raw-insn` 和 `dwarfdump --uuid`。同名映像选 map 中 /System/Library 下的完整路径。CFString 按 RIP 相对地址核对。提取版 AppleGVA 的间接符号表有多个索引 0，不能照抄反汇编注释。用本进程 AVFPixelProcess_Create 减去 7ffa0c57cf40 得 slide，沿原映像 stub 的 ff 25 disp32 解析指针并用 dladdr 核名。

| 映像 | x86_64 UUID |
|---|---|
| CoreMedia | 5B257039-4FC4-37F2-8E81-B310002CC57A |
| VideoToolbox | 4D2D150C-A1D1-32EC-A6A8-13644471BE15 |
| AppleGVA | CC4FCC4C-C670-3359-A682-BCBAEA945214 |
| MediaToolbox | B033D7ED-4AA7-3034-B0FA-C7A204D671E8 |
| MediaExtension | 0A118061-2A0B-317D-80FD-6EBC95C34641 |

复核了 b0ecdf4 探针留下的 /tmp/vt-discovery-live-build 产物及统一日志。live.jsonl 中 PID 17139–17143 范围内的四项结果为 xst1 -12906、avc1 强制硬编 -12908、列表 34/15 均未命中。创建时 nvmtl_loaded=false，枚举时为 true。live 的 log_unavailable=true，不能凭无事件排除 XPC。该目录是历史现场，可能被清理。本轮未安装、未修改系统目录或策略，未跑真实码流、浏览器会话或白果对照。

## 1. 显式注册报错和默认扫描有两套检查

**显式目录的 -17620 来自主可执行文件缺少证书链。** `log show` 过滤 process == "vt_discover_probe" 和 FigSecurityUtilities，10:23:39.953–10:23:40.328 的 PID 16799–16802 与 control.jsonl 对应，均为 `err=-17620 at <>:129`。本机 codesign 显示该 probe 未签名，stub 的 Signature=adhoc。不能混同两个对象。

- VTRegisterVideoDecoderBundleDirectory (7ff81585b76b) 和 VTRegisterVideoEncoderBundleDirectory (7ff815861893) 在 85b78e、8618b6 调同一校验函数 7ff81585b4ac。它检查 file URL、NSURLIsDirectoryKey、规范路径和 access(R_OK)，在 7ff81585b5c3 调 FigSecCopyOutmostBundleSignedWithSameCertificateAsCodeOfMainBundle。随后检查外层容器路径前缀和 /System/Library/PrivateFrameworks/ 特例。两个布尔输出均真才进入添加目录分支，返回 0 也可跳过添加。即使进入添加分支，解码 7ff81585b47b 的 1 + 4 × flag 和编码 7ff81586186b 的 3 均含下述 bit 0。
- CoreMedia 7ff80f81ccc0 缓存结果，7ff80f8c17eb–1805 经 CFBundleGetMainBundle、CFBundleCopyExecutableURL 进入 FigSecCopyOutmostBundleSignedWithSameCertificateAsCodeAtURL (7ff80f8c101e)。SecCodeCopySigningInformation 成功后取 kSecCodeInfoCertificates，7ff80f8c11c0 的 je 或 11d0 的 jle 在数组缺失或空时跳到 120e，1233 传 0x81，123c 传 0xffffbb2c 至 FigSignalErrorAtGM。另有 16ab、17c7 同码，对应证书数据无效或长度超 32 位，行号 152、155。证书可用时 12ef–13f4 构造 `certificate leaf = H"%@"`，1536 校验外层代码。行 129 错误经 1719、1430、1458、1721 回到 1612，保留已取得的容器并在 161c 清零返回状态。故该日志与注册返回 0 可以同时出现。

**普通扫描对 /Library/Video/Plug-Ins 启用独立的 Apple 代码要求。** 证据链如下，VT 地址省略 7ff815，CoreMedia 省略 7ff80f。

1. 解码初始化 85ca8e 给系统路径传 0，85caa0 检查状态，默认零分支 85d057–69 给 Library 路径传 1。85b04a 先检查可读性，85b0ac–cc 把该参数置于 FigRegistryAddSearchPathWithOptions 的 bit 0。编码 8619d8–f3 添加两个路径，8617c5–d4 对二者均置 bit 0。
2. FigRegistryAddSearchPathWithOptions 7a0193 → registryCacheAddPath 7a0324 写 path+0x10。registryCacheProcessBundle 7a0cb7 取值，0cba 读 CMClassImplementations，0cf5 取 bit 0，0d27 存至 bundle 记录 +0x14。figRegistryAddResultItem 7a1b92 检查此位，1bb9 取 bundle URL，1bde–1c32 构造 SecRequirement 并调用 SecStaticCodeCheckValidity(flags=4)，默认失败走 1c79 → 1d3d 跳过结果。检查发生在纳入结果时，早于工厂调用。
3. 取 CoreMedia 的 _kFigRegistryAppleCodeSignRequirement (7ff80f923110，0xc8 字节)，用 `csreq -r req -t` 解码，按逻辑分组如下。

```text
anchor apple
OR (anchor apple generic AND info[CFBundleIdentifier] = "com.apple."*
    AND certificate leaf[field.1.2.840.113635.100.6.1.9] exists)
OR (anchor apple generic AND info[CFBundleIdentifier] = "com.apple."*
    AND certificate leaf[field.1.2.840.113635.100.6.1.27] exists)
```

本机 `codesign -v -R="$(csreq -r req -t)"` 对历史 IntelXeVTDiscoveryStub.bundle 返回 3、提示 code failed to satisfy specified code requirement(s)，对系统 AppleGVAHEVCDecoder 和 Encoder 均返回 0。普通 Developer ID、开启 hardened runtime 或 ad-hoc 本身均不能满足此表达式。此对照验证 requirement，未跟踪历史 live 每一次目录访问。无需假设 XPC 沙盒拒读即可解释未入选，不能据此断言后续加载一定成功。

## 2. VT、AppleGVA 和驱动选择

本节 VT 短地址补前缀 7ff815。独立插件地址仅用于各自的二进制。

- VTDecoderXPCService 和 VTEncoderXPCService 的未定义符号分别包含 VTRemoteDecodeServer_XPCServiceConnectionHandler、VTRemoteCompressionServer_ServiceConnectionHandler。两者签名均有 com.apple.private.codec-registry 和 com.apple.security.cs.disable-library-validation，解码端另见 com.apple.developer.hardened-process。这些 entitlement 不取消上述 FigRegistry 检查，也不能保证调用进程、服务和 WebKit 权限相同。
- VT 内建 H.264 GVA 解码 ID 在 7ff81585cb45，编码从 7ff815861ba3 取 IORegistry 根，在 IOService 平面递归搜 IOGVACodec 和 IOGVAEncoderRestricted (861bc8、861bf3)。前者缺失时 861c12 跳过，后者参与参数选择。861c6b–7e 注册 com.apple.videotoolbox.videoencoder.h264.gva，FourCC avc1。VT 673ae4、6c57c3 指向 AppleGVA.framework，67390a/11、6c549c/a3 分别解析 AVFQTX_CreateMediaAcceleratorInterface 和 AVFQTXENC_CreateMediaAcceleratorInterface。
- /System/Library/Video/Plug-Ins/AppleGVAHEVC{Decoder,Encoder}.bundle 的 plist 中，CMDependencies.IORegistryRequiredKey 分别为 IOGVAHEVCDecode、IOGVAHEVCEncode，能力键对应追加 Capabilities，工厂分别为 GVACODEC_VTDecoder_CreateInstance、HEVCEncoder_CreateInstance。解码二进制 fbd、ea8–eaf 取 AppleGVA 和 AVFCODEC_CreateMediaAcceleratorInterface。VT 85b9a9–ba26 按依赖调用 VTCopyRenderIDArrayForIORegistryKey，空数组跳过该候选的设备循环。25eff9 调 VTCopyMetalDeviceArray，25f049 进入 8596bb，85979c 搜 IOService 属性。8589f6 可见 MTLCopyAllDevicesWithObserver。应用不预热 Metal 仍可能由 VT 内部枚举设备。
- AppleGVA（下列地址省略 7ffa0c）5a0935–48 通过 IORegistryCreateIterator("IOService", 1) 遍历，5a097f–94 搜 IOGVACodec（options=0），还有 IOPCITunnelled 分支。5a0a7f–90 在选中条目直接取 IODVDBundleName，5a0b34–4a 拼成 `N.bundle/Contents/MacOS/N`。5a0c24–d6 读 IOVARendererID，接受 CFData 或 CFNumber。另一路 5c9e00、5c9edd 读 ID 和 IOVARendererSubID。这里按属性选条目，没有固定 IGPU 名称或 IOPCIDevice/IOAccelerator 类匹配。5bb13e 的 IOServiceMatching 对象是 AGPM。未找到 IOVAEngine 被该链读取的证据。应先在真实加速服务同一节点验证属性，不应只挂在 PCI 父节点。
- PluginConnect 59f577–59f59d 用两个有符号相对偏移取目录，实读顺序为 /Library/GPUBundles/、/System/Library/Extensions/，59f5d6–e5 控制第二次尝试。未见 /Library/Extensions/。59f5a5 调 gpu_bundle_is_path_trusted，仅返回零才进入 59f5b6 的 dlopen。59f6dd、59f6f7 调 dlsym。映像含 AVD_CreateAVDAccelerator 和 AVD_DestroyAVDAccelerator，系统 AppleIntelICLGraphicsVADriver、AppleIntelICLLPGraphicsVAME 均导出这两个符号。导出名相同不足以证明接口表、代际或命令格式兼容。
- libsystem_sandbox.dylib 7ff81088f43b–68 调 rootless_check_trusted_class(path, "KernelExtensionManagement")，结果为 1 时再查 dyld shared cache。此处未见直接 SecRequirement。当前普通进程只读调用该函数，系统五个 AppleIntel*VA* 可执行文件、现役 NVMTLDriver 和临时 ad-hoc stub 均得 0。该机这项检查区分不了这些样本，不能外推到其他系统策略、沙盒、签名验证或 dlopen。
- **HEVC 编码独立核验。** AppleGVAHEVCEncoder 二进制 93c3 调 IOServiceNameMatching，9428/9442/945c 搜属性，含 IntelAccelerator、IOGVACodec、IOGVAHEVCEncode、IOVARendererID。99d3 可见硬编码 AppleIntelICLGraphicsVADriver 相对路径，8b92、8be8 检查信任，8c02 调 dlopen。不能假定改 IODVDBundleName 就能让它选任意新驱动。没有证据证明 7D55 可复用 ICL 二进制。
- **当前实机** `ioreg -lw0` 显示 GFX0@2 (IOPCIDevice 0x1000002e9)，子节点 IntelXe 0x100000319、NMXAccel 0x100000572。该树未见 IOGVA*、IODVDBundleName、IOVA*，NMXAccel 有 MetalPluginClassName=NVMTLDevice 和 MetalPluginName 指向 NVMTLDriver。缺少 GVA 入口条件与当前硬编失败一致，尚未证明补齐属性就能执行。

## 3. MediaExtension 的枚举范围与 WebKit

CoreMedia 的 FigExtensionKitController 有 initForExtensionPoints: (7ff80f7f6da1)、refreshExtensions: (7ff80f7f7076) 和 listForExtensionPointName: (7ff80f7f740b)。7ff80f7f7a4a/58/63 对应 com.apple.mediaextension 下的 videodecoder、rawprocessor、formatreader。MediaExtension 导出 MEVideoDecoderReadyForMoreMediaDataDidChangeNotification、MEFormatReaderInstantiationOptions、MERAWProcessorPixelBufferManager 等。未发现 videoencoder 扩展点或对应 MEVideoEncoder 路由。

| 主体 | 25G342 证据 | 支持的结论 |
|---|---|---|
| VT | VTRegisterProfessionalVideoWorkflowVideoDecoders 7ff81526458f 添加专业目录、Rescan，2645ff–264630 传 videodecoder 给 FigEXCopyExtensionList 并遍历。另一次 FigEXCopyExtensionList (6097c8) 用 rawprocessor。484581、85de7e 检查 FigEXIsExtensionEnabled | 专业注册可枚举。检查已知扩展是否启用不能证明普通会话自动枚举。VTRegisterProfessionalVideoWorkflowVideoEncoders 的 487696–76b7 添加专业目录，没有对应 ME 编码枚举 |
| QuickTime Player | 主二进制 1000024e2 直接调用 VTRegisterProfessionalVideoWorkflowVideoDecoders，1000024e7 调 MTRegisterProfessionalVideoWorkflowFormatReaders | 存在应用显式注册，用户无需自行调用。未跟踪每次冷启是否经过此调用点 |
| MediaToolbox、AVFoundation、AVFCore | MediaToolbox 7ff8160c4ff0 调 FigEXCopyExtensionList，其 7ff8160c4fe6 加载的参数实读为 com.apple.mediaextension.formatreader。AVFoundation 提取映像无符号，AVFCore 未见专业视频解码注册导入 | 格式读取器发现不能推出解码器发现。未证实普通 AVFoundation 客户端自动注册 |
| Safari、WebKit、WebCore | 检查 Safari 主程序与 DSC Safari、WebKit、WebCore 的导入和字符串。WebCore 可见 initVideoToolboxVTDecompressionSessionCreate、VTIsHardwareDecodeSupported，未见专业解码注册名或 videodecoder 扩展点 | 无普通网页自动枚举的正证据。静态阴性不能排除间接调用、其他服务或动态路径 |

MediaToolbox 7ff8167456ea、7ff8167462a9 的调用目标是 MTRegisterProfessionalVideoWorkflowFormatReaders。未用安装 ME 扩展的 A/B 实测，以上不把符号缺失当成运行时禁止。

本机 WebKit.framework/Resources 中 com.apple.WebKit.GPUProcess.sb 第 271–305 行涉及 IOAccelerator、IOAccelerationUserClient 和条件式方法过滤，336–337 允许读取 /Library/GPUBundles，395–396、484、491、523–525 限定读取属性，列出 IODVDBundleName、IOGVA 前缀、IOVABundleName、IOVARendererID/SubID。com.apple.WebProcess.sb 第 424、589、596、627–629 行也有相关规则。可读文件与属性不保证可映射执行、可打开自定义 UserClient 或可发任意 selector。未证实历史失败由沙盒造成。

## 4. 选择与最小可证伪实验

| 路线 | SSV 保持完整时的第三方入口 | 普通进程不预热 | 编解码 | WebKit |
|---|---|---|---|---|
| /Library/Video/Plug-Ins | 可扫描，默认 Apple requirement 拦截现有 stub | 现场未命中 | 两向都受限 | 无法用该 stub 验证 |
| 系统 GVA + VA | 有 /Library/GPUBundles 查找和路径信任检查 | 系统候选可按属性出现，部分依赖 VT 内部 Metal 枚举 | AVC 双向优先，HEVC 分开验证 | 有部分明确许可，端到端待测 |
| MEVideoDecoder | ExtensionKit 扩展点 | 仅确认专业注册路径 | 解码，无编码入口 | 未证明普通网页枚举 |

**下一轮按以下顺序止损。** 不改 SSV、不放宽签名或沙盒、不替换 Apple 同名文件、不伪造 ICL 设备身份。以下涉及实验引导和部署的动作须另行授权，本轮未执行。

1. 先在隔离的实验启动环境建立 A/B。A 保留缺键基线。B 使用原生 IOAccelerator 服务，在同一个节点发布与真实实现相符的 IOGVACodec、独立名称 IODVDBundleName 和可核实的 renderer 数据。先从匹配系统驱动与硬件对照确认类型、值和接口表，不猜代际常量。仅在能实现接口并通过现有信任策略时，将独立 VA 测试 bundle 放在 /Library/GPUBundles。先用受控工厂返回唯一错误，记录 PID、进程路径、映像路径、入口和时间。若接口不明或命名被固定，停止该方向，单列失败点。
2. 每组每方向至少三个新进程，第一项操作直接用有效 SPS/PPS、IDR 和真实 NV12 IOSurface 创建 AVC 强制硬解或硬编会话。无 VTRegister*、无预枚举、无应用 Metal 调用。另起进程采集列表、候选 ID、IORegistry 快照和 dyld 映像。分开记录 VT 内部是否加载 Metal、XPC 是否已热、工厂 PID 和返回值。B 独有的正确工厂事件才证明路由。再按 HEVC Decode/Encode 分开加已实现的能力键，用 VPS/SPS/PPS 重测。不能从 AVC 推出 HEVC。
3. 通过发现后，替换测试工厂为原生 VCS 实现，按实际处理需求验证 VECS。检查依赖及进程映像无 FFmpeg/Vulkan，硬件属性为真，逐帧关联提交、引擎完成计数、fence 与 IOSurface，校验解码像素及编码回读。采集首帧和稳态延迟，软件回落、挂起、错误帧均失败。单凭列表、工厂或 GPU 总负载不签收。
4. 用相同素材在新 Safari 会话分别测网页视频和 WebCodecs 可用方向，关联 GPUProcess、VT 服务和 VA 日志，保留沙盒拒绝记录。另用已启用的唯一 FourCC ME 解码扩展，对照普通 VT、显式专业注册、AVFoundation、QuickTime 与 WebKit。逐项区分发现、实例化和首帧，只有普通进程及目标沙盒真实成功才能签收。
