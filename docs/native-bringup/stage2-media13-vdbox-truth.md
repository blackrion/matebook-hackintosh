# Stage 2d · Meteor Lake 7D55 / GT1 / Media 13.00

2026-12-27，25G342 x86_64。本次止于 **Level A**。系统参考解码通过，
真机仅提交既有 MI 写回。没有 VCS0 AVC 解码结果，没有白果对照。

## 参考像素与复现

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
- [Linux Xe v6.15](https://github.com/torvalds/linux/blob/v6.15/drivers/gpu/drm/xe/xe_mocs.c#L449-L496)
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

## 真机回归

VCS0 与 VECS0 各 8192/8192，分别等待 636.733、106.762 µs。
两者仅写 12 B 并检查其余哨兵。构建前、提交前、提交后均为 dispatch_faults=0x2、
missed_irq=0、hang=0/4、stall=0/7（启动/24h），各项 Δ=0。
-Wall -Wextra -Werror 通过，仓库测试 7/7。otool -L 和 nm -u 无禁用依赖或 API。
严格 dyld 检查返回 2，media 与空 IOKit 对照各 16 项，差集 0，
包括 Metal 和 libllvm-flatbuffers。该对照只覆盖 MI 程序。
