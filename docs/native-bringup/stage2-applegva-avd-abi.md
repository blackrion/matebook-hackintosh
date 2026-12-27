# Stage 2a · 25G342 AppleGVA 与 ICL AVD ABI

**冷启实验的第一道额外门槛是 renderer 白名单。** GVA 在调用工厂前比较具体 ID。插件能被打开也可能收不到 Create。ICL 的 AVC、HEVC 共用上下文和提交接口。VAME 连接 AppleIntelMEClientController，不能把 VAME 当作运动估计或 VEBox 后处理驱动。

## 样本与复核方式

2026-12-27 本机 sw_vers 26.7.3 / 25G342，Darwin x86_64，小端。下表前缀直接拼接后文六位十六进制地址，D/M 为独立文件 VM 地址。均未加 ASLR slide。

|简称|映像|地址前缀|dwarfdump --uuid|
|---|---|---|---|
|G|PrivateFrameworks/AppleGVA.framework/Versions/A/AppleGVA|7ffa0c|CC4FCC4C-C670-3359-A682-BCBAEA945214|
|V|Frameworks/VideoToolbox.framework/Versions/A/VideoToolbox|7ff815|4D2D150C-A1D1-32EC-A6A8-13644471BE15|
|D|AppleIntelICLGraphicsVADriver.bundle|无|0BF8E2A8-8F93-30DA-8366-3071828F257A|
|M|AppleIntelICLLPGraphicsVAME.bundle|无|84FE96C7-90D8-31A9-9F99-08842E6E95D1|

G/V 用 ipsw dyld extract 从 /System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h 按 map 中 /System/Library 下完整路径提取。D/M 取 /System/Library/Extensions 下 Contents/MacOS 同名文件。nm -gU 定入口，xcrun llvm-objdump --macho -d --no-show-raw-insn 查调用，遇对齐填充从已知函数入口用 -d --start-address 重新解码。xcrun dyld_info -fixups 读 vtable 的 rebase 值，不能直接把磁盘链式指针当地址。

提取的 G 有错误 stub 注释。只读加载系统框架，以 AVFPixelProcess_Create 减 7ffa0c57cf40 计算 slide。对 ff 25 disp32 取下一条地址加有符号位移，解引用后 dladdr 核名。对 RIP 相对 lea 同法取 C 字符串或 CFString 常量的 +10 指针。实核 G 64203c=dlsym、641e6e=IORegistryEntryCreateCFProperty、641e8c=IORegistryEntrySearchCFProperty、641cee=CFGetTypeID、641ca6/641c9a=CFDataGetTypeID/GetBytes、641cfa/641d00=CFNumberGetTypeID/GetValue、641d60/641d66/641d5a=CFStringGetCStringPtr/GetLength/GetCString。下文结构名均为本地描述，偏移与指令常量默认十六进制，plist 数字为十进制。

## 工厂、生命周期与失败路径

G 5a0d5e → PluginConnect 59f533。59f5a5–b6 检查路径再打开。59f6d6/dd 和 59f6f0/f7 依次解析 AVD_CreateAVDAccelerator、AVD_DestroyAVDAccelerator，结果存插件记录 +438、+440，句柄在 +430。**这些不是返回表的偏移。**

按寄存器重建的 C11 声明如下。EAX 只证实 32 位，G 59f91a 用 %d 记录，源码的 signedness、const 与 typedef 未核实。

```c
int32_t AVD_CreateAVDAccelerator(avd_table **out, const avd_input *in, avd_info *info);
int32_t AVD_DestroyAVDAccelerator(avd_table *table);
```

