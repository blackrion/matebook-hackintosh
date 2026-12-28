# Tahoe 25G342 x86_64 接入证据

取样机为 FLMH-XX-PCB。系统 Extensions 提供 plist，本机这三个包在系统目录没有独立的 Contents/MacOS 可执行文件。下列符号和地址来自匹配 KDK 的 x86_64 切片，地址为链接地址。verify.py 固定三个 UUID，核对系统与 KDK 的 641 字典、导入名和虚表。

## 匹配与报告分属两层

只读复查命令如下。只记录属性和描述符，未采集动态触摸包。

```sh
ioreg -r -n TPDX -lw0
ioreg -r -n VoodooInputSimulatorDevice -lw0
P=AppleTopCase.kext/Contents/PlugIns
K=/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk/System/Library/Extensions
for E in /System/Library/Extensions "$K"; do
    plutil -extract 'IOKitPersonalities.Mac SPI MT - TopCase - 641' xml1 -o - \
        "$E/$P/AppleTopCaseDriverV2.kext/Contents/Info.plist"
done
for F in AppleMultitouchDriver IOHIDFamily "$P/AppleTopCaseHIDEventDriver"; do
    B="$K/$F.kext/Contents/MacOS/${F##*/}"
    nm -arch x86_64 "$B" | c++filt | grep -Ei 'multitouch|digitizer|appendChild|dispatchEvent'
    otool -arch x86_64 -tvV "$B" | less
done
```

现役分支为 VoodooI2CMultitouchInterface → VoodooInput → VoodooInputSimulatorDevice → IOHIDInterface → AppleMultitouchTrackpadHIDEventDriver → AppleMultitouchDevice → AppleMultitouchDeviceUserClient。模拟 HID 的 Transport 为 I2C。各查系统和 KDK 的 52 项，provider 全为 IOHIDInterface，其中 32 项要求 FIFO，18 项指定 VID 1452，2 项指定 VID 76。

* 641 项的匹配条件为 IOProviderClass=IOHIDInterface、VendorID=1452、ProductIDArray=[641]、DeviceUsagePairs 含 page 1 / usage 2。未限定 Transport。IOClass 指向 AppleTopCaseHIDEventDriver 插件内的触控板类。TrackpadEmbedded、MTEventSource、BuildAMDWithMTInit 都为真。不能把这套静态筛选条件当作 start 成功的充分条件。
* 下游 AppleMultitouchDevice 才看到 `MT Built-In` 为真、`Multitouch ID` 为 339738624、`Sensor Surface Width/Height` 为 11760/6959、Columns/Rows 为 30/22。没有在该匹配字典看到 `MTBuiltIn`、`Sensor Dimensions`、`Multitouch ID` 或 `ReportDescriptor` 约束。
* ioreg 的模拟 ReportDescriptor 具有 ID 2 鼠标、ID 0x3f 的 16 字节输入和末尾 `06 00 ff 09 0c a1 01 06 00 ff 09 0c 15 00 26 ff 00 85 44 75 08 96 6b 05 81 00 c0`，即 vendor page 0xff00、usage 12、ID 0x44、1387 个 8 位输入。此处为容量，不代表动态帧实际长度。
* AppleTopCaseHIDEventDriver 引用 AppleMultitouchHIDEventDriverV2 的 get/setMultitouchReport、handleInterruptReport。AppleMultitouchDriver 的 V2::handleInterruptReport (0xfb9c) 在 0xfbc7 保存报告 ID，0xfc65 有前置检查，0xfcb0–0xfcce 以 ID−0x28 对 0x100010038000203 测位，另接纳 0x73–0x76。0x44 命中，4 未命中。0xfcd0 路径传缓冲区与长度。另见 AppleMultitouchDevice::handleTouchFrame (0x31de)。这些证据无法确定 MT2 逐指位域、特性请求应答或最小握手。不能只改 VID/PID、补零后调用 IOHIDDevice::handleReport。

## 可构造的通用事件

IOHIDFamily 的 parseDigitizerTransducerElement 在 0x6376f–0x63787 将 usage 0x22 归为 type 2。digitizerEvent (0x2b462) 接收时间、index、type、range、buttons、六个 int 和 options。0x2b4e0 写事件类型 11，0x2b511–0x2b566 写 index、type、按钮和转换后的 X/Y。handleDigitizerCollectionReport 在 0x68064 创建 index 0、type 2 的父事件，0x68080 标记 0xb0016，0x683ba–0x6840a 汇总 range、变化掩码、touch 等字段。createDigitizerTransducerEventForReport 在 0x69213 创建子事件，0x69239 写 0xb0009，0x6924b–0x692aa 组合 range/touch/位移变化位 1/2/4 并写 0xb0007。appendChild 位于 0x2bdd4，IOHIDEventService::dispatchEvent 位于 0x23838。

