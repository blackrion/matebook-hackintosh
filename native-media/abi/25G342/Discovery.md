<!-- SPDX-License-Identifier: MIT -->
# 25G342 x86_64 VA 发现契约

**只证实系统的查找逻辑和 ICL 配置。Xe 未被自动加载。** 本机
`ioreg -r -c IOAccelerator -l -d 1` 返回 NMXAccel，未见 IODVDBundleName、
IOVARendererID 或 IOGVA 能力。隔离宿主显式加载临时文件，只验证发现与工厂生命周期。
不改系统、不伪装 ICL、不把私有回放标记交给系统。

## 重现

在仓库根执行以下只读检查，临时输出留在 /tmp。另见
[离线构建](../../scripts/build_stage2_media.sh) 的 Mesa 源码参数和
[探针](../../gva_whitelist/probe.py) 的 UUID、哈希与 RIP 相对引用校验。

```sh
sw_vers
ioreg -r -c IOAccelerator -l -d 1
out=$(mktemp -d /tmp/va.XXXXXXXX)
cache=/System/Volumes/Preboot/Cryptexes/OS/System/Library/dyld/dyld_shared_cache_x86_64h
for lib in AppleGVA AppleVPA VideoToolbox; do
  ipsw dyld extract "$cache" "$lib" --no-locals -o "$out"
  dwarfdump --uuid "$out/$lib"
  otool -tvV "$out/$lib" >"$out/$lib.s"
done
python3 native-media/gva_whitelist/probe.py "$out/AppleGVA" "$out/VideoToolbox" "$out/AppleVPA"
native-media/scripts/stage_usb_media.sh
```

## 三层注册与查找

1. /System/Library/Video/Plug-Ins/ 下 CMClassImplementations 的 CMDependencies.IORegistryRequiredKey
   对 AppleGVAHEVCDecoder、AppleGVAHEVCEncoder、AppleGVAVPXDecoder 分别为
   IOGVAHEVCDecode、IOGVAHEVCEncode、IOGVAXDecode。AppleVideoDecoder 的 AV1 项
   为 IOAVDAV1DecodeCapabilities。未证实 IOGVAAV1Decode。VideoToolbox
   4D2D150C-A1D1-32EC-A6A8-13644471BE15 在 0x7ff815673b18 解析 GVA 接口，
   673b80 调 +30。CM 插件和 VA bundle 分属两层。
2. KDK_26.7.3_25G342.kdk 的 AppleIntelICLGraphics（AF499EF4-E2D8-346C-B5B0-C77CDC2E9140）
   依赖 IOAcceleratorFamily2（6C4A16B1-66DC-3A8B-9F0B-D3E027B16EB1）。
   Gen7 personality 的 IOProviderClass=IOPCIDevice，IOPCIClassMatch=0x03000000&0xff000000，
   IOPCIPrimaryMatch 无 0x7d558086。IOClass=IntelAccelerator，IOMatchCategory=IOAccelerator。
   IOVARendererID 为整数 0x01080080，未列 SubID，IOGVACodec 为 Gen11，HEVC 编解码
   和 XDecode 值均为字符串 2，另有独立能力字典。IOVARendererSubID 出现在 KE0
   5c9f47 诊断及 NVIDIA 分类，未证实为 Intel 必填。GPUCompanionBundles 列出
   AppleIntelICLGraphicsVADriver.bundle，IODVDBundleName 取去后缀的名字。
   kext ID 为 com.apple.driver.AppleIntelICLGraphics，VA ID 为
   com.apple.AppleIntelICLGraphicsVADriver。未见按这两个 ID 或 PCI ID 拼路径。
3. AppleGVA CC4FCC4C-C670-3359-A682-BCBAEA945214，以下地址省略 0x7ffa0c。
   5a091a 取得候选，5a092c 起有 IOService 遍历分支。5a0a84/90 取服务的
   IODVDBundleName 字符串 N，缺失跳 5a0dd5。5a0b34–4a 生成
   `N.bundle/Contents/MacOS/N`，5a0c0c 存入记录 +28。5a0c24 读 IOVARendererID，
   CFData 首四字节或 CFNumber 转 int 写入 +428。5a0d0b 读 IOGVACodec，
   此处缺失仍可到 5a0d4a，ID 非零才调 59f533。不能据此推断所有 flow 都允许缺失。
   AppleVPA 8634C819-36D7-3FB1-95C7-2DE87F15E99F 也包含这三个键和两个根目录，
   0x7ff81e14d0d5 报缺 Codec，14d220 使用同名路径格式，未把它当成 VT 必经入口。