- G 598bfe–598c36 传 &session[+198] 和 session+70 给 59f7a6，59f7bf/c2 保存，59f832–840 建输入，59f8db–59f90e清输出、准备 0x128 字节信息区，RDI=out、RSI=栈上输入、RDX=info，call *438。59f916–944 要求 EAX=0 且 *out 非空，失败在此分支保留包装层错误 0xa，成功用插件 +428 重写 info[0]。5a01ab–1dd 同样双检。5a0470–4a7 预填 renderer 后调用，随后只查 *out。故失败必须清指针。G 5a105d–72 将表本身放入 RDI 调 Destroy 后清 EAX，5a1092–a5 也丢弃返回。
- D 29bff–29c16 保存三个参数，立即写空 *out。29c1d–59 分配 0x88 表和 0x38 私有区，分配失败返回 7。29c5c–70 拷贝输入前 0x28 字节。29c75–8e 扫 +10 的 32 位 mask，私有区 +28 存最高置位索引加一，全零时保持零。29c97 调 29dbe 构建能力，失败透传 EAX 并释放。29d70 发布表，29d77–da8 写 info，29dac 返回 0。D 未在入口保护空 out，不可拿诊断桩空参测试调用系统驱动。
- D 2a194–1e3 空表返回 5，非空时按需清理 private+30，再释放 private 与表。子清理非零映射 5，否则 0。即使返回 5 也可能已经释放。M 579–57f、5c7–607、6cc、742–771 同样三参，127c–12b8 单参，空表路径置 5。M 的其余错误全集未核实。

|区域|已核实访问|依据|
|---|---|---|
|input +08 / +10|服务句柄数组指针 / 32 位有效位图。驱动选择值为 i 时测 bit i，检查 i 小于上述上界，再取非零 uint32 服务。选择值 ffffffff 另走 IntelAccelerator 名称匹配|D 1274e–1280d、29c75–8e，G 59f804–840|
|info +00/+04/+08|ICL 写 01080080、0、能力指针。M 写 01081001、0、其私有能力指针|D 29d73–8b，M 746–74d|
|info +10/+14/+18/+1c|三个 32 位数 4、9、0，含义未核实。D 写 16 字节 IntelGVADriver 前缀，M 写 AppleIntelMEVA 1.0 延至 +2e|D 29d8f–da8，M 751–771|
|能力 +00/+10|写 3 和 0x24。前者与三条引擎记录吻合，后者被上下文匹配循环用作计数|D 29df3–29e6e、1357c–135ed|

## 接口表与命令

D 29cbd–29d69 逐对执行 lea disp32(%rip),rax 和 mov rax,offset(r14)，以下目标取 **mov 地址 + 有符号 disp32**。例如 29cc4−170a3=12c21。表首是私有指针。常规参数依次为 RDI、RSI、RDX，表并非默认 this。G 598c36–68、598c87–96 证明 session+198 是表，+1a0 是 driver。另一组调用以 +10/+18 保存这对指针。M 6d0–73b 的本地 C++ 符号补充同槽语义，不能据此推导 D 的完整源码类型。

|表偏移|D 写入点 → 目标|调用侧及已证实用途|
|---|---|---|
|00|29c59 → private|D 2a19c 取回|
|08|29cc4 → 12c21|G 598c52–68 CreateDriver(&driver, {u32 selector, +8 table}*)，EAX 非零失败。D 12c2c–3b、12d20–3e|
|10|29ccf → 13355|G 598c93 DeleteDriver(driver)|
|18|29cda → 1350c|G 59b7f7–849 CreateContexts(driver, init*)，检查 EAX 和 init+8 的非空指针|
|20|29ce5 → 14c54|G 59b945–56 DeleteContexts(driver, {u32 count, +8 ptr}*)|
|28|29cf0 → 14d6c|G 599d27，D 14d79–14dca 将请求 +0/+4/+8 与能力项 +0/+8/+10 比较，完整用途未核实|
|30/38|29cfb → 14f70 / 29d06 → 15021|G 599e2f、599eb8。D 14f80–15016 原始缓冲分配要求类型 0 或 5、+c=72617762、+10=1，+14 数量、+18 指针数组。释放取 ESI 类型|
|40|29d11 → 1504a|G 59cd2f–3c，D 15055–84 匹配三元组，完整用途未核实|
|48/50|29d1c → 1512b / 29d27 → 15368|G 59d06d–84 传资源描述指针，59df87–92 传整数。D 1513c–5d、1536e–89 用类型减一索引，范围 1…27，含默认分支|
|58|29d32 → 154cc|G 59abe3–abfe Schedule(driver, commands*, outputs*)，非零报错，D 1566b 自称 Gen75IntelGVAScheduleAVDCommands|
|60|29d3d → 1568b|G 59af79–afb8 查询事件列表，D 15716–79 分等待和测试|
|68/70|29d48 → 157bd / 29d53 → 15ae5|上下文参数 set/get，M 713–725 的第二参为 AVD_ContextParamList*|
|78/80|29d5e → 15b3f / 29d69 → 15d91|驱动参数 set/get，G 59a389–39d，D 15d72、16063 自报名称，M 729–73b 第二参为 AVD_DriverParamList*|