本实现采用一帧一个父事件，index 取硬件 ID+1，父坐标取有效触点均值，触点离开保留末次位置。按键放在父事件，扫描时间用于排序，派发时间取 mach_absolute_time。未报告的压力、倾角置零。上述映射属于本项目策略。私有调用仅绑定该切片的符号，未重建私有类布局。导出和主机调用序列可验证，真实对象生命周期、客户端消费和手势识别尚未验证。通用事件不会提供 641 所要求的 IOHIDInterface 身份。

## Stage 4c · 0x44 的内核转发和实际解析

证据分为两层。仅凭指定的 KDK 和系统 kext 无法签收逐字节解析。以下额外追踪了 KDK 包内插件直接链接的本机 25G342 MultitouchSupport。没有使用其他驱动源码或录制触点。本文的 MT2 指本项目选用的 0x44 路径帧子集，未证实某台 Apple 设备固定发送这个长度。

* AppleMultitouchDriver x86_64 UUID 26A716E7-84A3-300E-A09A-706C1FCB85A2。0xfcb0–0xfcc6 的位图第 28 位为 1。0xfcda–0xfcf5 经虚表 +0x8d8 转交原指针和长度。0x31de → 0x320f → _handleTouchFrame (0x3226) 在 0x331b–0x335b 仅特判 0x60/长度 2 和 0x50。0x34c4–0x34d2 转给 UserClient::enqueueData (0x9506)，0x9568–0x956e 仍传原缓冲区和长度。
* KDK 包内 MultitouchHID x86_64 UUID 558354FC-ABAD-335C-A092-B33E985F1201。0x24fd6、0x25022 向 MultitouchSupport 注册触点和头回调。MTTapDragManager::isAnyPathTouching (0x39b2a) 在 0x39b4d–0x39b57 检查 MTContact+0x14 减 3 后无符号小于 2，即阶段 3、4。0x39b5f 的 96 字节步长属于回调对象。
* 复查现役 IOHIDInterface 和 AppleMultitouchTrackpadHIDEventDriver 两层均有 1452/641、用途 1/2。下游 AppleMultitouchDevice 还见 Endianness=1，Sensor Surface Descriptor 为 f02d00002f1b000044e352ffbd1ee426，尺寸、行列和 Multitouch ID 与上文一致。这些下游值没有出现在 641 的匹配要求中。

复查用户态解析器可在 native-input 下执行以下只读提取，输出仅留在忽略的 build 目录。

```sh
D=/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h
ipsw dyld macho "$D" MultitouchSupport -x --output build
dwarfdump --uuid build/MultitouchSupport
otool -tvV build/MultitouchSupport | less
```

以下地址统一加 0x7ff815000000。MultitouchSupport UUID 0888D0F6-4D57-3D4A-90BF-327662E632EA，__TEXT 0x216000。mt_ProcessMultitouchFrame (0x2224f3) 先处理设备另列的外部消息，正常分支 0x2225bd 读首字节，0x2226a3–0x2226b7 对 ID−0x43 < 3 调 MTParse_BinaryPathOrImage (0x22722f)。0x2229e1–0x222a11 位图 0x10000e03d 的第 32 位选中 0x44，进入 mtalg_ProcessPathFrame。下面的表按 Endianness=1 小端解读。

|头偏移|读取依据与编码选择|
|---|---|
|0、1|0x22702f–0x22703e 读 ID 和序号，0x2228b0–0x2228de 扩展 8 位序号。每次成功交付后加一。|
|2、3|0x227042–0x22704e 读头长和版本。0x2270d2 要求头长至少 22 才取路径字段，0x22710c 对版本 ≥2 取 +20。选 22、2。|
|4–7|0x227056–0x227067、0x227212 读 u32 时间。0x22d385 除以常量 1000.0 (0x233ce8) 转秒。将 GXTP 100 µs 差值累加并保留余数，长间隔用主机时间，按 u32 毫秒回绕。0x22282e 检查倒退，跨回绕时系统算法可能重置。|
|8–11|0x227088–0x22709d 读四字节，+10 的位 2、3、7 在 0x2271b4–0x2271d9 单独提取。+11 位 1 影响坐标裁剪 (0x22d4cb–0x22d4e6)。未证实手势标志，均清零。|
|12–15|0x2270a0–0x2270cd 两个 u16，前者语义未定，后者为图像长度。均为零。|
|16、17|0x2270e5–0x2270f0 直接读取记录数 N 和步长 S。0x227288–0x2272b1 要求 N≤32 且头长+图像长度+N×S≤实收长度。N 含本帧释放，最多 5 新加 5 旧。|
|18–21|0x2270f3–0x227133 两个 u16，未校准，置零。头长 ≥24 和 ≥25 可另读 +22 和 +24，当前省略。|

