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
|2、3|0x22cf44–0x22cf51 为 u8、i8，语义未核实。|
|4–7|0x227319–0x227342 读两个 16 位量，0x22d047–0x22d0aa 有符号扩展、裁剪、除 100 得 mm，并按边界归一化。|
|8–11|0x22cfb0–0x22d00c 处理有符号速度对。|
|12–15|0x22d02e–0x22d043 无符号双轴除 100。0x228e9b 读取长轴。|
|16–17|0x22d011–0x22d029 有符号角度乘 π/32768，0x228e3c 转角度。|
|18–21|+18 在 0x22cf65–0x22cf79 除 256 写 MTContact+0x30，0x229188 用其判活。+20 为密度通道 (0x2273d6–0x227415)。未证实独立压力标定，不能把 Confidence 当压力。|

传感器描述符在 0x218c2a–0x218ca8 读取，0x21a44c–0x21a464、0x21f97d–0x21f9ab 传入初始化。0x21fa5b–0x21fa6f 用 pshuflw 0x72 把末尾四个 i16 重排为右、左、上、下。现役范围 X −7356…7869、Y −174…9956，和物理尺寸分开。项目选择 GXTP X 正向、Y 翻转并四舍五入到这个范围，未核实真机轴向。未测量的触点字段均零。没有合成手势位。

tests/mt2.cpp 按加载映像 UUID 和导出符号偏移锁定地址，仅对进程内合成缓冲调用上述路径、触点和鼠标解析函数。比对头、所有记录、阶段和归一化坐标。无设备句柄、注入或驱动调用。该测试不能证明特性握手、连续手势、物理压力或真实加载成功。