### 上下文选择与二级虚表

D 13535–43 取 *init，读其 +0 的 u32 数量、+8 的描述指针数组。135e0–1361c 先匹配能力，13826–42 按描述 +0 的 u32 kind 与 +8 的 u64 variant 分派。下表仅列能交叉定位的分支。D 155df–15611 从 command+18 取 context，调用其虚表 +28，三参为 context、command、输出指针槽。**这个 +28 与顶层 +28 不同。**

|路径|kind / variant|分派、构造与错误字符串地址|vptr → +10 初始化 / +28 命令|
|---|---|---|---|
|AVC 解码|1 / 200|13917、13aaf–d1、1411d → 2019b0 → 201860，20187d 写表，1416f → 14bb4|794af8 → 201b50 / 203ce0|
|AVC 解码另一路|80 / 2|1385f–9b 同一构造，138fd → 148bd|同上，适用条件未核实|
|AVC ENC|20 / 40|13856、13a22、13ee8 → 223a50 → 2237e0，223800 写表，13f22 → 14b7e|7950e8 → 224270 / 228240|
|AVC PAK|20 / 80|13a2c、13fbb → 228520 → 228320，228340 写表，13ff5 → 14b63|795168 → 228730 / 22c2c0|
|HEVC 解码|1 / 800|13d6d–73、141a3–aa 在 driver+aaa4 不等于 1 时转 146de，146ee → f5d0，f5de 写表，1471a → 14adb|78ac78 → f712 / 20710|

D 139f4–13a0c 的 kind 20 分支将 +20/+24 当作宽高，上限 7680×4320，超出跳 147d9。13bdf、13c4b → 14b48 另见 4000 的 AVC VME。上述是候选分支，不证明每一帧都要顺序执行 ENC、PAK 或 VME。

### 提交、表面与状态

- D 154cc–154ff 读 RSI+0 数量、+8 命令指针数组。空 RSI 返回 5，空批次返回 0。1551c–155ab 对照已建 context，检查命令 +0、+8、+10，沿 +30 走链。155d7–15645 逐项取 RDX+8 的数组地址加 8×i 作为输出槽，子调用出错经 15664–89 返回 1，未匹配路径 1564d 返回 4。输出头 +0 的使用未核实。
- HEVC 的表面导入沿命令走。D 2073d 调 78ac78+38 → ff50，ff63–70 用 (command,1,800) 调 20804。20811–29 搜索 +30 链并返回命中项 +20 的 payload 指针。ffa8–ac 把 payload+10 指针存入 context+150。2079a 调虚表 +68 → 10070 → 100d6 → 100ea → 10125 → 10456。10533–41 将 driver+a150 的池和该表面传给 9029 AllocateTextureInPool，906a、909b 读 IOSurfaceGetID/GetPixelFormat，91f4 调 IOAccelResourceCreate，1055e/1059c 分平面查找。10567 明示 decoded picture buffer。AVC 同类 payload 的确切偏移未核实。
- 另有内部创建。D 1514f 跳表基址 152fc，类型 14（十进制）到 1515f → 15173 → 1a422。1a537 检查 0xe，1a617 IOSurfaceCreate，1a622 取 ID，1a62f 入池。不能据此把 +48 声明为通用外部 IOSurface 导入函数。
- D 1568b–15793 读 count 和 +8 数组，每项 0x18 字节。+0 为 event 指针，+8 为 engine，+c 非零时以 event+4 的 32 位值和 1000000（单位未核实）调 21486 → 2149b IOAccelVideoContextFinishFenceEvent。零时调 2145c → 2147d IOAccelDeviceTestEvent。+10 写状态，空事件、等待成功或测试非零写 1，测试零写 2，等待错误写 3。157a7 未识别引擎返回 6，157ae 特定错误 e00002c2 写 3 并返回 5。状态值不等于函数返回值。