**机械按键独立传递。** 0x2271a2 清 ESI，0x22720a 将零写入解析结果 +0x34，0x22296d–0x222975 用它通知按钮回调。不能据此给 0x44 指定点击位。现役 HID 描述符 ID 2 含 3 个按钮位、5 位填充、相对 X/Y 和 4 个填充字节。MTParse_HIDMouseReport (0x227a3e) 读取 +1，0x222e0f–0x222e18 传递按钮。编码器另给 8 B 的 ID 2 报告，+1 位 0 表示左键，buttonChanged 指示边沿。V2 的上述多指位图不接收 ID 2，需独立鼠标集合消费。未验证实机点击路由。

### 路径记录

0x2272cb–0x227312 以头长+图像长度+i×S 定位。S≥20 时读基础字段，S≥22 时读密度，较短的基础记录会调用 ComputeContactDensityFromRadii。选择 S=22，避免推算缺失的传感器量。0x22741e–0x2274a7 按 S≥24/26/28/30 追加四个 16 位量，语义未全部核实。0x2274b4 的 30 B 是解析后内存步长。mt_ForwardBinaryContacts (0x22d2fc) 从解析结果 +0x74 取记录，0x22d4e6 调 mt_FillMTContactDirectFromBinary (0x22ced0)。

|记录偏移|用途和证据|
|---|---|
|0、1|0x22cf0f–0x22cf41 对应 ID、阶段。0x22d438–0x22d455 按 1–31 选槽，用 GXTP ID+1。MTGetPathStageName (0x229433) 本机查询 0–7 依次为 NotTracking、StartInRange、HoverInRange、MakeTouch、Touching、BreakTouch、LingerInRange、OutOfRange。选择 3→4→5，随后移除。GXTP 无独立悬停测量。|
|2、3|0x22cf44–0x22cf51 分别写入 MTContact +0x18 的 u8 身份和 +0x1c 的 i8 手别，见下节。|
|4–7|0x227319–0x227342 读两个 16 位量，0x22d047–0x22d0aa 有符号扩展、裁剪、除 100 得 mm，并按边界归一化。|
|8–11|0x22cfb0–0x22d00c 处理有符号速度对。|
|12–15|0x22d02e–0x22d043 无符号双轴除 100。0x228e9b 读取长轴。|
|16–17|0x22d011–0x22d029 有符号角度乘 π/32768，0x228e3c 转角度。|
|18–21|+18 在 0x22cf65–0x22cf79 除 256 写 MTContact+0x30，0x229188 将它作为判活的充分条件之一。+20 为密度通道 (0x2273d6–0x227415)。未证实独立压力标定，不能把 Confidence 当压力。|

传感器描述符在 0x218c2a–0x218ca8 读取，0x21a44c–0x21a464、0x21f97d–0x21f9ab 传入初始化。0x21fa5b–0x21fa6f 用 pshuflw 0x72 把末尾四个 i16 重排为右、左、上、下。现役范围 X −7356…7869、Y −174…9956，和物理尺寸分开。项目选择 GXTP X 正向、Y 翻转并四舍五入到这个范围，未核实真机轴向。Boot #4 的未测量字段均为零。Boot #5 的二值代理与速度见下节。没有合成手势位。

tests/mt2.cpp 按加载映像 UUID 和导出符号偏移锁定地址，仅对进程内合成缓冲调用上述路径、触点和鼠标解析函数。比对头、所有记录、阶段和归一化坐标。无设备句柄、注入或驱动调用。该测试不能证明特性握手、连续手势、物理压力或真实加载成功。

## Boot #5 · 身份、运动过滤和轻点强度

以下均为本机 25G342 x86_64。框架地址仍加 0x7ff815000000，插件与 KDK 内核地址均为各自映像偏移。旧驱动在本轮只读快照中已累计 2163 次成功、0 次失败。它没有历史触点记录，不能由 2033 次或 2163 次 handleReport 成功推导出任一非空帧。可复现的是旧编码对**非空移动帧**的系统库行为。

### GXTP7863 原始报告

tests/Descriptor.inc 读取 665 B descriptor.inc 的 HID 短项，按 Usage Page、Usage、Report Size/Count 和 Input 属性展开，再按描述符写位并交给生产解码器。去掉 I²C 两字节长度后，ID 4 占字节 0。五个槽的起始位 B = 8 + 40 × i（i = 0..4）。

