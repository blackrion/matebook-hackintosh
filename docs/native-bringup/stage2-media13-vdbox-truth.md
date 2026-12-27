# Stage 2f · Meteor Lake 7D55 / GT1 / Media 13.00

**2026-12-27，Level A。未提交 VCS0 AVC，硬件 Y/Cb/Cr 无样本。**
本机 `kmutil showloaded` 仍为下文的 IntelXe 0.1.8、UUID 3882B73C-1C1E-335D-8310-FB5E260663C0。
[离线检查](../../native-media/vdbox/avc_policy.py) 读取两个 Intel 源码树和本仓 GT1 表。
它检查源码模式，未执行 Linux GMM 分配器，未回读 GT1 MMIO。

## 逐资源 MOCS 与最终写入顺序

[DecodeBasicFeature](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/common/codec/hal/dec/shared/features/decode_basic_feature.cpp#L114-L122)
标注输入和输出。[AVC packet](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/common/codec/hal/dec/avc/packet/decode_avc_picture_packet.cpp#L130-L201)
为四个外存 scratch 指定 INTERNAL_READ_WRITE_CACHE。
[Xe-LPG usage](https://github.com/intel/gmmlib/blob/9bb7b2c24ce5b1fce3c92c6f8de7e8cf8d8ae9a1/Source/GmmLib/CachePolicy/GmmXe_LPGCachePolicy.h#L204-L215)
按 [GMM 表](https://github.com/intel/gmmlib/blob/9bb7b2c24ce5b1fce3c92c6f8de7e8cf8d8ae9a1/Source/GmmLib/CachePolicy/GmmXe_LPGCachePolicy.cpp#L389-L401)
从索引 1 开始匹配 L3、Lookup、GO、L4，8 和 15 同值取 8。以下编码只列 [6:1] 的贡献。

|资源与位置|usage（省略 DECODE_）|索引|index << 1|本仓 GLOBAL / L3|
|---|---|---:|---:|---|
|PIPE DW3 长格式 Pre 或 DW6 短格式 Post|OUTPUT_PICTURE|3|0x06|10c / 90|
|实际有效历史参考，当前 IDR 无此项|INPUT_REFERENCE|8|0x10|100 / 50|
|IND_OBJ DW3|INPUT_BITSTREAM|9|0x12|10c / 50|
|PIPE DW15、18 与 BSP DW3、6 外存|INTERNAL_READ_WRITE_CACHE|9|0x12|10c / 50|

内部行缓存只用 bit12 和缓存基址。外存 DW18 还有后续写入风险。
[Linux MOS](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/linux/common/os/mos_interface.cpp#L1445-L1510)
对未初始化的旧 PRE/POST/REFERENCE_PICTURE_CODEC usage 优先回退到
DECODE_INTERNAL_READ_WRITE_NOCACHE（9）。[地址补丁](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/common/hw/mhw_utilities_next.cpp#L75-L121)
只覆盖 [6:1]，保留 bit0。若旧 usage 回退到 9、输出按 3 补丁，则 Pre/Post 低七位为 0x07。

## 空参考列表与 DW51

[GetValidReference](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/common/codec/hal/dec/avc/features/decode_avc_reference_frames.cpp#L118-L145)
在无可用参考时返回当前输出。packet:342–369 先选有效 dummy，否则按此路径填满 16 个空槽。
PIPE DW19–50 写 Y 基址，逻辑参考列表仍为空。
[Xe_LPM_plus](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_impl_xe_lpm_plus.h#L188-L259)
循环中只改 shared offset，循环后才把 MOCS 指针切至 DW51，并向 [6:0] 直接赋未移位的 Gen12_7.Index。
上述回退条件下，此处得到 **0x09**。循环中复用的指针仍可能指向外存 DW18，
若最后以当前输出补丁则 DW18 低七位从 0x12 变为 0x06。
缺同版本 7D55 完成所有 patch 后的 DW3/6、18、51 捕获，不能把条件推导当安全提交值。

## 单宏块 NV12

[MTL 7D55](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/linux/Xe_M_plus/ddi/media_sysinfo_mtl.cpp#L131-L188)
关闭 FtrTileY。[DDI](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/linux/common/ddi/media_libva_util_next.cpp#L140-L189)
普通内部解码 NV12 选 TILING_Y，高度对齐 32，宽度对齐 8。
[GMM 自动选择](https://github.com/intel/gmmlib/blob/9bb7b2c24ce5b1fce3c92c6f8de7e8cf8d8ae9a1/Source/GmmLib/Resource/GmmResourceInfoCommonEx.cpp#L99-L136)
在无显式 tiling 的上述平台为 planar YUV 选 Tile4（MOS_TILE_4_GMM=3）。
GmmGen12Platform.cpp:137 和 [本仓显示侧](../../intelxe-mtl/kernel/IntelXeFB/IntelXeUma.h#L205-L225)
均给出 128 B × 32 行。显示代码只接收 cpp 4/8，无法证明 NV12 分配。

packet:258–294 从资源取宽高、pitch 和 tilemode。无压缩、最小整 tile 分配假设下，
pitch 128、UV 起点 4096、renderY=0 对应 DW3=0x480003fb、DW4 U 行 32、X=0。
DW5 需独立取 V 元数据。该命令使用 YOffsetForUCb，未见单独的 UVPixelOffsetUDirection 写入。
仍需实取宽高、pitch、U/V base 与 render offset、MMC/CCS 和 BO 大小，验证 CPU 解包与 IOSurface 一致。
默认 Tile4 路径不能证明所有 Linear 均非法，也不足以放行 64 B Linear。
下文 Stage 2e 的提交前后序列门禁继续有效。

## 本机回归

411 B VT 参考 Y 256/256、Cb 64/64、Cr 64/64。四组 Xe_LPM+ 长短格式、14 种命令、
19 个位域、4 个缓存基址、16 项本仓表及仓库测试 7/7 通过。
MI VCS0、VECS0 各 8192/8192，PostSync 和 fence 命中，等待 285.801、147.025 µs。
构建前、MI 前、MI 后均为 dispatch_faults=0x22、missed_irq=0、hang=1/4、stall=0/6
（启动/24h），四项 Δ=0。既有 hang 计数非零。
-Wall -Wextra -Werror、otool -L、nm -u 通过。严格 dyld 返回 2，
MI 与空 IOKit 各命中 16 项，差集 0。未放宽该检查。

---

# Stage 2e · Meteor Lake 7D55 / GT1 / Media 13.00

2026-12-27，25G342 x86_64。本次止于 **Level A**。系统参考解码通过，
真机仅提交既有 MI 写回。没有 VCS0 AVC 解码结果，没有白果对照。

## Stage 2e 安全门禁

**停止 Level B。** GT1 有初始化路径。仍缺逐资源缓存策略、实际重建分配和完整提交前后序列。
没有创建可提交的 AVC 程序。以下数据区分驱动写入、离线打包和真机 MI，不把 2 秒超时当成防挂保护。

### GT1 写表证据

`kmutil showloaded` 中 IntelXe 0.1.8 的 UUID 为 `3882B73C-1C1E-335D-8310-FB5E260663C0`，
与本地 CI 51966401237 的 IntelXe.kext 经 `dwarfdump --uuid` 核对一致。
对该文件用 `otool -tvV` 和 `otool -s __TEXT __const` 检查未滑移地址。
0xc48a 传 0x380000，0xc48f 调 loadGuc，0x8ee7 调 programPatMocs。
0xe1e6 起写 GLOBAL，表在 0x161ee0，0xe221–0xe310 展开写 L3。没有进行 MMIO 回读。

本仓 [mediaGucLoad](../../intelxe-mtl/kernel/IntelXe/IntelXe.cpp#L4156) 在 4228 行调用
`loadGuc(true, M)`，M 见 xe_regs.h:10。3150–3155 行在 forcewake 和 GuC 状态检查后调用
[programPatMocs](../../intelxe-mtl/kernel/IntelXe/IntelXe.cpp#L2095)。
MTL 分支写 PAT 0/4/12/2/3、16 个 GLOBAL 和 8 个 LNCFCMOCS。
[本仓表](../../intelxe-mtl/kernel/IntelXe/xe_m1a.h#L138) 与 Linux v6.15
[mtl_mocs_desc](https://github.com/torvalds/linux/blob/v6.15/drivers/gpu/drm/xe/xe_mocs.c#L427-L475)
及 [MTL 选择](https://github.com/torvalds/linux/blob/v6.15/drivers/gpu/drm/xe/xe_mocs.c#L571-L578) 对齐。

|起始偏移，每 DWORD 加 4|写入值，十六进制，按地址递增|
|---|---|
|0x384000，索引 0–7|000 100 100 10c 100 10c 100 10c|
|0x384020，索引 8–15|100 10c 100 100 100 100 104 100|
|0x38b020，每对低索引占低 16 位|00b000b0 00900090 00d000d0 00100010 00500050 00b000b0 00b000b0 005000b0|

0 禁用，1 为 L3+L4 WB，10–13 填 1 的值。3/5/7/9 均 UC，9 为 NoLKUP、GO:Mem。
xe_platform.cpp:131 与 xe_m4.h:77、IntelXe.cpp:4191 给出 RING_CMD_CCTL 写值
`0x3f7e0912`，读写均 9。引擎命令访问和各图片资源分别选策略。

### 逐资源编码仍有歧义

对照下文固定版本的 [Xe_LPM_plus 实现](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_impl_xe_lpm_plus.h#L65-L258)
和 common/hw/mhw_utilities_next.h:600–605、cpp:75–121、180、305。
Gen12_7.Index 从策略字取 [6:1]。资源补丁取六位索引写 [6:1]，仅索引贡献为
`index << 1`，1→0x02、9→0x12。C 位域若已从 bit 1 开始，赋逻辑索引即可。

|命令和资源|属性 DW|字段与决策路径|
|---|---|---|
|PIPE_BUF 重建 Pre / Post|3 / 6|完整 [6:0]，先赋 Gen12_7.Index，再经 AddResourceToCmd 补 [6:1]，补丁保留 bit 0|
|PIPE_BUF Intra / Deblock 外存|15 / 18|完整 [6:0]，按绑定资源补 [6:1]|
|PIPE_BUF 参考图|51|16 个共享 [6:0]，循环结束后直接赋 Gen12_7.Index，不能推定再补一次|
|IND_OBJ 码流|3|独立命令，通用地址属性 [6:1]|
|BSP BSD/MPC、MPR 外存|3 / 6|显式索引 [6:1]|
|AVC_DIRECTMODE DMV 读 / 写|33 / 36|通用地址属性 [6:1]|

公共 mfx_impl.h:112–184 按 usage 查询，资源补丁另取实际对象策略。本机没有这些分配的
GMM 返回值及 DW51 最终字证据。样本统一属性 2 仅作字段测试，不能认定为 Intel 最终输出。

### 重建、Rowstore 和同步

- decode_avc_basic_feature.cpp:333–350、picture_packet.cpp:232–233、301–308 和
  media_driver/agnostic/common/codec/hal/codechal_decode_avc.cpp:1492–1501 对齐。
  本单片长格式 idc=1，只绑定 Pre，短格式硬件解析片头，启用 ILDB，只绑定 Post。
  SURFACE DW3 [1:0] 取资源 tilemode，[19:3] 为 pitch−1。REF ID 0 的 U/V 行分别由
  `ceil_align((planeOffset-base)/pitch + renderY, 16)` 得出。16 行对齐不保证起始行就是 16。
  样本 Linear、64 B、UV 字节 1024 仅为离线假设，缺 7D55 可写 Linear 或 Tile4 的
  分配证明、实际 pitch、平面偏移、压缩状态与 IOSurface 一致性证据。
- 公共 mfx_impl.h:38–42、71–105、439–476、514–589、771–815 和平台实现 166–211
  显示非模拟默认支持缓存。本帧逐行、非 MBAFF、宽度 ≤4K，在四项支持时使用内部缓存。
  PIPE DW15/18、BSP DW3/6 的 bit 12 为 1，地址域 [31:6] 分别填 512/768/0/256，
  对应低 DWORD 0x8000/0xc000/0/0x4000。bit 12 为 0 走外部资源（枚举 LLC），
  4 KiB 独立页能覆盖下文尺寸，不能据此判断外存更安全。
- Xe_LPM_plus_base 的 decode_avc_picture_packet:42–51 与 common/hw/mhw_mi_impl.h:1371
  在 PIPE_MODE_SELECT 紧前、紧后各发 WAIT，bit 8=1。decode_avc_packet:49–61、91–149
  在末片后直接 EnsureAllCommandsExecuted，无额外 WAIT。无保护、无写回时尾部
  MI_FLUSH_DW 为 0x13000002，bit 7=0，[15:14]=0，四个有效 DW 加一个填充。
  不要套用到前导，mhw_utilities_next.cpp:600–610 的非渲染分支置 bit 7 并传 store 资源。
  片段省略条件唤醒、帧跟踪和状态报告，不能直接提交。

### Stage 2e 回归

设置下文的 `INTEL_MEDIA_SRC` 后执行构建脚本，产物 `/tmp/native-media-proto/run.4ALQjIH5`。
源码表 16/16、Intel 位域 19/19、缓存基址 4/4、命令 14/14，内外两组短 330 DW、长 314 DW
均通过。VT 411 B 得 Y 256/256、Cb 64/64、Cr 64/64。MI 写回 VCS0、VECS0 各
8192/8192，等待 613.724、159.902 µs。构建前、MI 前后均为 dispatch_faults=0x2、
missed_irq=0、hang=0/4、stall=0/6（启动/24h），Δ 全零。编译警告门禁、otool、nm 和
7/7 单测通过。严格 dyld 仍退出 2，MI 与空 IOKit 对照各命中 16 项，新增 0。

## Stage 2d 参考像素与复现

从仓库根运行 `native-media/scripts/build_stage2_media.sh`，包含双队列 MI 实测。
本次产物在 `/tmp/native-media-proto/run.8RfeGDPV`。单独复查可用
`python3 native-media/vdbox/verify.py "$out" "$INTEL_MEDIA_SRC"`，不提交 GPU。
Intel 根目录对应 [media-driver 8d86c52](https://github.com/intel/media-driver/tree/8d86c52ce485cf134c6a6da919743273d1e34cdb)。
附加检查从其构造函数和 dwSize 读取 14 种命令的头和分配长度，两个片段全部通过。
逐字预期由 Python 独立列出，包含未使用位。此检查不能证明硬件接受这些资源。

- 411 B Annex B SHA-256 为 `f8313abffdd16763e2d58b232055951099926047cd5a16d76b40c38ee1d18e75`。
  SPS、PPS、IDR 从字节 4、14、21 开始，各 6、4、390 B。独立语法检查和 411 个翻转负例通过。
- [vt_reference.c](../../native-media/vdbox/vt_reference.c) 用前两个参数集建立格式描述，
  IDR 前加 4 字节大端长度，载荷不变。请求禁用硬件加速，查询实际硬件属性返回
  -12900（不支持该属性），只认定为系统解码。收到一帧 16×16 420v，逐行跳过 padding。
  Y=81 共 256/256，UV 交错 Cb=90 与 Cr=240 各 64/64。无色彩转换。

## Xe_LPM+ 图片片段

下表偏移以 [xe_lpm.c](../../native-media/vdbox/xe_lpm.c) 的首个 WAIT 为 DW0。
按短/长列出。采用单片、无压缩、外部行缓冲、禁用 PICID 重映射、无 dummy 图、
无下采样、无保护的固定输入。页 n 为 4 GiB + n × 4096，全部是假地址。
没有批头、结束命令或提交接口。Stage 2c 的 gen125 和 302 DW 布局样本只作历史对照。

|起始短/长|命令与分配 DW|本样本字段|
|---|---|---|
|0、6 / 0、6|MFX_WAIT 1|68000100，stall bit 8，夹住模式选择|
|1 / 1|MFX_PIPE_MODE_SELECT 5|DW1 AVC=2、Decode/VLD=0、StreamOut=0。短格式 202h，硬件解析前启用 ILDB，post 位 9。长格式 20102h，位 17 置位，已知 disable_deblocking_filter_idc=1，pre 位 8|
|7 / 7|MFX_SURFACE_STATE 6|宽高减一各 15，DW3=480001f8h，NV12 格式 4，交错，线性 0，pitch 64 减一左移 3，U/V 行均 16|
|13 / 13|MFX_PIPE_BUF_ADDR_STATE 68|70020042。重建图页 1 只写长格式 DW1–2 或短格式 DW4–5。DW13、16 为 intra、deblock 页 2、3。DW19–50 的 16 个空槽回填目标，DW51 共享属性。DW52–67 清零，含 DW65–67 slice-size streamout|
|81 / 81|MFX_IND_OBJ_BASE_ADDR_STATE 26|DW1–2 页 4，属性 DW3，DW4–5 为向上对齐后上界页 5|
|107 / 107|MFX_BSP_BUF_BASE_ADDR_STATE 10|BSD/MPC、MPR 分别页 5、6，DW3、6 为属性|
|117 / 无|MFD_AVC_DPB_STATE 27|空 DPB，长格式省略|
|144 / 117|MFD_AVC_PICID_STATE 10|DW1=1，关闭重映射，ID 表清零|
|154 / 127|MFX_AVC_IMG_STATE 21|1 MB，帧图、direct8x8、4:2:0、CAVLC，DW4=414h，DW5 位 27，L0/L1 默认各 1、活动参考 0，DW14 位 15|
|175 / 148|MFX_QM_STATE 4×18|类型 0–3，4×4 各 48 字节 16 后补零，8×8 各 64 字节 16，未启用 8×8 变换|
|247 / 220|MFX_AVC_DIRECTMODE_STATE 71|DW1–32 缺省 DMV 页 8，DW34–35 当前 DMV 页 7，DW33、36 属性，POC 全零|
|无 / 291|MFX_AVC_SLICE_STATE 11|71030009，I=2，DW3=081a0000h，QP 26、去块关闭，起始 (0,0)，下一片 (0,1)，DW6 位 19，DW9=2d000000h，DW10=0|
|318 / 302|MFD_AVC_BSD_OBJECT 7|长度 390，起点 21，DW3 位 29，DW4=88h / 30088h，DW5=80000003h。非 Intel entrypoint，NAL 头 8 位加片头 20 位，长格式首 MB 字节 3 位 4。单片无 SLICEADDR，I 片无权重和 REF_IDX|
|325 / 309|MI_FLUSH_DW 5|构造值 13000003h，无 QWord 时长度减一为 13000002h，最后一字零填充|

### 证据与禁止提交的原因

- [命令字段](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_hwcmd_xe_lpm_plus.h)
  和同目录 cpp、mfx_impl。Xe_LPM_plus_base 下的 decode_avc_picture_packet 与
  decode_avc_slice_packet 决定顺序，mhw_mi_xe_lpm_plus_base_next_impl.h:530–571 决定 flush。
  [公共打包逻辑](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/common/hw/vdbox/mhw_vdbox_mfx_impl.h)
  见 625–701、845–925、958–1121、1150–1176。片头偏移另核对 Linux ddi_decode_avc_specific.cpp:84–100、
  decode_avc_basic_feature.cpp:332–350、469–484 和 decode_avc_slice_packet.cpp:203–237。
- [图片参数和分配](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/common/codec/hal/dec/avc/packet/decode_avc_picture_packet.cpp)
  129–205、227–368、386–443、536–618。外部 intra/deblock/BSD-MPC/MPR 每 MB 宽分别
  64/256/128/128 B。decode_avc_mv_buffers.cpp:49 的 DMV 为 64 × MB 宽 × 偶数对齐 MB 高，即 128 B。
  内部 rowstore 由 GetRowstoreCachingAddrs 选择，未确认目标 stepping 的实际选择、地址及规避项。
- mos_resource_defs.h:520 和 mhw_utilities_next.h:43 确认 GMM Tile4=3，线性=0。
  重建 UV 默认对齐 16 行。pitch、U/V 的真实偏移由资源描述决定。没有证实 7D55 对单 MB
  线性重建的最小分配、Tile4 实际 pitch/平面布局及 IOSurface 一致性，不能只改低两位。
- [Linux Xe v6.15](https://github.com/torvalds/linux/blob/v6.15/drivers/gpu/drm/xe/xe_mocs.c#L427-L475)
  和本仓 IntelXe 的 xe_m1a.h:138、xe_platform.cpp:131、IntelXe.cpp:2095、4191
  一致。MTL PAT 表为 0/4/12/2/3，userptr 用 PAT 3。MOCS 0 保留，1 为 L3+L4 缓存，
  9 为 UC、NoLKUP、GO:Mem。通用 UC 和 ring CCTL 不能决定每个 MFX 资源的策略。
  mhw_utilities_next.cpp:75–117 按资源查询缓存策略，在位 1–6 写索引。
  样本属性 2 表示索引 1。尚无本机重建图、码流、参考图、DMV、行缓冲逐资源策略和 GT1
  实际表回读证明。未核实平台唤醒、状态报告和完整收尾。任一缺口均阻止 Level B，
  2 秒 fence 超时不能保证 GPU 恢复。

## AppleGVA 分类与能力

[probe.py](../../native-media/gva_whitelist/probe.py) 固定 x86_64 UUID、代码摘要、调用目标及操作数。
以下地址省略 0x7ffa0c。两 ID 均通过已查枚举和创建谓词。

- 5c974c 调 5c98da，读取设备 +428。01080001 经 5c9a00 表项 1 到 5c992b，
  01080080 经 5c9981 到 5c9989，共用 5c99eb–f2 写出 4/2、4/8。
  5c975c–6b 另传 +c、+10、+14。5c9a24 从 +1a8 记录取 200h、400h 的载荷，
  100h 值 1 或 80h 值 2 使 +14 为 2，仅 80h 值 4 时为 1，否则为 0。
  此处记录的 +8 与输出代际字段属于不同对象。5c97cd 调插件 +80，成功时
  5c98ab 写 +18，非零再向 +1c 拷贝 800h 字节。该段没有按输出代际回读分流。
- AVC 5bc64a 拒绝 chroma_format_idc 非 1，5bc65c 拒绝 profile 144，
  5bc693 对非 frame-only 加查栈标志。616ed5 从 6496f0 取 level MaxFS，
  616f6e 检查超限位 4。这是码流与级别约束，不能当成设备最大宽高。
- HEVC 611f41 调 6121ee。612205、61221b 比较上下文 +32c/+330 与输入 +e10/+e14，
  超出走 612241。612266 仅在输出 420v 时检查 +e2c/+e30 的 depth-minus-8，
  任一非零走 6122b1。10-bit 输入会命中该限制，其他格式仍需独立确认。

**结论** 这几条路径只证明分类不同且所查限制有独立输入。无法由 4/2 或 4/8
判定 AVC/HEVC 编解码支持集、绝对尺寸上限、Main10 或 profile 等价。
缺少两种真实插件能力记录及对应 VT 建会话结果。未伪装 ID，未加载私有工厂。

## Stage 2d 真机回归

VCS0 与 VECS0 各 8192/8192，分别等待 636.733、106.762 µs。
两者仅写 12 B 并检查其余哨兵。构建前、提交前、提交后均为 dispatch_faults=0x2、
missed_irq=0、hang=0/4、stall=0/7（启动/24h），各项 Δ=0。
-Wall -Wextra -Werror 通过，仓库测试 7/7。otool -L 和 nm -u 无禁用依赖或 API。
严格 dyld 检查返回 2，media 与空 IOKit 对照各 16 项，差集 0，
包括 Metal 和 libllvm-flatbuffers。该对照只覆盖 MI 程序。
