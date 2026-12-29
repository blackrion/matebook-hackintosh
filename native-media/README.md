# Xe-LPM+ 原生媒体与 VideoToolbox 验证

按[整机路线图](../docs/native-macos-roadmap.md)，与 Metal 并行核实 [25G342 系统发现路径](abi/25G342/Discovery.md)。从无 Metal 预热、无手动注册的普通冷进程分别创建解码和编码会话，记录系统选中的驱动、VCS 完成以及像素或码流回读。涉及色彩转换时单独验证 VECS 和 IOSurface 交接。下文的工厂探针与离线组包均不能证明系统已选用硬件。

## C8 能力声明与显示顺序

普通工厂的 `private_data` 可按 [xe_presentation](avd_driver/presentation.h) 只读访问。
`caps` 列出项目目标，`query` 精确匹配整条声明和非零偶数尺寸，最大 4096×2160，覆盖 2880×1920。
解码声明 H.264 High L5.2、HEVC Main/Main10 L5.1 和 AV1 Main 8/10-bit L5.1。
编码声明 H.264 High、HEVC Main 的 NV12 及 Main10 的 P010。VECS 声明 Tile4 NV12 → BGRA8、
P010 → RGB10A2，各含 BT.709 和 BT.2020。零字段表示不适用或未声明，不作通配。
未验证的 Apple 能力布局仍只返回全零前缀，创建硬件驱动返回 4。

每流单线程持有一个清零的 16 槽队列，按严格递增 DTS 入队。调用者依据码流重排深度决定何时
`pop` 最小 PTS，流末排空。满队列先弹一帧再重试，IDR 先排空旧帧再重试，均返回 `XE_DRAIN`。
已输出时间戳、IDR 下界、重复 PTS 或超出窗口的迟到帧触发拒绝，失败不消费输入。
`seek` 丢弃待输出帧并重置时间轴。每秒 120000 tick，按相邻 PTS 精确校验 24/30/60/120 fps。
`scripts/build_stage2_avd.sh --offline` 在每档验证 10000 帧的顺序、标识与原 DTS，未测实际播放速度。

# 解码到 Tile4 显示表面的离线协议

`native-media/scripts/verify_vecs.sh` 验证 AVC 1080p NV12 到 BGRA8、HEVC Main10 和 AV1 10-bit 的面板原尺寸与 4K60 P010 到 RGB10A2，目标均为 2880×1920。模型按指定窗口独立计算两个方向的 Q16 采样步长，无默认等比或黑边策略。裁切保持 4:2:0 偶数边界，允许跨 tile，UV 起点始终按完整解码面核对。4096 轮固定种子测试同时验证有效布局和破坏后的拒绝行为。

`vecs_plan` 的预算包括一张解码面、一张输出面和一页 IECP，按分配区间计算。每秒字节估算只计两张表面各一次，不包含 DPB、缓存、重复取样或带宽余量。BT.2020 验证限于 CSC 系数。既有小帧解码命令和等尺寸 VEBOX 包仍独立验证。没有生成可提交的缩放命令，也未验证 HDR 传递函数、像素、4K60 吞吐或 VCS0/VECS0 真机执行。DW51 bit 0 保持 Level A。

# VCS0 编码会话离线验证

运行 `native-media/scripts/verify_encode_session.sh`。审查包中的 encode.bin 按下表顺序保存小端 DWORD，
每行先 IDR 后 P。独立测试对每个 DWORD 翻转一位，另做 4096 轮错参拒绝和 QP 0–51 边界检查。
设置下文的 INTEL_MEDIA_SRC 和 MESA_SRC 后，`build_stage2_media.sh --offline` 还会用
[intel_encode.cpp](vdbox/intel_encode.cpp) 的 Intel 构造器、具名字段及固定 NAL 向量逐字比较。

|输入|IDR|P|
|---|---:|---:|
|AVC Baseline NV12 16×16|190|191|
|HEVC Main NV12 64×64|282|283|
|HEVC Main10 P010 64×64|282|283|

[会话模型](vdbox/encode_session.h) 接收从强制 IDR 起的连续帧号，GOP 1–16，单前向参考，
两个重建面交替。AVC 宽高按 16 对齐，HEVC 按 32 对齐，无裁剪。仅建模无压缩 Tile4，
三面共用 pitch 和 UV 行偏移，末平面按 64 行补齐。Main10 源为 P010，重建及参考为 P010VARIANT。
输出区使用独立整页范围和排他上界。CBR 要求目标等于峰值，VBR 要求目标不超过峰值，
仅检查请求及 QP 边界，无码率反馈控制。IDR 插入 Annex B 参数集和切片头，防竞争字节由 INSERT 标志描述。
P 仅插入切片头。独立 VTCompressionSession 仍只跑 Apple 软件路径。

**仅离线片段，禁止提交。** 合成地址、零缓存策略占位、缺少宏块或 CU 数据及执行尾，
不验证实际码流容量、硬件码率、系统自动发现或回调。VCS0 编码首帧和 DW51 bit 0 仍待真机签收。

# Phase C5 · 普通 AVD 工厂与 B6 离线复验

## VECS0 离线色彩转换

`native-media/scripts/verify_vecs.sh` 离线验证两组 Tile4 输入输出。NV12 → BGRA8 和 P010 → RGB10A2 均可选 BT.709、BT.2020 有限范围转全范围。基址对齐 4 KiB，行距对齐 128 字节，Y、UV 分别向上补齐 32 行。只支持无压缩、不重叠的合成地址。格式表仅供组包测试，不向系统发布能力。

每组含 21 字 VEBOX_STATE、两个 9 字 SURFACE_STATE 和 27 字 VEB_DI_IECP。另有 133 字 IECP 页镜像，DW73–84 是 CSC，未启用的块置零。同格式 TILING_CONVERT 沿用原测试。审查包的 vecs.bin 依次保存 NV12、P010，每组先 709 再 2020。指定 INTEL_MEDIA_SRC 执行全套离线入口，可用 Intel 结构重建固定摘要。逐位拒绝测试验证包完整性，独立结构对照验证位域布局。矩阵参数、通道顺序、硬件缓存策略及像素结果仍待真机签收。禁止提交这些片段，DW51 bit 0 保持 Level A。

`native-media/scripts/build_stage2_media.sh --fast` 只做媒体宿主静态审计和 AVD 的 ASan/UBSan 离线验证。全套离线入口为 `native-media/scripts/verify_stage2l.sh --offline`，用 `MESA_SRC` 指定 Mesa 源码。

下文返回 2 的记录对应旧版门禁。当前 `audit_media.sh` 独立检查直接链接和未定义符号，离线用 `--audit-load` 在打开设备前退出，对比空 IOKit 进程与媒体宿主的启动映像。真机另查运行时映像。仅新增映像写入 `additional.hits` 并触发退出码 2。系统传递映射仍记录在两份 hits 中。运行 `native-media/scripts/test_audit_media.sh` 检查正反例。缺少 `dispatch_faults` 仍阻断真机验证。

编译默认使用可用的 ccache，设置 `HACKTION_NO_CCACHE=1` 可关闭。并行度默认取活跃逻辑核数，最多 8 项，可用 `HACKTION_JOBS` 调低。

运行 `native-media/scripts/stage_usb_media.sh`。脚本检查 [Info.plist](avd_driver/Info.plist)、
签名、依赖、双导出和 B6 的普通输入，输出临时审查目录及 SHA256SUMS。
[普通工厂](avd_driver/factory.c) 只链接 libSystem，未链接私有回放、设备传输或编解码器。
[发现契约](abi/25G342/Discovery.md) 说明能力和生命周期边界。

- 普通宿主动态加载已签名 bundle，8 线程各创建销毁 200 个实例，另竞争销毁一个共享实例。
- 独立回放宿主在共享和独立驱动上进行 8×200 轮 AVC、HEVC Main/Main10、AV1、
  VEBOX 离线调度，每类 320 轮。片段字数与事件完成只适用于测试镜像。