|含 ID 的位偏移|宽度|Usage 与意义|
|---|---:|---|
|B、B+1|各 1|0x0d:47 Confidence、0x0d:42 Tip Switch|
|B+2、B+4|2、4|常量填充、0x0d:51 Contact Identifier 0..15|
|B+8、B+24|各 16|0x01:30 X 0..3684、0x01:31 Y 0..2176，小端|
|208|16|0x0d:56 Scan Time，字节 26..27，100 µs|
|224|8|0x0d:54 Contact Count，字节 28，逻辑上限 127，本报告实际仅五槽|
|232、233|1、7|0x09:01 Button 1、常量填充，字节 29|

Gxtp7863Report::decode 的位序与上述布局一致。count 是报告槽数，不能直接当成有效接触数。MtAdapter 要求 tip 且 confident，过滤面积 ≥300 mm²（本描述符没有面积字段，默认 0），新触点还受 250 ms 打字窗口和边缘 2 mm 内移动不足 1 mm 的限制。MT2 模式允许空帧，发送成功计数还包括鼠标边沿。未改动这些策略。

### 从报告到插件

* 复核 KDK AppleMultitouchDriver 的 0xfcb0–0xfcf5，0x44−0x28 命中 0x100010038000203 位图的 bit 28。0x34d2 进入 enqueueData，0x956e 经队列虚表 +0x130 转发。没有在这条内核转发分支发现按手指身份筛选。
* 框架解析头的字段见上表。0x22282e–0x22283b 对时间倒退重置算法，相等可通过。0x2271f4–0x227206 复制 +8..11 到解析对象 +0x49..4c，按 +10 低两位选择 6/8/12/16，另提取 bit 2/3/7。+11 bit 1 置位会跳过 0x22d064 的裁剪。当前头除 ID、序号、长度、版本、时间、数量和步长外保持 0。0x22d392 空帧跳到清理，0x22d3a9、0x22d3e4 区分精确记录，普通路径在 0x22d421–0x22d455 检查算法状态并选槽。0x22d531 清旧路径，0x22d54e 转 MTAlg_IssueContactFrameCallbacks。
* 0x22901d–0x22909b 要求设备非空、+0x1b0 启用，MTGetPathFrame 返回正数或设备 +0x778 为正才遍历非空回调。0x229112–0x229127 的内联收集允许 size > 0 或阶段 1..7，独立 MTContact_isActive 在 0x229184–0x2291a2 允许 size > 0 或阶段 1..6。两者均放行旧 3/4/5。
* 对 MTDeviceCreateList 中 ID 339738624 只读查询得到 parser type 1000、options 0x27、MTAlg_AlwaysNeedsVelocityCalculated=false（0x228cd6 读设备 +0x82）。插件 0x1750–0x179b、0x1830–0x183e 选 1000 的 MTTrackpadHIDManager，1001 才用 embedded。0x24fc9–0x24fd6 注册 forwardContactFrame，0x25064、0x29aa2 经虚表 +0xe0、+0xe8 进入处理。0x2c435–0x2c478 丢弃时间和帧号同时重复的帧，manager +0x89 非零也返回。0x2c4e9–0x2c51d 要求 +0x160 parser 存在且 +0xe8 为零。
* MTParser::handleContactFrame 在 0x5b30、0x5b4c、0x5bec、0x5c13 依次解包、统计、计算运动、建事件集合。0x3f0f6–0x3f142 要求非负 ID 小于路径数组长度，路径步长 0x258。0xcbc7–0xcc31 保存上帧到路径 +0x78，复制当前 96 B 到 +0x18。0x515b–0x51c6、0x5359–0x5367 只统计 ID 与槽号相符的 1..31 且阶段 >0，3/4 算接触。未通过 isFingerOrRestingContact 且非 stylus（0xd4dc 检查路径 +0x6d bit 4）进入 0x5330–0x534f 的非手指分支。

### 可分离的拒绝条件