## PluginConnect 和 ABI

59f577 指向 644a24 的有符号相对偏移表，依次尝试 /Library/GPUBundles/ 和
/System/Library/Extensions/。59f5a5 调 gpu_bundle_is_path_trusted，
**返回非零跳向下一候选**，零进入 59f5b6 的 dlopen(path, 1)。临时路径返回零
不能证明已安装或可在系统沙箱使用。复核调用名时避免依赖提取后错误的 stub 标签。
按 x86 FF 25 的 RIP 位移取共享缓存槽，25G342 的 64209c、642036、64203c
对应槽 0x7ffa400a0460、0x7ffa4009e1a8、0x7ffa4009e1b8。在缓存 .02 的映射中
读取指针低 32 位，分别为 1088f43b、02a67fbf、02a67fe8。对本进程共享缓存
基址加这些偏移调用 dladdr 得上述信任函数、dlopen、dlsym。

+430 存句柄。59f631 检查 ID 后，59f6dd/59f6f7 解析到 +438/+440。
59f844 再检查，59f90e 以 RDI/RSI/RDX 调工厂。0x7d55 不命中，
0x01080000 也过不了默认 Intel 选择，详见 [ID 矩阵](../../README.md#三个-intel-id-的路由差异)。
没有证据表明任意第三方 ID 可注册。ICL 实际 nm -gjU 仅导出下列两项，
无 AVDCreateInstance 或 VACreateInstance。按观察命名的 LP64 原型为

```c
int32_t AVD_CreateAVDAccelerator(avd_table **out, const avd_input *in, avd_info *info);
int32_t AVD_DestroyAVDAccelerator(avd_table *table);
```

输入观察范围 0x28，+08 services、+10 mask。info 清零 0x128，+00 renderer、
+08 capabilities、+1c 名称前缀。0x88 是返回的函数表大小，槽偏移均为十六进制。

|偏移|观察用途|
|---|---|
|00 / 08 / 10|私有数据、创建驱动、销毁驱动|
|18 / 20 / 28|创建上下文、删除上下文、未知|
|30 / 38 / 40|分配 raw、释放 raw、未知|
|48 / 50|分配、释放资源|
|58 / 60|调度、查询状态|
|68 / 70 / 78 / 80|设置、读取上下文参数，设置、读取驱动参数|

[ABI 声明与偏移断言](../../../matebook14-native/tools/native-bringup/gva-abi/avd_abi_25g342.h)
保留未知原型。普通工厂支持 B6 的零保留字段、非空 services 指针和非零 mask。
不读取服务数组，不取得端口所有权。返回 XeGraphics 的 0x01080001、名称 XeVADriver
和实例内全零能力前缀。此 ID 是项目约定，尚未证实系统选择该 ID。无已验证的服务绑定，
创建驱动返回 4，乱序调用返回 5，未知原型槽保持空。销毁后不得再解引用表或能力指针。
注册表拒绝未登记的地址，裸指针 ABI 无法区别地址复用后的旧指针与新实例。

C8 在普通工厂的 private_data 提供实例内只读 xe_presentation 视图。
仅限已确认来自本 bundle 的表。声明上限和时间戳操作不映射到未知 Apple 参数槽，
不改变 info.capabilities 的零引擎、零路由前缀。销毁前须结束所有查询。

BNDL 的 Info.plist 保持 B6 固定的 1 / 0.1 元数据，不添加 IORegistry 或 CM 属性。
审查脚本在临时目录中运行未修改的 B6 验证器，摘要来自待审文件，仅用于复验流程。
实际发布仍需独立批准摘要和显式启用。系统自动选择、真实服务参数、沙箱冷启动、
硬件编解码和转换均未验证。独立 replay 测试镜像不进入包内。
