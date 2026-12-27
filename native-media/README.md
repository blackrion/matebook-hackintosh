# Stage 2b · 7D55 GT1 媒体通道

**双队列 MI 写回通过。严格 dyld 零 Metal 门禁未通过。** 仅验证命令流、同步和进程内线性 NV12 映射。未执行 AVC 解码、视频增强或系统 VT 发现。新增源码采用 MIT。

在 25G342 x86_64、IntelXe 已运行的目标机上，从仓库根运行
`native-media/scripts/build_stage2_media.sh`。需要 Xcode 工具、ipsw、Python 3。
脚本在 `/tmp/native-media-proto/run.XXXXXXXX` 保留独立产物与审计日志。
单运行产物 `media` 只枚举，`media --live` 才提交。脚本会主动运行后者。
零退出表示所有检查通过。严格加载审计有命中时返回 2，见 media.hits、
control.hits 和 additional.hits。脚本不安装插件，不写注册表或系统配置。

## 2026-12-27 本机单次取样

|gt_id|engine_class|engine_instance|
|---|---|---|
|0|0 render|0|
|0|1 copy|0|
|0|4 compute|0|
|1|2 decode|0|
|1|2 decode|1|
|1|3 enhance|0|

|队列|submit µs|gpu_wait µs|Y 首 DWORD|UV PostSync QWORD|user_fence|匹配字节|
|---|---:|---:|---|---|---|---:|
|VCS0|31.263|245.723|24365870|9182736455463728|7d55000012345678|8192/8192|
|VECS0|29.160|75.448|24365871|9182736455463729|7d55000012345679|8192/8192|

耗时分别为主机 EXEC、WAIT_USER_FENCE 调用耗时，包含调度开销。
每队列一份 64×64 420v 双平面 IOSurface，写 4 + 8 字节，余下像素及分配尾部维持
0xa5。CPU 在 IOSurfaceLock 只读锁内逐字节比较。GPU 地址分别为 0x200000、
0x201000，独立 fence 位于批页 +128。每队列独立 VM，超时 2 秒，失败停止。
三次 counters（脚本开始、提交前、提交后）均为 dispatch_faults=0x0、
missed_irq=0、hang=0/4、stall=0/7（后两者为本次启动/24h）。无新增。
仓库 references 和 asset_hygiene 共 7 项通过。无白果对照。

otool 直接依赖只有 IOKit、CoreFoundation、IOSurface、libSystem。无 Metal API、
预热、编译器调用、FFmpeg、Vulkan、ANV 或 NVMTLDriver 依赖。
DYLD_PRINT_LIBRARIES 记录到 Metal、MPS、MetalTools、libswiftMetal 以及
GPUCompiler 的 libGPUCompilerUtils 和 libllvm-flatbuffers 等共 16 个匹配项。
仅链接 IOKit 的空 main 有相同 16 项，差集为空。另测单链 IOSurface 或
CoreFoundation 也可复现。加载辅助库不能证明发生编译。保留严格失败，
不能把空差集当零加载。标准 IOSurface/IOKit 路径在此系统上存在该限制。

## 硬件边界与离线字段

实际驱动目录为 intelxe-mtl/kernel/IntelXe。IntelXe.cpp 4204 附近区分两种
GuC class。xe_core.cpp 13788 起校验 GT 与 placement，9095 起定义 MTL
coherent PAT 掩码 0x18，9149 起 userptrWire 固定任务页，9242 起映射 PPGTT，
4579–4654 附近处理视频 ring flush、用户栅栏与 GuC 调度。
本实验用 MAP_USERPTR + PAT 3 直接绑定已写入的 IOSurface 页，无额外 BO 拷贝。
没有走专用 V3 共享租约，也未验证跨进程所有权、隐式同步或 Tile4。
Stage 2c 需将提交迁至 IOAccelerator VideoContext。

字段依据为本机 /tmp/mesa-brw-src 的 f01e9b07a91f7e7ab730edfbb383b083f146067b，
仅查阅 src/intel/genxml 定义和 genX_cmd_video.c 765 起的字段赋值。
gen125 继承 gen120 的 MI_STORE_DATA_IMM，MI_FLUSH_DW 取 gen125 的五字
PPGTT 立即数形式。MFX_PIPE_MODE_SELECT 和 MFX_PIPE_BUF_ADDR_STATE
取 gen110，MFX_SURFACE_STATE 取 gen90。测试检查完整零填充、地址高位、
对齐、越界与 16×16 短格式 VLD 字段。avc.h 只由离线测试引用。
尚未核实 Media 13.00 的完整唤醒与 MFX_WAIT 顺序、目标布局限制、
MOCS/压缩属性、行缓冲、参考帧与 DMV、间接码流边界、BSP、AVC 图像、
量化矩阵、slice/BSD 和错误状态回读。禁止拼接这些片段提交。

## AppleGVA 静态只读探针

从本机 dyld cache 提取 AppleGVA 到临时目录，校验映像 UUID 与五段机器码摘要。
地址省略 0x7ffa0c 前缀。探针读取两处掩码、比较立即数、相对跳表和诊断字符串，
不加载或执行私有框架。PluginConnect 59f631–59f6c5 在解析工厂前过滤，
59f844–59f8ca 在调用 +438 前再过滤，59f90e 为间接调用。两处均接受以下集合。
诊断来自 59f9cb，+4/+8 来自 5c974c 调用的 5c98da 分类函数，均按十六进制 ID 列示。

|ID|诊断|+4 / +8|
|---|---|---|
|01020000、01020002、01020004|ATI|3 / 1、2、2|
|01040002、01040004|N/A|2 / 1|
|01040008|NVIDIA VP4|2 / SubID 为 1–3 时加一，否则 0|
|01080000、01080001|INTEL|4 / 1、2|
|01080002、01080004、01080008|IVB、HSW、BDW|4 / 3、4、5|
|01080010、01080020、01080080|SKL、KBL、ICL|4 / 6、7、8|

5c976b 另调 5c9a24，从对象 +1a8 取得能力表，+10 为数量，+18 为记录指针数组。
kind 200、400 取记录 +8 到输出 +c、+10。kind 100 且值 1 或 kind 80 且值 2
使 +14 为 2，仅 kind 80 值 4 命中时为 1，否则 0。未给这些私有字段臆定 codec 名。
分类号不能证明驱动拥有特定解码能力。

**决策** 该路径硬编码拒绝新 ID。01080080 明确指向 ICL。01080000 与 01080001
显示通用 Intel 字样，但分类不同，未找到 Apple 授权 7D55 使用任一值的证据。
保持真实 PCI 身份时，只有在独立确认通用 renderer 契约适用后，才有依据测试
真实服务上的 IOGVACodec、IODVDBundleName、IOVARendererID 与可信插件自动发现。
若要求独立新 ID，需系统侧支持。可在自有隔离测试程序直接调用自有 AVD 工厂
验证 ABI，此途径不能证明系统自动发现。未改 ID、注入、安装或调用系统驱动。