1. **身份为零**。0x227300–0x22730e 和 0x22cf44–0x22cf51 将记录 +2/+3 分别送入 MTContact +0x18/+0x1c，落到路径 +0x30/+0x34。0xd494 与 0xd518 用无符号 identity−1 < 5 判手指，阶段 7 改读上一帧 +0x90。isFingerContact 还要求 +0x245 为零。0xd606 把 0 判为 unidentified，0xd4f8 判 1 为拇指，0xd548 判 6..11 为掌，0xd56c 判 6/7 为掌根。+3 在 0x885f–0x886b 按 −1/+1 分手统计，0xd892 比较手别变化。未知手别保持 0。GXTP 无解剖标签，按 2、3、4、5、1 分配，先保留存续 ID，再复用释放的标签。抬起保留原标签，提交失败不更新映射和位置。第五指作为拇指只是策略。
2. **零速度**。0x22d497–0x22d4ba 仅当解析对象 +0xa 非零或设备要求时调用 0x22cda6 重算。0x22cfb0–0x22d00c 将有符号 +8/+10 除以 8 写 +0x4c/+0x50，再按边界换算为 +0x28/+0x2c 的归一化速度。0x34352 初始化的参数 +0x50 在 type 1000 为 1。filterContactForScreenUI 在 0xf3b4–0xf43f 检查路径 +0x40/+0x44 双零，命中则跳到 0xf6eb，在 0xf796–0xf799 清 +0x1c0 位移。正常差分在 0xfb55–0xfb72。编码器用已交付坐标差 ×800 / 100 µs tick 差，饱和到 i16，Y 已翻转。首次、抬起、零间隔和 ≥100 ms 置零。
3. **size 与范围变化**。0xd838–0xd881 对路径 +0x48 和上帧 +0xa8 的零与正值转换设置掩码 1。0xd8fb–0xd954 按阶段变化设置 2，0xd958–0xd990 要求 +0x170 或 +0x171 有效且量化位置改变才设置 4。computeZSignalInstability 在 0xdbd4–0xdbeb、0xdc59–0xdc9e 对两帧 size 最大值 ≤0 返回 1.0。采用 +18 原始值 256/0 表示接触/抬起。+12/+14 半轴、+16 角度没有测量，保持零。0x228df3–0x228e31 的偏心率函数有小半轴保护。未证实这些字段有统一正值要求。
4. **点击与轻点**。0xd68a–0xd6fc 的 isValidClickSource 对 1..5 或 14 要求阶段 3/4，12/13 另受路径 +0x118 的边缘位约束，0 失败。机械边沿沿用 ID 2。0x22cf7e–0x22cfac 将 +20 除 256 写 MTContact +0x5c。0x526e、0x52a0、0x52e5 将路径 +0x74 的值送给手指统计，0x4cc8–0x4cd0、0x4dad–0x4dbc 对非静置接触更新 +0xcc 峰值。0x389ae–0x389b8、0x3472c–0x34734 从 0x49d40 初始化阈值。tapHasValidTimingAndStrength 的 0x38e06–0x38e15 要求峰值 **>0.6**。+20 采用最小通过值 154，抬起为 0。二值 size 和 density 都是接触代理，不是力测量。0x22cf54 将扩展记录 +26 写入 +0x34，本 22 B 格式不提供，未确认 zTotal 命名或 Force Touch 标定。
5. **事件生成**。0x364f–0x3675 对候选路径要求 3/4 且 isFingerContact，0x36db–0x373b 加权汇总位移与速度。0x6013–0x6066 对双零位移跳过 Translation 子事件，0x60b0 创建 Velocity，0x64de 创建带质量字段的 Finger 事件。0x2c55b、0x2c57b 经虚表提交非空结果。dispatchPointingEvent 在 0x1fb5b–0x1fb93 对位移和附加参数全零且对应按钮状态未变时返回，否则 0x1fbe5 创建 RelativePointer，非空才在 0x1fbfd 派发。
6. **手势另有状态条件**。0x38b34 无匹配组合不选择轻点。0x38e29–0x38f6e 还检查时间、历史手指计数、已有组合和运动上限，0x38d28–0x38d64 可因运动过量取消。0x38adf–0x38b12 结束旧滑动组合，存在新组合才开始积分。0x39813–0x39833 按活动组合继续积分。0x338d–0x33a6 的中央指缩放旋转分支要求手指且计数至少 3。0x1fc3e–0x1fca0 要求 dispatcher +0x22c 启用，额外分支还要求 +0x224，按滚动阶段及三轴是否全零查表，0x1fdea 创建 Scroll 事件。以上是已定位分支，未穷举偏好设置、所有组合及动量状态。

### Boot #5 原始离线对照（历史测试平面）

Boot #5 的 tests/Classification.hpp 对两个加载映像均校验 UUID 和锚点。使用真实二进制解析、转换、插件构造器、updateCurPrevContactsWith、位置过滤、事件掩码和 extractFastestFingerTranslation。固定 type 1000、options 0x27、测试平面 1522.5 × 1013、单候选槽、无额外分区和指尖补偿。24 帧，每 8 ms 向右 36 个 GXTP 单位。以下为过滤后累计 X，单位为测试平面像素。

|编码|移动掩码次数|累计 X|
|---|---:|---:|
|旧编码|0|0|
|仅清身份|23|0|
|仅清速度|0|0|
|仅清 size|23|156.20|
|新编码|23|333.53|

单独固定轻点计时与位移，将转换后的单触点密度作为峰值，真实强度函数拒绝 0、153，通过 154。另有 12000 帧 33345 条路径逐条通过真实 isFingerContact，含释放身份检查。测试未连接 WindowServer，未派发系统输入，不证明 Boot #4 原始帧非空、唯一故障或 Boot #5 实机体验。