### 引擎与 VAME

D 12d55/6a 建 IOAccel 设备和共享对象。12d99–12e18 通过 21174 → 2118b IOAccelContextCreate 创建下列上下文。12e71/7a/83 的失败文本依次为 main、media、vebox。156ab–1570e 把 status.engine 映射到 driver 字段。

|ID|D 能力记录|driver 偏移|创建类型|
|---|---|---|---|
|3ea|29e89–ac RenderingEngine|50|100|
|3e9|29f2f–5f MFXEngine|58|101|
|3eb|2a059–89 VEBoxEngine|60|102|

D 9de3 有 IOAccelVideoContextSubmitDataBuffers。D 自身有媒体编解码、VideoPostProcess（14879）、VPHAL（148f7）、VME 和 VEBox。MFX 对应 VCS、VEBox 对应 VECS 是功能映射推断，未核实实际 ring 路由、每种操作的物理引擎或 7D55 执行。

D 131e7–132dc 拼 VAME 路径，12c9e–12cec 有句柄才解析工厂。M 6ff–70e 将 +28…+67 清零，只装驱动、上下文与参数槽，11a5–120d 匹配并打开 AppleIntelMEClientController，d58、f46、1057、10f2、1268、13d4 调 IOConnectCallMethod。D 129ac–b3 的 SetContentKey 和 1492d–56 的 STR/ME 日志支持其为 ME 辅助路径。未核实全部服务职责。

## IORegistry 契约

系统和 KDK_26.7.3_25G342.kdk 的 System/Library/Extensions/AppleIntelICLGraphics.kext/Contents/Info.plist 逐文件 SHA-1 均为 85a7acba818c9bf6d7ce60e24d5d2ab871a121c7。下表是该 personality 的发布样本与消费者边界。数值型 CF 对象按值读取，字符串和字典没有原始整数字节序。没有证据将字符串版本解释为位图。