- 两组均运行 ASan+UBSan、TSan 和 release leaks。完整 DPB、VT 与逐字对照沿用
  `verify_stage2l.sh --offline`，按下文设置三个源码路径。未验证系统自动加载或硬件输出。

离线 GOP 宿主使用 8 个线程各 200 轮。每轮检查 AVC 8 帧多 slice、HEVC Main10 IDR 和 AV1 10-bit 静态帧的包范围、截断拒绝与 DPB 重置。AV1 的 AVP 模板仍保留 Intel 逐字对照，回放时另绑定 23 字节固定 OBU 的 5 字节 tile。软件 VT 单独核对 64×64 x420 全部 6144 个样本。并发测试只组包和回放，不调用硬件解码。DW51 bit 0 保持 Level A，未签收硬件首帧。

# Phase C4 · 25G342 系统发现与 PIPE 布局

**Level A，未提交 MFX，Xe 未获系统自动加载验证。** 见
[系统发现实证](abi/25G342/Discovery.md) 与 [DW0–67 对照](vdbox/PIPE.md)。
Intel Gen11 已有 68 字。DW51 目标 Index 仍缺硬件定义。此次 11 区域、13 页仅离线核对。
本机 debug.intelxe.waitlat_stats 缺 dispatch_faults，--bind 和 --live 在执行前退出。
下文旧轮次的 PAT3、三引擎 MI 和计数差值不代表本轮结果。
显式 --offline 记录缺项并继续，真机仍要求四项完整。USB 审查包只写临时目录。

# Phase C3 · 7D55 AVC 的 DW51 打包复核

**止步 Level A。** 两套生成代码都将输入原样放入 DW51[6:0]。它们选择的输入不同，
也没有给出该字段内部 bit 0 的独立硬件定义。没有取得 7D55 上经过全部补丁且成功解码的命令捕获。

| 路径与前提 | DW51 完整值 | PIPE 头与长度 |
|---|---|---|
| Intel Xe_LPM+，C2 的 legacy 回退，普通非 HM 路径 | `0x00000009` | `0x70020042`，68 DWORD |
| Mesa MTL，零参考槽、usage=0 | `0x00000002` | `0x7002003f`，65 DWORD |

**Intel media-driver 8d86c52**。以下 Xe_LPM+ 文件位于
`media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/`。

- `mhw_vdbox_mfx_hwcmd_xe_lpm_plus.h:8820–8830` 的 union 只有低七位
  `ReferncePictureMemoryObjectControlState`、优先级 [8:7]、保留位 [31:9] 和整字别名
  `Value`。这里没有嵌套的 `MEMORYOBJECTCONTROLSTATE_CMD` 或 `IndexToMocsTables`。
  同名 cpp 第 1187、1250 行分别初始化命令头和清零 DW51。
- `mhw_vdbox_mfx_impl_xe_lpm_plus.h:224–256` 先完成引用循环。254 行将
  `&cmd.DW51.Value` 交给 InitMocsParams，256 行直接把 `Gen12_7.Index` 赋给低七位。
  `common/hw/mhw_utilities_next.h:602–605` 的**来源**索引占 [6:1]。
  在 C2 条件下从 0x12 取出 9，赋值目标从 bit 0 开始，所以没有第二次左移。
- `media_driver/agnostic/common/codec/hal/codechal_decode_avc.cpp:1670` 仅调用旧接口。
  `Xe_LPM_plus_base/codec/hal/dec/avc/packet/decode_avc_picture_packet_xe_lpm_plus_base.cpp:60`
  经 SETPAR_AND_ADDCMD 构造命令。两处均不能证明 VCS0 最终收到的整数。
  Intel 的 DW65–67 为 slice size streamout（生成头 8989–9018 行）。

**Mesa 27.0.0-devel**。本机 `/tmp/mesa-brw-src/src/intel/` 下所列文件与 f01e9b07 快照逐文件相同。

- `genxml/gen125.xml:3` 经 `gen120.xml:3` 继承 `gen110.xml:2101–2123` 的
  Reference Picture - Attributes。DW51 的类型为 MEMORYADDRESSATTRIBUTES，
  `gen125.xml:220–222` 定义 MOCS 为 [6:0]，优先级为 [8:7]。Gen20 对应
  `xe2.xml:3`，它反向继承 gen125，不能独立佐证 MTL。
- AVC 写入点在 `vulkan/genX_cmd_video.c:797–855`。零槽时 ref_bo 保持 NULL，
  16 个地址不会像 Intel 模型那样回填。该路径还选择 post-deblock 输出。
  `vulkan/anv_private.h:7156–7159,3094–3099` 将 usage=0、external=false 传给
  `isl/isl.c:272–312`，取第 128–134 行的 internal，即 1 左移一位。
  若仅对索引 9 套用该编码规则会得到 0x12，但本例 Mesa 实际策略选择索引 1。

**复验**。设置 `INTEL_MEDIA_SRC`、`INTEL_GMM_SRC` 指向 C2 两份源码，可用 `MESA_SRC` 指定 Mesa 根目录。
运行 [verify_c3.sh](scripts/verify_c3.sh) 生成视频打包器，并用 ASan/UBSan 编译两侧探针。
仅变化引用属性，逐个比较非零输入 1–127 的完整 DW51，127/127 相同。
该测试只验证序列化，表中策略依据上述调用链。不同长度和引用布局不能互相替代作整批认证。

本次 2l（含 2k）离线通过，Intel 条件模型 315/315 DWORD 一致。C2 --bind 实测 GT1 VCS0
PAT3 共 11 块、13 页，绑定前后 stall、hang、missed_irq、dispatch_faults 增量均为零。
没有执行 MFX，首帧、负对照和 GPU wait 均无数据。严格 dyld 脚本未改，本轮未运行 live 模式。
放行仍需 7D55 专属字段说明或同配置成功命令捕获，并复核 DW3、DW18、DW51 和完整批次。

# Phase C2 · 7D55 AVC 单宏块全资源绑定

**Level A 真机绑定通过，未执行 MFX。** DW51 和整包复核见上方 C3。
以下结果取代 C1 的两页重建假设。C1 保留为固定的 315 DWORD 对照输入。

## DW51 的源码结果和硬件边界

固定 media-driver 8d86c52、gmmlib 9bb7b2c。运行带两份源码的
[策略检查](vdbox/avc_policy.py)，本仓 GT1 MOCS 表 16/16 通过，未回读寄存器。

- GmmCachePolicyExt.h 的 XE_LPG.Index 和 mhw_utilities_next.h 的 Gen12_7.Index
  都占 [6:1]。Mhw_SetMocsTableIndex 先右移 1 取 6 位，再写目标 [6:1]，
  保留 bit 0。外存 intra、BSD MPC、MPR、DMV 读写和码流索引 9 得 0x12。