FLMHStats 的新计数在热路径仅用原子整数。raw_active_frames 计成功解码且有 Confidence 和 Tip 同时为真的报告，decode_fail_frames 含非 ID 4 和无效传输长度，不含 RESET 或总线错误。nonempty_frames 计成功送出且至少一个 3/4 的 0x44，不计纯释放或鼠标边沿。按低字节到高字节，last_raw_flags 为最近完整 ID 4 的首槽标志、count、按钮字节；last_mt2_meta 为最近有效输出的路径总数（含释放）、首路径 ID、阶段、身份。last_contact_xy 的低/高 16 位为最近有效原始触点 X/Y。快照各自更新，不能当成同一帧。若 raw_active_frames 增长而 nonempty_frames 不增长，检查打字抑制、边缘等待、面积和投递失败；两者都不增长时先查原始标志和解码失败。

## Boot #5 跟手度和点击回放

本机 25G342，旧驱动只读快照 Tier 1 为 6/6，Clicking=1，MTDeviceGetSensorSurfaceDimensions 成功返回 11760 × 6959。FLMHStats 当次为 raw_active_frames=6541、nonempty_frames=6445、input_frames_failed=decode_fail_frames=0。差值 96 与前次一致。旧计数不能区分边缘、打字窗口和其他丢弃原因。新版本额外记录打字期间整帧有效触点都被抑制的 typing_suppressed_frames 和成功送出的静默释放 timeout_releases。两者由 LPSS 工作循环串行更新和采样。未采集机主触点轨迹，以下数据来自进程内合成回放。

### 位置、速度和时钟

* 框架 0x21fa6a 的 0x72 重排与 0x22d047–0x22d0aa 的两种表示均已复核。MTContact+0x44 是有符号坐标 /100，+0x20 是边界归一化坐标。插件 0xf328–0xf330 读取路径 +0x38，即 contact+0x20，0x16a3e 将分量乘测试平面像素并翻转 Y。0x7012–0x7079 对设备物理宽高整除 100 后更新毫米范围。保留 Tier 1 逐字节校验的 D9。直接拿原始 mm 跨度推断光标放大 1.29/1.46 倍不符合这条路径。
* 0x22cfb0–0x22d00c 将速度字有符号扩展后乘 2，再乘 1/16 存入 +0x4c，另一份乘 2、除 160、乘 1000、除边界跨度存入 +0x28。原 delta × 800 / ticks 的单位正确。改为 delta × 80000 / 微秒，取最近整数，非零差保留至少一单位，按 i16 饱和。3 无历史差分，5 沿用最后位置，两者速度为零。4 静止也为零。故障重试仍只参考成功帧。
* 0x22d385 除以 1000.0。正常沿用 100 µs 扫描差，重复扫描、差值 ≥1000 tick 或主机间隔 ≥100 ms 改用单调主机差。双时钟同刻时运动速度按 1 ms 计算。累计微秒独立于输出毫秒，短突发至少前进 1 ms，随后允许追平，保留 u32 回绕。活动路径仍拒绝反向半周期的乱序报告。未实测 GXTP 扫描抖动。
* LPSS 在 IRQ 服务入口取时间。400 kHz 下地址与 32 字节含 ACK 约需 743 µs，未含起停、拉伸和调度。每轮排空 RX 并按窗口填 TX，满足 STOP、接收完成、TX 空和空闲后立即返回。1 µs 等待在未完成的轮次，未改变控制器时序。未用理论值替代总线实测。

### 真实插件分段验证

tests/Classification.hpp 使用 117 × 69 mm、每毫米 10 个测试像素。每 8 ms 一帧，23 次同向移动，其中一次重复 scan，最后急停。下表为 extractFastestFingerTranslation 累计测试像素。双指用两个独立路径。每帧验证归一化速度，静止输出零。

|每帧 GXTP 增量|单指 X|单指 Y|双指 Y|单指有位移帧|
|---:|---:|---:|---:|---:|
|8|43.51|43.75|43.75|18/23|
|36|254.83|254.06|254.06|23/23|
|64|458.91|458.21|458.21|23/23|

慢滑前五次移动被插件滞回吸收，起动后无缺帧。步长 36 清速度或身份后 X=0，清 size 后为 77.49。0xf2e5 和 0xf314 调用指尖补偿，0xf3af 量化半径，0xf67e 处理不稳定位移。单变量试验将慢滑椭圆设为 9 × 7、size 分别设为 3 或 6、或密度退回 154，均得到 X=43.51。测试未开启额外指尖补偿，不能外推所有偏好。保留未知轴长和角度为零、size=1。身份和 resting 的直接判定见 0xd518。密度 192/256 为二值代理，153 被拒，154 和 192 均通过，未证实旧值导致漏点。