|键|样本与读取边界|
|---|---|
|IOGVACodec|CFString Gen11。V 861bb9–bc8 递归查，861c0f–12 缺失跳过。G 5a097f–a1 当前节点存在性检查，5a0d0b–45 再取并按 CFString 用编码 0x600 拷到 32 字节区，未见检查转换结果。|
|IOGVAEncoderRestricted|两个 plist 均缺失，发布类型和位定义未核实。V 861be4–1c1c 只测非空，R9D=0x42+4×present。即使 CFBoolean false 也会算存在。|
|IODVDBundleName|CFString AppleIntelICLGraphicsVADriver，无后缀。G 5a0a84–98 缺失跳转，5a0aa6–af6 先取直接 C 字符串，再按长度+1 转换，编码参数 0，5a0b34–4a 拼路径。|
|IOVARendererID|CFNumber 17301632 = 0x01080080。G 5a0c24–db 接受 CFData 取 [0,4) 原样复制（本机 80 00 08 01），或 CFNumberGetValue 类型 9，写 32 位 int。没有看到先验长度检查或利用转换返回值。5a0d4a–59 零值跳过。|
|IOVARendererSubID|两个 plist 缺失。G 5c9ed1–f5 所示分支要求主 ID 01040008，5c9f08–7d 同样接受四字节小端 CFData 或 CFNumber 类型 9。未核实其他分支、位定义和 ICL 默认值。|
|IOGVAHEVCDecode / IOGVAHEVCEncode|各为 CFString “2”。系统 AppleGVAHEVCDecoder、AppleGVAHEVCEncoder 的 Info.plist 对应 CMDependencies.IORegistryRequiredKey。V 85b9a9–d4 检查依赖字典类型，85b9dd–ba26 按键查 render ID 数组。85979c–b7 检查属性存在并可存字典，未见此处比较 “2”。|
|IOGVAHEVCDecodeCapabilities|CFDictionary。VTSupportedProfileArray 为 CFArray，成员 CFNumber 1、2、3。VTPerProfileDetails 为 CFDictionary，字符串键 “1”“2”“3” 各映射到含 VTMaxDecodeLevel=186 的字典。|
|IOGVAHEVCEncodeCapabilities|CFDictionary。同样结构，数组 1、2，字符串键 “1”“2” 各含 VTMaxEncodeLevel=183。顶层 VTQualityRating=80、VTRating=100。数值均为 CFNumber。|

两种能力键由插件 VTIORegistryCapabilitiesKey 指定。V 4853ed–543f、487552–75a4 分别取解码、编码 MetalRegistryID，调用 VTCopyIORegistryValueForKeyFromDeviceRegistryID，再按字典查值。V 884b04–7a 另取 MaxDecodeLevel、SupportedProfileArray、PerProfileDetails。未核实所有子项强制性、上限合法域或缺项降级规则。

G 59f844–8d9 对 ID 枚举筛选。01080000 加偏移 0、1、2、4、8、16、32（十进制，掩码 0x100010117），另接受 01080080。低段 01020000 加 0、2、4，01040002 加 0、2、6（掩码 15、45）。这是比较值集合，不足以给 ID 每一位命名，也不能推导新设备的合法 ID。不能由此认定自选 ID 可用或冒用 ICL 身份。其他工厂调用点需单独验证。

## 离线验收与后续 A/B

运行 `matebook14-native/tools/native-bringup/gva-abi/build_and_verify.sh`。脚本仅在 /tmp/gva-abi-build/run.XXXXXXXX 生成独立 bundle 和测试程序。C11、-Wall -Wextra -Werror，检查 plist、依赖白名单和恰好两个导出，再按绝对路径调用信任检查、dlopen 和 dlsym。诊断值为本地定义，未声称 Apple 预留。

本机 run.09OhxgCV 通过。路径检查 0，otool -L 仅 /usr/lib/libSystem.B.dylib，Create 返回 0xb8a9beff 且 out 清空，输入和 info 保持原字节，Destroy 返回 0xb8a9befe。没有让 VT 加载该桩。没有安装、写系统配置、调用真实驱动工厂或测量媒体性能。本机策略结果不能外推至 WebKit 或其他机器。

1. 先在隔离进程重放 renderer 比较和目录选择，记录每个入口的 ID 与拒绝位置。若独立 ID 无法到达工厂，先报告该阻断。不得冒充系统 bundle 或降低信任策略。
2. 另行授权的隔离启动环境中，A 保留缺键，B 只在原生加速服务同节点发布已验证属性与独立驱动名称。分别记录 VT 枚举、路径检查、映像加载、Create 到达及原始返回。对照包装层 0xa 与原始哨兵，不能单凭 VT 错误断定命中。
3. 各组用新进程先跑 AVC 双向，再分测 HEVC 解码和编码。记录应用是否预热 Metal、VT 内部枚举、进程与映像路径。HEVC 编码独立选路见[发现阶段记录](stage2-vt-discovery-truth.md)。桩仅验发现。真实实现另验 IOSurface 生命周期、fence、VCS/VECS 计数、逐帧像素和码流结果。白果对照未做。
