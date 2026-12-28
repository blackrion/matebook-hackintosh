<!-- SPDX-License-Identifier: MIT -->
# 7D55 · MFX_PIPE_BUF_ADDR_STATE 对照

**Level A，禁止执行。** [Intel Xe_LPM+ 8d86c52](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_hwcmd_xe_lpm_plus.h#L8818-L8830)
在该版本使用无 `_base` 后缀的文件名。DW65–67 是 slice size streamout。
[同树 Gen11 L10533、11388](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_driver/agnostic/gen11/hw/vdbox/mhw_vdbox_mfx_hwcmd_g11_X.h#L10533)
已经有这三个字和 dwSize=68，排除 Media 13.00 首次新增的说法。
[Mesa f01e9b07 gen110](https://gitlab.freedesktop.org/mesa/mesa/-/blob/f01e9b07a91f7e7ab730edfbb383b083f146067b/src/intel/genxml/gen110.xml#L2101)
在 DW64 结束。gen125 经 gen120 继承这条定义，Gen20 文件名为 xe2.xml，继续继承 gen125。
两套生成模型覆盖范围不同。不能据此认定硬件同时接受两种长度，也不能把短包补三个零当成实证。

## 按 DWORD 排列

三列编号依次是低地址字、高地址字、属性字。普通行两边地址位均为
低字 [31:6]、高字 [15:0]。属性位置相同不代表所有位均可互换。

|DW 低|DW 高|DW 属性|用途与差异|
|---|---|---|---|
|0|—|—|命令头，长度占 [11:0]，总字数减 2。Intel 70020042，Mesa 7002003f|
|1|2|3|去块前输出|
|4|5|6|去块后输出|
|7|8|9|原始未压缩输入|
|10|11|12|streamout 输出|
|13|14|15|帧内行缓存|
|16|17|18|去块行缓存|
|19、21、23、25、27、29、31、33|20、22、24、26、28、30、32、34|51|参考图 0–7|
|35、37、39、41、43、45、47、49|36、38、40、42、44、46、48、50|51|参考图 8–15|
|51|—|—|16 槽共享属性，见下|
|52|53|54|宏块状态或解码错误状态|
|55|56|57|第一 ILDB streamout|
|58|59|60|第二 ILDB streamout|
|61|—|—|每槽 i 的压缩使能位 2i 和类型位 2i+1|
|62|63|64|缩放参考面|
|65|66|67|仅 Intel，slice size streamout|

参考槽 i 从 19+2i 开始。Intel SPLITBASEADDRESS64BYTEALIGNED 只定义 [56:6]，
Mesa XML 声明 [63:0] 地址，不能由此推断硬件支持任意对齐或地址宽度。
Intel DW51 的 ReferncePictureMemoryObjectControlState 为 [6:0]，优先级 [8:7]，
[31:9] 保留。Mesa 的 MEMORYADDRESSATTRIBUTES 前两项位置相同，但通用类型还定义
压缩 [10:9]、缓存选择 [12] 和平铺 [14:13]，这些位不能照搬给 Intel DW51。

## MOCS 的未决点

[Intel 赋值点](https://github.com/intel/media-driver/blob/8d86c52ce485cf134c6a6da919743273d1e34cdb/media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_impl_xe_lpm_plus.h#L254-L256)
从 Gen12_7.Index **源** [6:1] 提取索引，写到从 bit 0 开始的七位字段。
C2 条件下 0x12 变为 9。Mesa 当前零参考路径用索引 1 左移得到 2。
若目标按 [6:1] 解释，则 9 对应表项 4 且 bit 0 置位。若目标直接使用低七位，
则为表项 9。两份命令描述都未独立定义目标 Index，也没有同配置最终命令捕获。
PAT3 绑定无法回答此问题，DW3、DW18 的最终资源补丁也待确认。

按 [C3 环境变量](../README.md#phase-c3--7d55-avc-的-dw51-打包复核) 运行
`native-media/scripts/verify_c3.sh`。先检查源字段位置、继承和 Gen11 尾部，
再在 ASan/UBSan 下逐个比较打包器输入 1–127。整批构造与 VT 参考另由
`verify_stage2l.sh --offline` 复核。全部为软件证据。