已移除的 Boot #5 测试用真实解析、转换、0x39b2a 判定触点状态。预设手部统计、点击绑定和队列观察器，0x379d0 经虚表调用 0x38e06，0x37ce9 或 0x37d4b 经 MTGesture::dispatchEvents 派发。0x38e06 要求峰值 >0.6，当前时间与 +0x50 的差 <250 ms，+0x50 与 +0x48 差 <125 ms。+0x190 开启时还要求前者 >20 ms。另有近期操作、手指数、组合和运动检查。+0xf4 上限为 80，未证明该量等于毫米半径。0x38d28 另用计数阈值 10，多指减半。拖拽绑定 0x41 可走 0x3a142 等待分支，该历史回放采用立即点击 0x43。

单指和双指的 30、80、150 ms 各收到一次动作。30 ms 仅 3→5，无额外空帧。10、250 ms 和运动量 81 的反例均无动作。独立调用 0x1fc1a，以双指 Y 平移为输入，关闭滚动无事件，开启产生一个 Scroll。0x1fb4e 的按钮 0/1/1/0/2/2/0 产生四次 Pointer 边沿。观察器只接收本进程事件。未验证系统自动选取手势、WindowServer 派发、实际右键及应用滚动。

### 机械开关与静止

KDK AppleTopCaseHIDEventDriver 的 Trackpad 子类 0x6320–0x632f 对 ID 2 要求至少 8 B 才进专用分支，设备存在时 0x6359–0x636f 取前 8 B 调用提取函数，状态允许时 0x642d–0x6442 转交位移和按钮，恰好 8 B 在 0x649b 返回。V2 基类 0xfcb0 位图不接收 ID 2。框架 0x227a60 另可解析 +1。保留原有独立报告和发送顺序，未在 0x44 合成按钮。开关仅给二值，不能调机械动作力。

旧边缘策略可完全吞掉静止轻点，100 ms 静默可人为中断拖拽。已移除边缘等待，保留置信度和打字保护。角落按下微移、500 ms 静止后续滑仍为阶段 4，松键一次。2.5 秒为丢失终止帧的试验上限，超过仍可能断触。休眠、总线故障和显式抬起立即清理。上述机制可复现，未证实机主停顿期间硬件实际停报。

## Boot #6 顶层回放

### 可重复的漏点条件

本机 25G342 x86_64，合成 GXTP 样本，使用同一触点 ID。两组共用适配器、编码器和插件配置。旧组仅去掉新增的空尾帧并恢复连续帧序号。没有写入手部统计、峰值、点击绑定或手势动作。第二个框架订阅者只读观察阶段 7。点击按最外层 Pointer（17）按钮掩码 1→0 成对计数。

|输入|Boot #6|补空尾帧|
|---|---|---|
|先移动 30 帧，抬起后等 800 ms，再点 30/80/150 ms|有移动，点击 0/3，阶段 7 共 0 次|有移动，点击 3/3，阶段 7 共 4 次|
|从干净状态连点 4 次，每次 80 ms，间隔 88/800/88 ms|仅首击有效，1/4|4/4|
|干净状态下直接 3→5，间隔 30 ms|第 5 阶段当帧已出按下和松开|无需插入阶段 4|

框架的 mt_ForwardBinaryContacts 先更新本帧已有 ID，再由 mt_CleanupOldPaths（映像偏移 0x16ce0，比较在 0x16d0f）处理本帧缺席的旧路径。非零且非 7 的旧阶段转 7，7 转 0。若 5 之后同 ID 直接重现，旧路径没有一次缺席。首击可以在 5 提交，但下次动作没有完整的退出边界。延长帧间隔不能代替这个状态变化。硬件计数只说明有效触点和提交结果，无法证明每次抬起后有空报告，也没有记录用户每次轻点的原始时序。该机制可解释实机症状，尚未在运行中的 WindowServer 上归因或签收。

MtAdapter 仅在 MT2 最后一批路径全部抬起且主报告交付成功后，立即提交 22 B、count=0 的 0x44。沿用相同 scan 和主机时间，由编码器排至下一毫秒，序号独立递增，不累加虚构的传感器时间。尾帧保留按钮电平，无新增 ID 2。若发送失败，已确认的 BreakTouch 不重放，由下一次 update、expire 或 release 先重试尾帧。部分抬起、静止和已经为空的样本不触发补帧。

### 调用链与边界

以下偏移分别相对各自加载映像，UUID 由 tests/Parser.hpp 和 tests/Classification.hpp 校验。框架旧文档中的 0x22xxxx 地址需减去 0x216000。插件取自本机匹配 KDK。

