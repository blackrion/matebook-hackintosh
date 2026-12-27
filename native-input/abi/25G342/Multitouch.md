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