- [Xe_LPM+ 实现](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_impl_xe_lpm_plus.h#L212-L258)
  在引用循环结束后才设置 DW51 指针并直接赋 Index。common MFX 初始化选
  REFERENCE_PICTURE_CODEC，经 Mos_Specific_CachePolicyGetMemoryObject 和
  MosInterface 映射，Xe_LPG 未初始化该 legacy 项，默认 DECODE_INTERNAL_READ_WRITE_NOCACHE
  返回 0x12。取 Index 得 **DW51 = 0x00000009**，没有再左移。历史参考索引 8 不参与。
- codechal_decode_avc 的旧路径和 softlet FixMfxPipeBufAddrParams 都优先使用可用 dummy。
  本例无 dummy、无历史帧，16 槽复用重建基址，16 个 DMV 读槽指向独立默认页。
  普通非 HM 补丁若使用输出索引 3，DW3 为 0x07，引用循环沿用外存 deblock 的补丁指针，
  DW18 从 0x12 变成 0x06。旧 Gen12 AddMfxPipeBufAddrCmd 直接写完整 Value，不能套用。
- **未闭合**。DW51 的生成头仅标注整个 [6:0]。若按通用打包格式解读 0x09，
  硬件将取索引 4、bit 0 为 1。Mesa f01e9b07 的 genX_cmd_video.c 经 ANV_VID_ATTR
  打包 DW51，isl.c 的 MTL 策略左移索引。两条路径不能互证。需 7D55 对应位定义或
  同条件已知成功的最终命令捕获，确认 DW51 的 bit 0 和索引位置，同时核对 DW3、DW18。
  未把源码赋值等同于硬件认可。

## NV12 和映射复验

MTL DDI 的普通解码分配将高度对齐到 32，MOS 取 GetBaseHeight 和 GetRenderPitch。
选无 MMC/CCS 的 Tile4，128 B × 32 行，Tilemode 3，PIPE DW3[10:9] 和 DW61 为零。
Linear 有枚举值，未找到 7D55 AVC 重建支持证据。按
[Xe_LPG 平面公式](https://github.com/intel/gmmlib/blob/9bb7b2c24ce5b1fce3c92c6f8de7e8cf8d8ae9a1/Source/GmmLib/Texture/GmmXe_LPGTexture.cpp#L392-L443)
和 media_sysinfo_mtl.cpp 的 WaAlignYUVResourceToLCU，交错 UV 起点按 tile 对齐，
最后一平面单独向上补到 64 行。下表是单 tile 宽的自有分配，未测 Linux DDI BO。

|可见像素|资源高度|pitch B|UV 行 / 字节|总字节|
|---|---:|---:|---:|---:|
|16×16|32|128|32 / 4096|12288|
|64×64|64|128|64 / 8192|16384|

[独立验证](scripts/verify_c2.sh) 默认离线，校验 C1 与 411 B 码流摘要。C2 调整
SURFACE DW2 高度，DW3=0x480003fb，DW4/5=32，将末尾无写回 FLUSH 和填充改为
QWord PostSync。固定长格式关闭状态流出，不使用额外状态 VA。校验 BSD [21,411)、
码流独占上界、所有活动地址的高低位、目标角色和所需跨度。拒绝缺页、重叠、错误槽位、
错位 fence 和仅两页的重建区。ASan/UBSan 通过，release 的 leaks 为 0。

运行 `native-media/scripts/verify_c2.sh --bind` 复验。8086:7D55 GT1 VCS0 队列下
USERPTR PAT3 绑定 11/11，13 页共 53248 B。自 0x100001000 起依次为批、intra、
deblock、码流、MPC、MPR、当前 DMV、默认 DMV、三页 NV12、PostSync 和独立 fence。
队列与 VM 均销毁成功。绑定前后 stall 0/2、hang 0/1、missed_irq 0、dispatch_faults 0，
四项 Δ=0。此构建排除 EXEC 路径，未测 GPU 访问、解平铺、解码像素或等待时间。
VT 软件参考 Y 256/256、Cb 64/64、Cr 64/64。2l 含 2k 离线通过，严格 dyld 门禁保持原样。

# Phase C1 · 7D55 AVC 单宏块与 1080p MI

**Level A。未提交 MFX。** 25G342 的 VT 软件参考解码 411 B Baseline I_PCM，
Y 256/256、Cb 64/64、Cr 64/64。没有 VCS0 解码像素或解码耗时。

[离线模型](vdbox/test_c1.c) 仅链接图片打包器，输出到标准输出。
[独立对照](vdbox/intel_c1.cpp) 直接调用 Intel MFX 和 MI 构造器，按命名位域赋值。
长格式、外存行缓冲、无历史参考，两个 WAIT、MODE、SURFACE、PIPE、IND、BSP、
PICID、IMG、四组 MFX_QM_STATE、DIRECTMODE、SLICE、BSD、FLUSH（含填充）和 BBE
共 315/315 DWORD 一致，含保留位和高地址。两端均通过 ASan/UBSan。
地址为合成值，重建用页 9、10，与页 2–8 的其他资源分离。没有 GT1 VM 映射、
平台唤醒和状态报告，不能执行。字段相等只验证指定输入的编码。

## 证据与门禁

在 [Stage 2f](../docs/native-bringup/stage2-media13-vdbox-truth.md) 的固定版本上补查以下路径。

|对象|已核实|仍缺的实机证据|
|---|---|---|
|逐资源控制字|外存 scratch、DMV 读写、码流索引 9 写入 [6:1] 得 0x12。当前 IDR 用输出填 16 槽，若 legacy 回退 9 且输出补丁索引 3，PIPE DW3=0x07、DW18=0x06、DW51=0x09。|首要阻断为 DW51[6:0]。缺该设备最终补丁捕获，不能用历史参考索引 8 左移替代。DW3 bit0 和 DW18[6:1] 也需同批复核。|
|GT1 MOCS|本仓 programPatMocs 与表 16/16 核对。输出、历史参考、码流和内部读写分别为 3、8、9、9，GLOBAL/L3 分别为 10c/90、100/50、10c/50、10c/50（十六进制）。|没有当前 GT1 寄存器回读。|
|重建 NV12|PIPE DW1[31:6] 基址最低 64 B 对齐，测试取 4 KiB。关闭 DW3[10:9] 压缩和外存行缓存选择位 bit12。Tile4 为 128 B × 32 行。假设资源尺寸 16×16、pitch 128、U/V 共用偏移 4096、render Y=0，SURFACE DW3=0x480003fb、DW4/5=32。|DDI 可将高度对齐到 32。需实取资源尺寸、pitch、U/V 独立偏移、MMC/CCS 和 BO 范围，不能从可见尺寸推定。|

- [GMM 平台选择](https://github.com/intel/gmmlib/blob/9bb7b2c24ce5b1fce3c92c6f8de7e8cf8d8ae9a1/Source/GmmLib/GlobalInfo/GmmInfo.cpp#L1110-L1113)
  将 MTL 分派给 Xe_LPG。[NV12 计算](https://github.com/intel/gmmlib/blob/9bb7b2c24ce5b1fce3c92c6f8de7e8cf8d8ae9a1/Source/GmmLib/Texture/GmmGen12Texture.cpp#L708-L749)
  取两平面、色度高度向上取半，不能单独推出分配 pitch。
- [资源策略](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/common/os/mos_os.cpp#L861-L900)
  读取资源缓存值，DDI 转换路径另查 usage。
  [Linux 补丁](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/linux/common/os/mos_gpucontext_specific_next.cpp#L779-L803)
  仅在 HM 分支传递 forceDwordOffset。普通路径的共享偏移不会重定向 InitMocsParams 指针。
  外存 deblock 后参考补丁仍指向 DW18，循环结束才直接赋 DW51。
- 25G342 AppleGVA 静态探针通过。AppleIntelICLGraphicsVADriver 的 x86_64 UUID 为
  0BF8E2A8-8F93-30DA-8366-3071828F257A，含 G11 ICL NV12 转换符号。两者均不能证明 MTL 布局。

## 复验

指定 MESA_SRC（f01e9b07）、INTEL_MEDIA_SRC（8d86c52）、INTEL_GMM_SRC（9bb7b2c）
运行 `native-media/scripts/verify_stage2l.sh`，含 2k 和临时 USB 打包。省略 Intel 源码时
仅检查固定摘要。严格 dyld 实测仍返回 2，媒体和 IOKit 对照各命中 16 项，差集为空。

`--live` 在并发测试后运行 [1080p MI](avd_driver/large_mi.c)。每种格式复用同一个
IOSurface，按真实 UV 地址写入，三引擎依次直映 USERPTR，每次只写 Y 4 B 和 UV 8 B，
CPU 校验所有字节含尾部填充。NV12 每次 3,112,960 B，P010 每次 6,221,824 B，六次全通过。
按 VCS0、VECS0、VCS1 顺序，fence 等待分别为 NV12 208.537、268.179、398.211 µs，
P010 306.532、386.405、391.864 µs。无特权计数前后 stall 0/2、hang 0/1（启动/24h）、
missed_irq 0、dispatch_faults 0x0，四项 Δ=0。未测像素处理吞吐。

# Stage 2l · GT1 在途观测、跨进程 IOSurface 与离线 DPB

**本机三路同时在途和双进程回读通过。真实 HEVC I/P 序列仍缺，严格 dyld 门禁仍返回 2。**

从仓库根目录执行 `native-media/scripts/verify_stage2l.sh`。默认离线，
`--live` 增加 GT1 MI 测试，随后执行同模式的 2k 回归并保留退出码。
每个阶段在 `/tmp/native-media-proto/` 打印独立证据目录。仅用私有回放接口。
未安装、未修改引导，未向硬件提交任何编解码或 VEBOX 处理命令。

## 25G342 本机观测

`gop.pxKDGtde/overlap.log` 记录了 27 轮，每轮三个线程各持一个预先绑定的 VM
和队列。三个 EXEC 均返回后，最后一个线程在首次阻塞等待前依次读取三个单调变化的
user fence。三者均未到目标值的轮次为 3、5、6、10、14、17、21、25、26、27。
其余 17 轮只计写回。测试最多尝试 30 轮，取得 10 轮即停止。各次等值等待上限 2 秒。

|GT1 队列|NV12 全分配比对|P010 全分配比对|其中三路同时在途|
|---|---:|---:|---:|
|VCS0|13/13|14/14|5 + 5|
|VCS1|13/13|14/14|5 + 5|
|VECS0|13/13|14/14|5 + 5|

`submit`、`queued`、`snapshot`、`observed` 分别是 EXEC 调用前、返回后、
首次采样前和本线程等值等待返回后的单调时钟纳秒值。最后一项是主机观测上界。
这些数据能证明三个请求同时尚未发出完成信号，不能推断三块硬件的执行单元同时忙碌。

跨进程测试每次创建一块只含合成图案的全局 IOSurface，父进程经 XeVADriver 写入，
子进程通过 ID 查找并核对全部字节，再经同一 bundle 用 VECS0 覆盖标记，父进程复核原页。
进程间仅传 ID 和测试编号。全局 ID 可被其他进程查找，禁止用于用户内容。
两个进程均只写 Y 首 4 字节及 UV 首 8 字节，逐字节检查其余哨兵和页尾。

|生产队列 → 消费队列|420v / NV12|x420 / P010|
|---|---:|---:|
|VCS0 → VECS0|8192/8192|12288/12288|
|VCS1 → VECS0|8192/8192|12288/12288|

四项前后值为 stall 0/2、hang 1/2、missed_irq 0、dispatch_faults 0x22，变化均为零。
release 的三队列宿主、AVD 父进程与四个子进程各自通过 leaks。USB 预检目录
`/tmp/native-media-usb-stage/review.N3PPO1MG` 已校验 ad-hoc 签名、双导出、
临时路径信任值 0、直接依赖、REVIEW.txt 和 SHA256SUMS。完整回归
`run.GKr1Ul68` 的媒体进程与空 IOKit 对照各命中 16 项，差集 0，直接依赖无禁用项。
严格检查照常失败。仓库引用与资产检查 7/7。

## 离线参考与边界

- `vdbox/dpb.c` 管理 16 个短期参考槽。调用方显式释放槽位、提供展开的 POC 和完整性标记。
  IDR 刷新，P 按过去 POC 降序，双向 B 按过去和将来两组排序，低延迟 B 两表均指向过去。
  故障覆盖满表、回收、极值 POC、坏帧、重复或乱序 P、缺失参考、越界槽、截断 NAL 和短输出。
- `vdbox/gop.c` 使用系统软件 VT 编解码 64×64 NV12。按 NAL 解析 slice 类型，
  由无重排的帧序号建立模型 POC，按片生成 Xe_LPM_plus 片段，按 BSD 偏移和长度重建样本，
  先核对码流，再用 VT 按时间戳逐帧比对源像素。AVC 1 I + 7 P，每帧 2 片；
  HEVC 1 I + 7 低延迟 B，每帧 1 片。共 16 帧、98,304 有效字节完全一致。
  DPB 与 GOP 分别通过 ASan+UBSan、TSan、release leaks。
- HEVC PPS 无额外 slice 头位。关闭重排后非 IDR 的 slice_type 仍为 0。
  Main、Main10 和调整关键帧间隔均未得到 P。HEVC P 只验证离线单列表结构。
  参考槽和最近参考是测试模型，未解析完整 MMCO/RPS。其余语法和 scratch 沿用模板，
  无可执行批次。VT 只消费重组码流，不能验证 GPU 解码像素或硬件资源策略。

# Stage 2k · GT1 三引擎与多会话

**25G342 本机 3×10 次并发 MI 回读通过。严格 dyld 审计仍返回 2。**
仅验证私有 XE_REPLAY 的 0x88 表、队列、同步与 IOSurface 原页写回。
硬件编解码、VEBOX 处理和系统自动发现均未验收。

从仓库根目录执行下列入口。默认离线，另加 `--live` 才运行真机 MI 回放及严格 dyld 审计。

```sh
native-media/scripts/verify_stage2k.sh
native-media/scripts/verify_stage2k.sh --live
```

需要 25G342、Xcode、ipsw 和 `MESA_SRC`（默认 /tmp/mesa-brw-src，仅用于生成离线对照）。
本次设置 `INTEL_MEDIA_SRC` 指向 media-driver 8d86c52，`INTEL_GMM_SRC` 指向 gmmlib 9bb7b2c。
省略两者时使用已有固定摘要，跳过外部 Intel 源码复编。USB 预检仅在 /tmp/native-media-usb-stage
下创建独立 review 目录。计数器入口复用 hacktion，子命令只允许 sysctl 和 pmset，缺少四项中任一项就退出。

## 2026-12-27 真机记录

`avd.q1wgYbXf` 的三个线程共用一个 accelerator，各持独立 driver 和连接。
每轮先汇合，再分别 Schedule，三次返回后才 QueryEvents。每次独立 VM、单目标队列、
PAT3 MAP_USERPTR 和 user fence，等值等待上限 2 秒。每个请求使用唯一 Store、PostSync 和 fence 值。
Y 首 4 字节、UV 首 8 字节及其余哨兵全部比对，含分配尾部。未测硬件执行时间重叠。

|GT1 目标（class, instance）|NV12 每次 8192 字节|P010 每次 12288 字节|PostSync / fence|
|---|---:|---:|---:|
|VCS0 (2,0)|5/5|5/5|10/10|
|VCS1 (2,1)|5/5|5/5|10/10|
|VECS0 (3,0)|5/5|5/5|10/10|

- 另通过原有 50 次 AVD 回放及独立探针 2 次 MI 回读。两组前后均为
  stall 0/2、hang 1/2、missed_irq 0、dispatch_faults 0x22。前两项是诊断报告开机以来/24h 计数。
- 私有 xe_transfer 原保留区拆为 instance 和 signature。实例 1 只供 XE_MFX 解码类回放。
  不增加 Apple 能力项。仍限制每个 live driver 一个在途请求。
- 注册表锁保护 accelerator 和 driver 的查找与摘除。每个 driver 的锁保护上下文、资源、事件和队列，
  摘除后等待已进入的调用退出再释放。driver、context、event 均使用进程内不透明 ID，
  不得解引用。调用方负责在卸载前结束表访问，不得在销毁后访问表或能力指针。
- ASan+UBSan 和独立 TSan 分别覆盖宿主与 bundle，4 线程各 100 轮交替共享和独立 driver，
  覆盖参数错误、上下文重建后旧 ID、未等待销毁、查询与删除竞争。release 离线及真机 leaks 均为 0。
- USB 预检复核 ad-hoc 签名、两个 AVD 导出、临时路径信任值 0、REVIEW.txt 与 SHA256SUMS。
  另用 `avd.k7NfdG02` 宿主直接加载 `review.JDVnfxPS` 中的签名文件，复测三路 30 次与原有 50 次均通过。
  bundle 直接依赖仅 CoreFoundation、IOSurface、IOKit、libSystem。
  `run.2GQ6a41B` 的独立 MI 宿主与空 IOKit 对照命中列表逐行相同（各 16，差集 0）。
  默认真机脚本保留严格失败码 2。仓库引用与资产单测 7/7。

## 离线覆盖

|路径|逐 DWORD 对照|VT 参考或限制|
|---|---|---|
|AVC MFX 解码|短 330、长 314，各含外部及内部两版，另核 gen125 299 和布局 302|16×16 420v 全像素|
|HEVC HCP 解码|Main、Main10 各 221|64×64 420v、x420 全像素|
|AV1 AVP 解码|NV12、P010 各 325|64×64 420v 全像素，未测 10 位 VT|
|AVC 编码|ENC/PAK 共用 84|重建 411 字节一致，VT 解码通过|
|HEVC 编码|Main、Main10 各 122|重建 6231、7767 字节一致，VT 解码通过|
|VEBOX|6 组各 44|仅状态布局|

独立 VTCompressionSession 指定 Apple AVC 和 HEVC 软件编码器，禁用硬件，64×64 各输出一个样本
（95、20 字节），核对类型、尺寸和非空负载。硬件属性查询均返回 -12900。
AV1 禁用硬件后建编码会话返回 -12908，未通过编码实测。
上述 PAK 参考由重建片头与参考 PCM 拼合，未向 GPU 提交任何编解码或 VEBOX 包。
Level B 仍缺最终资源补丁与重建分配证据。

本机 AppleGVA 静态核对 `0x01080001` 为 INTEL 4/2，默认候选、单实例、多实例和离线 ID 检查通过。
下文矩阵中的 ICL 为 4/8。分类与能力记录分开，无法据此认定相同的 profile、上限或硬解能力。

# Stage 2j · Media 13.00 AVC PAK 与 HEVC Encode

**25G342 本机通过 328/328 DWORD 离线对照、三份 VT 参考帧和 50 次 GT1 MI 回放。
严格 dyld 审计仍返回 2。** 真机只验证映射、标记写回与事件生命周期。没有提交编码或解码包，
没有生成硬件码流，也没有验证系统自动发现。

### 离线核验

按 Stage 2h 的命令复验。设置 `INTEL_MEDIA_SRC` 指向 Intel media-driver
`8d86c52ce485cf134c6a6da919743273d1e34cdb` 以重编 [字段对照程序](vdbox/intel_encode.cpp)，
未设置时仅核对该版本输出的固定 SHA-256。本机 run.UEV4IyZz 使用 Intel 源码及 gmmlib 9bb7b2c。
[打包器](vdbox/encode_pak.c) 参照
[MFX 头文件](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_hwcmd_xe_lpm_plus.h)、
[MFX 构造函数](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_hwcmd_xe_lpm_plus.cpp)
和 [HCP 头文件](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_hcp_hwcmd_xe_lpm_plus.h)。
对照包含构造默认值、保留位、有效位长、仿竞争标志、跳过字节和填充。

|QP 26 单 I 片|PIPE_MODE_SELECT|IMG/PIC|FQM|SLICE|INSERT（含负载）|合计 DWORD|
|---|---:|---:|---:|---:|---:|---:|
|AVC Baseline 16×16|5|21|34|11|5+4+4|84/84|
|HEVC Main 64×64|7|41|34|13|8+10+5+4|122/122|
|HEVC Main10 64×64|7|41|34|13|8+10+5+4|122/122|

- 仅覆盖平坦 4×4 帧内 FQM 和上述状态片段，缺少完整资源及 MB/CTU 编码对象，禁止提交。
  [核验脚本](vdbox/verify_encode.py) 从实际 INSERT 还原 AVC SPS/PPS 或 HEVC VPS/SPS/PPS
  及 IDR 片头，执行仿竞争插入，接上独立参考样本的 PCM 数据。三帧分别与参考的
  411、6231、7767 字节完全一致。VT 请求关闭硬件解码，420v 和 x420 全部像素通过，
  Main10 的十位 Y/Cb/Cr 为 324/360/960。结论限于这些样本。
- 私有 XE_REPLAY 的 AVC ENC 0x20/0x40 与 PAK 0x20/0x80 共用离线打包器。
  HEVC Encode 使用私有 0x20/XE_HEVC_ENCODE，不填入 Apple 能力表。
  QP 默认 26，覆盖 0..51，拒绝 52 和 UINT32_MAX。描述符接受 7680×4320，拒绝零尺寸和越界。
  回放限定 64×64。独立 HEVC 打包器按 32 对齐，覆盖 8K 边界。AVC 按 16 对齐，
  宽高减一及下一片纵坐标受 8 位字段限制，最多 256×255 宏块且总数不超过 36864，
  拒绝 8K。AVC 离线仅接收 NV12，P010 在 AVC 真机路径只测传输。

### 本机回放与预检

- avd.vDugBA4H 连续 10 轮交替 NV12/P010，每轮原有 VCS0 和 VECS0 各一次，
  新增 VCS0 ENC、PAK、HEVC 各一次。输入 IOSurface 与 type 5 首个独立输出页通过
  PAT3 MAP_USERPTR 绑定。仅执行 MI_STORE_DATA_IMM、MI_FLUSH_DW 和 user_fence。
  QueryEvents 后逐字节核对输入未变及输出 4096 字节（偏移 0 和 8 为标记）。
  MI 未读取输入像素。缺页、短页、在途释放均被拒绝。
- ASan/UBSan 离线通过，离线及真机 leaks 均为 0。dispatch_faults=0x22、
  missed_irq=0、hang=1/2、stall=0/2 前后不变。仓库单测 7/7，原 AVC/HCP/AVP/VEBOX 对照通过。
- review.XvyvItxj 临时 USB 预检通过，复核 ad-hoc 签名、双导出、依赖、四组编码回放及校验和。
  临时路径信任值为 0。未安装或写 USB。
- build_stage2_media.sh 的直接依赖和导入通过。严格 dyld 审计中，空 IOKit 程序与媒体宿主
  匹配的 16 个映像逐行相同，additional.hits 为空。保留失败状态，不能宣称进程零加载相关系统映像。

# Stage 2i · Media 13.00 AV1 AVP 与 VEBOX

**25G342 本机实测通过 914 DWORD 离线对照、VT AV1 软件参考解码和 AVD 20 次 MI 回读。严格 dyld 审计仍失败。**
复验沿用下方 Stage 2h 的三条命令。设置 `INTEL_MEDIA_SRC` 才会重编 Intel 对照程序，
否则仅比对固定 SHA-256。未安装驱动、未写 USB，未验证硬件解码、色彩转换或系统自动发现。

### 命令布局

[intel_avp_vebox.cpp](vdbox/intel_avp_vebox.cpp) 直接编译 Intel media-driver 8d86c52 的
[AVP](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_avp_hwcmd_xe_lpm_plus.h)、
[VDENC](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_vdenc_hwcmd_xe_lpm_plus.h)、
[VEBOX](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/mhw_vebox_hwcmd_xe_lpm_plus_next.h)
及配套构造函数。该版本 VEBOX 文件名含 `_next`。本机 run.KL38cBxO 对照包含所有保留字。

- [AVP](vdbox/av1_avp.c) 的 PIPE_MODE_SELECT、SURFACE_STATE、PIPE_BUF_ADDR_STATE、
  IND_OBJ_BASE_ADDR_STATE、PIC_STATE、SEGMENT_STATE、TILE_CODING、BSD_OBJECT 和
  VD_PIPELINE_FLUSH 分别为 7、5、212、9、76、4、7、3、2 DWORD。
  NV12 和 P010 Tile4 各 325/325。输出、占位参考、码流和外部行缓存 MOCS 为 3、8、9、9。
  P010 仅验证布局，复用 8 位样本的 BSD 区间。未分配真实 CDF、参考图或完整解码资源。
- [VEBOX](vdbox/vebox.c) 每组 STATE 21、输入和输出 SURFACE_STATE 各 9、
  TILING_CONVERT 5 DWORD。NV12、P010、BGRA8 同格式 Linear 与 Tile4 双向各 44/44，
  共 264/264。格式转换和像素正确性仍需独立验证。
- 私有 XE_REPLAY 离线上下文按 64×64 NV12 或 P010 构造 AVP 和 Linear 到 Tile4 的
  VEBOX 片段，逐字读回。真机拒绝这两个私有变体。合成地址仅用于字段测试，禁止提交。

### 参考像素与真机传输

[35 字节样本](vdbox/av1_frame.h) 来自自制 64×64 纯红图，按本仓 MIT 授权。
生成时用 Pillow 11.3.0 的 `Image.new("RGB", (64,64), "red")` 保存 AVIF，
参数 `quality=100, subsampling="4:2:0"`，取 mdat 负载，含时间分隔、序列头和帧 OBU。
构建及运行均不需要编码器。系统 VT 的 av01 会话请求关闭硬件加速，25G342 默认返回
-12906。仅参考进程使用私有选项 `EnableAppleOnlySWAV1`，硬件属性查询返回 -12900。
截断序列头返回 -12909，同会话有效帧输出 420v，Y=82、Cb=91、Cr=240，
分别通过 4096、1024、1024 个样本。未验证 10 位 VT AV1。

- avd.BxBzSL2D 在同一宿主进程连续创建并销毁 10 轮实例，按轮交替 NV12 和 P010。
  每轮 VCS0 后接 VECS0，仅执行 MI_STORE_DATA_IMM、MI_FLUSH_DW 和 user_fence。
  各引擎各格式 5 次，逐字节核对 8192 或 12288 字节，共 204800 字节。
  队列或 VM 销毁失败会使事件失败。离线 ASan/UBSan 通过，离线和真机进程 leaks 均为 0。
  dispatch_faults=0x22、missed_irq=0、hang=1/2、stall=0/2 均无增量。
- review.zAhhCsEd 临时 USB 预检通过，签名、导出、依赖、离线回放和校验和均已复核。
- build_stage2_media.sh 独立另跑两次 MI。仓库测试 7/7，直接依赖和导入通过。
  严格 dyld 检查返回 2，IOKit 空对照与宿主的 16 个匹配映像逐行相同，additional.hits 为空。
  保留原门禁，不能宣称进程零加载 Metal 或 GPUCompiler 相关系统映像。

# Stage 2h · Media 13.00 HEVC 与 P010

**离线命令布局、VT Main 参考解码、AVD 双引擎 MI 回读和临时打包通过。严格 dyld 审计仍失败。**
仅面向 8086:7D55 / 25G342。真机仅使用既有 MI_STORE_DATA_IMM、MI_FLUSH_DW
和 user_fence。未提交 HCP/MFX，未测试硬件解码、系统发现或白果对照。

## 复验与证据

在仓库根运行。前两条会实际提交 MI，第三条只构建和离线检查。

```sh
INTEL_MEDIA_SRC=/path/to/media-driver native-media/scripts/build_stage2_media.sh
native-media/scripts/build_stage2_avd.sh
native-media/scripts/stage_usb_media.sh
```

- [Intel 8d86c52 HCP](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_hcp_hwcmd_xe_lpm_plus.h)
  和[同版 VDENC](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_vdenc_hwcmd_xe_lpm_plus.h)
  作为独立 C++ 对照。设置 INTEL_MEDIA_SRC 后按字段填充官方结构，逐字比较整个输出，含保留位和默认值。
  未设置时仅校验已固定的对照 SHA-256。PIPE_MODE_SELECT、SURFACE_STATE、
  PIPE_BUF_ADDR_STATE、IND_OBJ_BASE_ADDR_STATE、PIC_STATE、SLICE_STATE、
  BSD_OBJECT、VD_PIPELINE_FLUSH 依次为 7、5、121、29、41、13、3、2 DWORD。
  Tile4 取 MOS_TILE_4_GMM=3，pitch 128，UV 行 64，输出、参考、码流及外部行缓存
  的 MOCS 分别为 3、8、9、9。地址为合成的 48 位页对齐地址。仅验证固定图像的八条命令，
  不证明资源尺寸、完整硬件初始化或可执行性。
- 本机 run.B3VYNMss 使用上述 Intel 头文件，Main 和 Main10 各 221/221 DWORD，
  仓库测试 7/7，四项故障增量为 0。build_stage2_media.sh 最终返回 2。
  仅链接 IOKit 的空程序和真机宿主均加载相同 16 个匹配系统映像，additional.hits 为空。
  直接依赖与导入检查通过，保留严格进程加载门槛。
- [手写码流](vdbox/hevc_frame.py) 生成 6231 字节 VPS/SPS/PPS/IDR_W_RADL，
  64×64 Main，四个 32×32 I_PCM CTU。VT 请求关闭硬件加速，硬件属性查询返回
  -12900。截断样本返回 -12909，正常样本 Y=81、Cb=90、Cr=240，共 6144/6144。
  Main10 只验命令布局及 x420 传输。
- 私有 XE_REPLAY 离线 Schedule 使用 16×16 AVC 长格式、64×64 HEVC Main/Main10
  固定模型。get_context 键 2 返回最近一次构造长度，键 3+i 读取 DWORD i。
  真机分支不提供这些键。加 --offline 可单独运行 AVD 离线检查。
- 2026-12-27 本机 avd.7UnsbKwJ，ASan/UBSan 无报错，release 离线 leaks 为 0。
  VCS0、VECS0 各自通过线性 420v 8192/8192 和 x420 12288/12288 字节对比。
  x420 使用 HEVC 1/0x800 上下文，双平面行距 128，UV 偏移 8192。
  直接 PAT3 MAP_USERPTR 原页，核对 Y 首 4 字节、UV 首 8 字节及全部未写哨兵。
  dispatch_faults=0x22、missed_irq=0、hang=1/2、stall=0/2 均无增量。
- stage_usb_media.sh 在 /tmp/native-media-usb-stage/review.XXXXXXXX/ 独立构建并复验
  plist、ad-hoc 签名、两个导出、直接依赖、路径函数返回 0 及 SHA256SUMS。
  参阅 REVIEW.txt。脚本不安装、不写 USB，不触发真机提交。

## Stage 2g · XeVADriver 隔离宿主

**25G342 本机通过 AVD 表到 GT1 的 MI 传输验证。** 在仓库根运行
`native-media/scripts/build_stage2_avd.sh`。脚本会实际提交 VCS0 和 VECS0。
产物在 `/tmp/native-media-proto/avd.XXXXXXXX/{sanitize,release}/`，
只对临时 bundle 做 ad-hoc 签名。单独运行 `host <bundle 内 Mach-O 绝对路径>`
仅测试离线生命周期。加 `--live` 才打开 IntelXe。先检查路径信任，再 dlopen 和
dlsym。release 只导出两个 AVD 入口，直接依赖 CoreFoundation、IOSurface、
IOKit 和 libSystem。

[实证 ABI](../docs/native-bringup/stage2-applegva-avd-abi.md) 和
[隔离协议](avd_driver/xe_avd.h) 分开维护。表长 0x88，未确认的顶层 +28/+40
留空。私有协议使用 XE_REPLAY 和独立 renderer 0x7d55，不冒用 ICL 身份。
能力头记录 3 个引擎和 0x24 个槽，仅填写 AVC Decode、ENC、PAK 和 HEVC Decode
四项，其余为零。服务选择、描述符输出、纹理导入、参数键 1 和 MI payload
仅供宿主重放。四条路由共用二级 init/exec。离线事件在 wait 时完成。
Stage 2k 起同一 driver 内串行，不同 driver 可并发。每个命令链以首项为传输请求，检查全链，事件句柄保留至 DeleteDriver。
真机每个 driver 仅允许一个在途请求，Rendering 仅为逻辑句柄。

2026-12-27 本机 `avd.w8BbFnUA`。ASan/UBSan 覆盖错误输入、越界、坏上下文、
跨 driver、循环链和有未完成事件时提前销毁，release 离线 leaks 为 0。
真机从 Create、CreateDriver、CreateContexts 到 Schedule、QueryEvents，
VCS0 和 VECS0 各测得 test=2、wait=1。64×64 420v IOSurface 原页映射，
MI_STORE_DATA_IMM 写 Y 前 4 字节，MI_FLUSH_DW PostSync 写 UV 前 8 字节，
user_fence 同步后逐字节核对两处写入及其余哨兵，各 8192/8192。
dispatch_faults=0x22、missed_irq=0、hang=1/2、stall=0/3 前后未变。
未提交 MFX，未验证编解码、系统自动发现或白果对照。

旧脚本 `build_stage2_media.sh` 在 `run.Wil5WT2l` 通过 VT 411B 参考解码、
Xe_LPM+ 离线逐字核对和 7/7 单测。严格 dyld 审计仍返回 2。
仅链接 IOKit 的对照也命中相同 16 个系统映像，additional.hits 为空。
直接依赖通过不代表进程内无间接加载。

## Stage 2f · GT1 AVC 资源核对

**Level A，禁止提交 MFX。** 新增 [逐资源核对](vdbox/avc_policy.py)。
Xe-LPG 输出、有效参考、码流及外部行缓存的策略索引依次为 3、8、9、9。
无历史参考且无 dummy 时 16 项地址回填当前输出。DW51 与外存 DW18 仍缺最终命令记录。
Tile4 几何已核对，实际分配的 pitch、UV 行和压缩状态未取证。
[证据、条件推导和剩余门禁](../docs/native-bringup/stage2-media13-vdbox-truth.md)。

使用 [media-driver 8d86c52](https://github.com/intel/media-driver/tree/8d86c52ce485cf134c6a6da919743273d1e34cdb)
和 [gmmlib 9bb7b2c](https://github.com/intel/gmmlib/tree/9bb7b2c24ce5b1fce3c92c6f8de7e8cf8d8ae9a1)
的源码根目录分别设置并导出 `INTEL_MEDIA_SRC`、`INTEL_GMM_SRC`。

```sh
# 只读离线核对
python3 -B native-media/vdbox/gt1_truth.py "$INTEL_MEDIA_SRC" "$INTEL_GMM_SRC"
# 完整回归，包含真机 MI 写回
native-media/scripts/build_stage2_media.sh
```

缺少 GMM 源码时显式跳过 2f 策略核对。完整脚本在证据目录写入 `gt1-policy`。
旧 330/314 DW 片段仍用合成地址和 Linear 布局，仅作离线字段回归。
严格 dyld 审计仍返回 2，详见下文。

## Stage 2e · 7D55 GT1 媒体通道

**Level A。** 系统 VideoToolbox 参考解码 384/384 字节匹配。独立的
[xe_lpm.c](vdbox/xe_lpm.c) 只生成短格式 330 DW 和长格式 314 DW 图片片段。
两者已逐字核验，未向 GPU 提交 MFX。真机 VCS0 和 VECS0 仅运行 MI 写回，
各 8192/8192，四项计数器无新增。严格 dyld 审计仍返回 2。
AppleGVA 4/2 与 4/8 分类不同，所查分支无法证明两者能力等价。
详见[字段、证据和未通过的硬件门禁](../docs/native-bringup/stage2-media13-vdbox-truth.md)。

构建脚本同时检查内核 MTL 表 16 项及外部、内部 Rowstore 两组长短格式。
设置 `INTEL_MEDIA_SRC` 为 [Intel 8d86c52](https://github.com/intel/media-driver/tree/8d86c52ce485cf134c6a6da919743273d1e34cdb)
源码根目录，还会核对 19 个位域、4 个缓存基址和 14 种命令。脚本会运行 MI 实测。
单独运行 `python3 native-media/vdbox/gt1_truth.py "$INTEL_MEDIA_SRC"` 只读源码。
GT1 驱动写表路径确认 cached=1、通用 UC=9，仍缺逐资源策略和重建布局，禁止提交解码。
可用
`python3 native-media/vdbox/verify.py "$out" "$INTEL_MEDIA_SRC"`
对产物追加 Intel 14 种命令头和长度检查，第二个参数为文档所列版本的源码根目录。
该命令只读文件。VT 参考程序单独链接 VideoToolbox、CoreMedia、CoreVideo、
CoreFoundation 和 libSystem，未链接进真机队列程序。

## Stage 2c 历史对照

**Level A 离线短格式通过。双队列 MI 写回通过。严格 dyld 零 Metal 门禁未通过。** 仅验证命令流、同步和进程内线性 NV12 映射。未执行 AVC 解码、视频增强或系统 VT 发现。新增源码采用 MIT。

在 25G342 x86_64、IntelXe 已运行的目标机上，从仓库根运行
`native-media/scripts/build_stage2_media.sh`。需要 Xcode 工具、ipsw、Python 3 和本机 Mesa 源码（默认 /tmp/mesa-brw-src，MESA_SRC 可覆盖）。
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
|VCS0|31.750|712.184|24365870|9182736455463728|7d55000012345678|8192/8192|
|VECS0|29.145|33.757|24365871|9182736455463729|7d55000012345679|8192/8192|

耗时分别为主机 EXEC、WAIT_USER_FENCE 调用耗时，包含调度开销。
每队列一份 64×64 420v 双平面 IOSurface，写 4 + 8 字节，余下像素及分配尾部维持
0xa5。CPU 在 IOSurfaceLock 只读锁内逐字节比较。GPU 地址分别为 0x200000、
0x201000，独立 fence 位于批页 +128。每队列独立 VM，超时 2 秒，失败停止。
三次 counters（脚本开始、提交前、提交后）均为 dispatch_faults=0x2，提交差值为 0、
missed_irq=0、hang=0/4、stall=0/7（后两者为本次启动/24h）。无新增。
仓库 references 和 asset_hygiene 共 7 项通过。无白果对照。

四个离线程序只链接 libSystem。真机程序 otool 直接依赖只有 IOKit、CoreFoundation、IOSurface、libSystem。无 Metal API、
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
尚未迁移至 IOAccelerator VideoContext。此次产物目录为 /tmp/native-media-proto/run.VxeXZZHH。
严格审计返回 2。未让解码命令进入 live 程序。

### Level A 复现与适用范围

本机 Mesa f01e9b07a91f7e7ab730edfbb383b083f146067b 的
src/intel/vulkan/genX_cmd_video.c 734–1064 只实现 AVC 短格式解码。
gen125.xml 导入 gen120.xml 和更早定义。脚本临时生成 video 引擎 gen125_pack.h。
[reference.c](vdbox/reference.c) 用该头按字段独立打包，未链接 Mesa 驱动。
[decode.c](vdbox/decode.c) 用纯 C11 生成固定样本，输入和输出均为文件流。
[verify.py](vdbox/verify.py) 逐 DWORD 比较 299 个字，含保留位与地址高位。
另对 Xe_LPM+ 布局样本检查 302 个字及命令边界，其共用字段沿用 gen125 预期，
没有独立验证全部 Media 13.00 语义。两个样本都禁止提交。

[frame.c](vdbox/frame.c) 生成 411 字节 Annex B。SPS/PPS 使用四字节起始码，
IDR 使用三字节起始码。Baseline 66、level 10、POC type 0、帧号/POC 均 0，
逐行 1×1 MB，CAVLC，I slice，mb_type 25，关闭去块。I_PCM 为平面
Y=81 ×256、Cb=90 ×64、Cr=240 ×64，预期 NV12 的 UV 为 90/240 交错。
独立解析器核对 Exp-Golomb、对齐、全部样本、尾位及无防竞争字节需求。
逐字节翻转最低位的 411 个负例均被拒绝。未使用解码器做像素对照。

|gen125 起始 DW|命令及长度（DWORD）|字段与条件|
|---|---|---|
|0、5|MI_FLUSH_DW 5、MI_FORCE_WAKEUP 2|invalidate=1，Mesa 覆盖长度为 2，分配 5 字，第五字为 0。MFX power well=1，mask=768|
|7、8、13|MFX_WAIT 1、MFX_PIPE_MODE_SELECT 5、MFX_WAIT 1|两次 sync=1，AVC decode、短格式 VLD、post-deblock 输出|
|14|MFX_SURFACE_STATE 6|16×16、pitch 64、UV 行 16、PLANAR_420_8、交错|
|20|MFX_PIPE_BUF_ADDR_STATE 65|post、intra、deblock 分别为测试页 1、2、3，空参考表|
|85、111|MFX_IND_OBJ_BASE_ADDR_STATE 26、MFX_BSP_BUF_BASE_ADDR_STATE 10|码流页 4，BSD/MPC、MPR 页 5、6|
|121、148|MFD_AVC_DPB_STATE 27、MFD_AVC_PICID_STATE 10|空 DPB，16 个无效 ID 为 ffff|
|158|MFX_AVC_IMG_STATE 21|FrameSize=1，宽高减一为 0，FrameMBOnly、Direct8x8、4:2:0、L0/L1 默认各 1、实际参考数 0|
|179、197|MFX_QM_STATE 各 18|AVC 4×4 intra/inter 各 48 个 16，尾部清零，无 8×8 变换|
|215|MFX_AVC_DIRECTMODE_STATE 71|DMV 写页 7，参考地址和 POC 为 0|
|286|MFD_AVC_BSD_OBJECT 7|起点 21 指向 65h，长度 390，最后一片，含 Mesa 四项容错位。单片无 SLICEADDR|
|293、298|MI_FLUSH_DW 5、MI_BATCH_BUFFER_END 1|离线样本的封尾，未声称 Mesa 解码函数自身发出这两条|

测试页地址为 4 GiB + 页号 × 4096。anv_video.c 的 get_h264_video_mem_size
与会话要求给出单 MB 行缓冲 64、256、128、128 字节，各按 4096 对齐。
anv_video_get_image_mv_size 给出 128 字节 DMV，anv_image.c 的 add_video_buffers
按 64 对齐。MTL_CONFIG 的 CPU WB coherent PAT 为 3。ANV_VID_ATTR 逐 BO 计算
MOCS，样本统一填 2 只验证位域，不能推出真实缓存策略。

### 停在 Level A 的依据

另核对 Intel media-driver 8d86c52 的
[命令定义](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_hwcmd_xe_lpm_plus.h)、
[命令头](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_hwcmd_xe_lpm_plus.cpp)、
[图片顺序](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus_base/codec/hal/dec/avc/packet/decode_avc_picture_packet_xe_lpm_plus_base.cpp)
与[片级条件](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus_base/codec/hal/dec/avc/packet/decode_avc_slice_packet_xe_lpm_plus_base.cpp)。

- Xe_LPM+ 的 PIPE_BUF_ADDR_STATE 为 70020042h，68 字，新增 DW65–67 slice-size streamout。gen125 为 7002003fh，65 字。对照样本关闭该输出，新增字清零。SURFACE DW3 低两位在 Xe_LPM+ 为 Tilemode，线性取 0，原样本 Y walk 的 1 会表示 64K。
- 两侧均在模式选择前后等待。短格式由硬件解析 slice header。长格式省略 DPB_STATE，按片发 MFX_AVC_SLICE_STATE 再发 BSD。I 片通常省略 REF_IDX（10 字）与 WEIGHTOFFSET（98 字），dummy reference 路径可补 REF_IDX。非 I 片按参考和权重条件处理。Xe_LPM+ SLICE_STATE 为 71030009h、11 字，gen125 为 10 字。未生成长格式，未把 Mesa 编码器当解码依据。
- 未证实 7D55 当前 stepping 对上述长度、tile、压缩、最小线性目标、DMV/dummy reference 和间接上界的全部要求。尚缺各 BO 的 MOCS/PAT 配对、GT1 唤醒及 WAIT/flush 完成语义、错误状态回读与恢复验证。禁止 Level B。8192 字节 MI 对照不代表解码像素。

## AppleGVA 静态只读探针

从本机 dyld cache 提取 AppleGVA 和 VideoToolbox 到临时目录，校验 UUID、代码摘要、调用目标和符号。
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

### 三个 Intel ID 的路由差异

|25G342 静态谓词|01080000|01080001|01080080|
|---|---|---|---|
|KE1 输出 +4/+8|4/1|4/2|4/8|
|PluginConnect、工厂本地 ID 检查|通过|通过|通过|
|默认 Intel 候选与单实例入口|排除|候选|候选|
|显式设备匹配后多实例的 ID 检查|通过|通过|通过|
|离线工厂与销毁函数的 ID 检查|通过|通过|通过|
|AVC 解码/编码、HEVC 解码/编码|默认路径受阻|未证明等价|ICL 分类，未实测|
|最大尺寸、profile、level|未知|未知|未知|

单实例 598c25 → 59f7a6 → 59f956 → 59fbac，59f976 清零 EDX。
59fca9 先要求 +461=0、+463 非零，59fcc5 从 +428 读 ID。无符号差值
ID−01080001h 必须小于 32 且命中掩码 8000808bh，另收 01080080h。
因此 00 无法进入该 Intel 候选槽。后续还有板号与 flow 选择。59f6d6 的
RIP 相对地址落在 __DATA 的 AVD_CreateAVDAccelerator，结果存到 +438。
59f90e、5a01cd、5a0491 分别为单、多、离线工厂调用。销毁经 +440。

计数 59844f → 59fb3c 和多实例 598992/598b48 → 5a001c 都调用 59fbac。
EDX 非零时 59fbfe 检查 +460=1、+458 等于设备键、+463 非零，直接走
59fe8f，不经默认掩码。该分支只说明可能入选。共享 CreateContexts 在
59b7e4 取 +10 接口及 +18 实例，检查 +7b0 状态后在 59b837 调接口 +18。
5b096c、5d1e02、62a987 等调用该入口。插件回调可另行拒绝。

KE1 getParam 5c96ba 的 selector 0 将类别写给调用者，随后读取独立能力记录，
5c97cd 调接口 +80，成功时写 +18 及后续数据。此段未见按输出代际再分流。
仅凭分类无法断言 4/2 与 4/8 拥有相同能力，也未证实四种 codec 统一按代际禁用。

|检查点|本机二进制证据|
|---|---|
|AVC 解码|5bc65c 比较 profile_idc 144，5bc693 检查 frame_mbs_only 与附加条件，错误分支 5bc6a0|
|AVC 编码|5d6cdc 有 Baseline/CABAC 冲突，616f74、616f8f、61715f 检查 level 的 MaxFS 和尺寸边界|
|HEVC 解码|6122b1 有位深变化限制。VT 26389c、2638ab 以 hvc1、dvh1 查询 609ca9，导出 SupportedProfiles、PerProfileSupport、MaxDecodeLevel、IsHardwareAccelerated 键|
|HEVC 编码|VT 483135 的硬件帧重排查询经 48316d 和 483182 读取设备属性，不能据此推导完整编码支持|
|系统发现|VT 地址省略 0x7ff815。673b18 动态解析 GVA 接口，673b80 调 +30。27aacb 带硬件要求调用 VTSelectAndCreateVideoDecoderInstance|

**结论** 排除 00 作为默认发现的无损替代。01 与 ICL 通过所查 ID 谓词，仍缺真实
插件返回的能力记录、VT 逐 profile/分辨率建会话和像素实测。未授权或采用任何
替代 ID。未安装插件、伪装设备、调用私有工厂或修改系统配置。

### 四路 Tile4 离线交接

运行 `native-media/scripts/verify_pipeline.sh`，或由临时审查包脚本生成 pipeline.txt。
四个独立线程在首帧同时持有解码表面，分别回放 AVC、HEVC Main10、AV1 8/10 位命令。
解码完成后释放 scratch，补足 PAK 末平面填充。CSC 和编码分别持有同一 YUV 地址，
显示端持有独立 BGRA8 或 RGB10A2 表面。按代号拒绝过期释放、重复释放和提前复用。
每路 200 轮包含 flush、reset、CSC 和编码错包各一次，下一帧从 IDR 恢复。
这些是 CPU 命令和所有权测试，未验证真实像素、IOSurface 映射、硬件栅栏或 VCS0/VECS0 提交。
DW51 bit 0 仍限 Level A。