* MultitouchSupport 的 mt_ProcessMultitouchFrame（0xc4f3）直接接收 ID 2 和 0x44。后者经 MTParse_BinaryPathOrImage（0x1122f）、mtalg_ProcessPathFrame（0x9d59）、mt_ForwardBinaryContacts（0x172fc）、mt_FillMTContactDirectFromBinary（0x16ed0）、清理旧路径、MTAlg_IssueContactFrameCallbacks（0x12ff3）和 MTGetPathFrame（0x130d4）。框架实调 MTRegisterContactFrameCallbackWithRefcon（0x12f6e）。
* MultitouchHID 的注册点 0x24fc9–0x24fd6 绑定 forwardContactFrame（0x25064），进入 handleContactFrameEntry（0x29aa2）、MTTrackpadHIDManager::handleContactFrame（0x2c418）和 MTParser::handleContactFrame（0x5874）。0x5b30 解包路径，0x5b4c 计算手部统计，0x5bec 处理运动，0x5c13 创建集合，0x5c57 虚调用处理手势。轻点经 handleChordLiftoff（0x38b76）、handleChordTaps（0x379d0）、强度与计时判断（0x38e06）和 MTDragManagerEventQueue::dispatch（0x12cf4）。延迟动作另走 MTTapDragManager 和 0x2cd7e 定时回调。MTParser::clear（0x5796）记录实际时间，0x38ebb 读取当前时间，配置后等待 300 ms 再开始回放。
* MTSimpleHIDManager::dispatchEvent（0x2576e）进入 MTTrackpadEventDispatcher::handleEvent（0x1e9e8），经 dispatchPointingEvent（0x1fb4e）或 dispatchScrollEvent（0x1fc1a）等输出。只在最终 dispatchEvent 槽收集 IOHIDEvent，不把集合内的同一指针子事件重复计数。ID 2 经 MTParse_HIDMouseReport、forwardRelativePointerData（0x2ab2e）进入 0x2aad2。0x44 头解析在 0x111a2 清零寄存器并在 0x1120a 写 parsed+0x34，未从 h[8..11] 或 h[18..21] 合成机械按钮。updateFingerStats（0x1f6ee）和 updateClickState（0x1f952）结合触点数与底角掩码判断辅助点按。
* tests/Gestures.hpp 使用进程内 CF 设备存储、路径生命周期初始化、管理器与分发器外壳。按 IORegistry 设置 11760 × 6959、内建、Force/Actuation、type 1000、options 39，通过插件创建解析器并从偏好字典生成手势表。服务属性发布、硬件查询、在线重新配置、系统输出与统计服务未接入。无实际设备打开或输入注入，未测固件压力、触觉、真实 IRQ 延迟、WindowServer 加速、合成、应用行为和实际睡醒。

### 操作矩阵

|测试输入|观察到的苹果事件或状态|
|---|---|
|单击、双击、关闭 Clicking|30/80/150 ms 均产生主键边沿，连击逐对输出，关闭后无点击。应用双击次数未测|
|双指轻点和双击|RightClick 开启时等待定时器后掩码 2→0，双击有类型 22。实机快照 RightClick 关闭|
|机械点击与拖拽|单指按住移动有掩码 1 的非零位移，双指设置开启时为 2。底角值 1 对左下产生 2、右下产生 1，值 2 对右下产生 2|
|轻点拖拽、三指拖移|分别开启 Dragging、TrackpadThreeFingerDrag 后均有按住位移和定时释放。实机快照两者关闭|
|慢、中、快移动与急停|每 8 ms 增量 8/36/64，落指记 0，首次非零整数位移在 7/2/2。静止无新增位移，停 500 ms 后续滑有效。慢移起动仍受插件过滤|
|双指滚动|横、纵各有对应轴非零 Scroll（6），抬手后运行主队列仍有非零动量增量|
|双指捏合、张开、旋转|双向有类型 7，旋转轨迹有类型 5|
|三、四指水平及垂直双向轻扫|类型 23 的字段 +1 分别为 1、2。三指垂直另启用值 2，实机快照为 0|
|四、五指捏合与张开|两方向均有类型 23、字段 +1 为 3，未核验系统执行的桌面动作|
|打字、清态|窗口内新增触点被抑制，250 ms 边界可点击。按住后 release 清键，3 秒后可再点。另有 START=1 电源仿真 200 轮|

附加单变量离线实验保持其他字节不变。分别把轴长改为 9/7 并设角度、p[3] 改为 1、抬起保留 size/density、头长改为 24 或 25、记录步长改为 30（扩展置零），每组两次 80 ms 轻点均成功。原始零椭圆、22/22 布局、抬起清零也通过。密度 153/256 得到 0/2，154/256 和当前 192/256 均为 2/2。各组慢滑首个整数位移均在第 7 次移动。未发现必须补造压力、椭圆或扩大报告的依据。GXTP ID 4 没有这些测量通道。
