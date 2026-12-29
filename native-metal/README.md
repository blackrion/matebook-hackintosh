# Intel Xe-LPG 用户态编译、命令编码与离屏验证

SPDX-License-Identifier: MIT

面向 MateBook 14 2024 的 `8086:7D55` UMA、gfx 12.70、macOS 26.7.3（25G342）。本目录负责 AIR → NIR → Intel BRW → Xe-LPG ISA、资源布局和批命令编码。按[整机路线图](../docs/native-macos-roadmap.md)，M2B 由 [XeMTLDriver](../native-kext/XeMTLDriver/) 复用这些组件，经 [Family2 通用提交](../native-kext/README.md)驱动 XeGraphics。

Stage 1.1 的 FP32 向量加法和下文经旧 IntelXe UAPI 执行的独立样例只用于对照。系统插件验收需由普通应用直接创建设备和队列，核对实际加载的插件、GPU 完成通知及回读结果。

## 离线内循环与三层差分

从仓库根目录运行。首次构建会准备固定版本 Mesa。默认并发数取自 `hw.ncpu`，
可用 `JOBS=4` 限制。C/C++ 编译自动使用 PATH 中的 ccache，含 `~/.local/bin`。
`HACKTION_NO_CCACHE=1` 可关闭缓存。链接与 Apple Metal 工具直接运行。

```sh
bash native-metal/scripts/verify_metal_fast.sh
python3 native-metal/tests/mps_air.py --fast
python3 native-metal/tests/mps_air.py --subset 1,128,1024
python3 native-metal/tests/mps_air.py --subset native-metal/tests/mps_gen7_failures.tsv
```

快速脚本使用验证版 Mesa，覆盖 compute 解析、编译与 dispatch 检查、6 个合成
lowering 探针、Gen2/3/4 离线 DWORD 与反射，以及 5 个真实 MPS 内核。
子集按七库全局序号（1–3378）去重排序。文件每行一个序号，支持 TSV 首列、
`ordinal` 表头与 `#` 注释。子集沿用串行复验规则，任一内核未生成 ISA 就返回失败。
无参 `mps_air.py` 执行完整七库扫描，传目录时保留生成全部合成探针的用法。
最终签收仍需运行以下完整检查及下文 Gen5–8 清单复验。

```sh
bash native-metal/scripts/build_stage1_mps_lowering.sh
for gen in 2 3 4; do
    bash "native-metal/scripts/build_stage1_generic_v$gen.sh" --offline || exit 1
done
python3 native-metal/tests/mps_air.py
```

`dump_3layer.sh` 接受一个输入并输出文本，或接受两个输入并输出统一差分。
支持 `.metal`、`.air` 和 `.metallib`。可用 `--entry` 选择入口。计算使用 32 线程工作组，
图形按独立阶段编译。诊断信息写入 stderr，临时文件在退出时删除。

```sh
bash native-metal/scripts/dump_3layer.sh native-metal/tests/vec_add.metal
bash native-metal/scripts/dump_3layer.sh --entry tri_fs native-metal/tests/tri_render.metal
bash native-metal/scripts/dump_3layer.sh old.air new.metallib
bash native-metal/tests/test_dump_3layer.sh
```

第一层由 `air-opt -S` 读取入口的原始 bitcode。第二层在 `brw_preprocess_nir` 前后
调用 `nir_print_shader`。第三层保留每个 SIMD 宽度最后一次 `brw_print_instructions`
优化快照，并用 `gen_print` 解码最终 EU 机器码。只有诊断程序启用这些输出。

## Stage 1.1 计算构建与真机自检

从仓库根目录执行。当前脚本为向量加法、Stage 1.2f 栈样例和 Stage 1.2h 动态分派各提交一次 CCS0 任务。加 `--offline` 可只编译和审计。

```sh
./native-metal/scripts/build_stage1_compute.sh
```

需要 Xcode 和 Metal Toolchain、Git、Python 3.8+、Meson、Ninja、Mako、PyYAML、pkg-config 及可用的 IntelXe UserClient。脚本可复用本机 `~/.cache/hacktion-mesa-anv/` 中的 Python 虚拟环境和 Git 对象库。也可设置 `MESA_REPO` 指向含指定提交的本地 Mesa 仓库，或在没有缓存时让脚本从上游获取。用 `JOBS` 控制并行度，默认 6。

所有产物保存在 `/tmp/native-metal-proto/`。首次构建从 Mesa `f01e9b07a91f7e7ab730edfbb383b083f146067b` 导出源码，用 [两行补丁](patches/mesa-f01e9b0.diff) 启用独立 Intel 后端和完整 NIR。后续运行复用该提交及补丁对应的构建目录。Meson 关闭 Vulkan 驱动、Gallium、LLVM 和 SPIRV-Tools。只链接指定的静态库，不链接 ANV 或 SPIR-V 前端。Mesa 的 C++ 表使用 C99 指定初始化器，仅对第三方 C++ 关闭此扩展警告。本目录的原型程序均按 C11、`-Wall -Wextra -Werror` 编译。

1. Xcode 将 [vec_add.metal](tests/vec_add.metal) 编译为 AIR 和真实 metallib。`test_metallib` 用纯 C 解码容器、元数据和指令，核对三个缓冲区与全局线程 ID。
2. `test_air_compile` 把 AIR 的 SSA 操作映射为 NIR，经独立 Mesa `brw_compile` 生成 EU ISA。编译时从 Meson 编译数据库提取宏，保证 NIR 数据结构布局一致。
3. `vec_add_live` 在独立进程重新编译，核对 PCI 身份后使用仓库的 IntelXe UAPI 分配 UMA 缓冲区。gen125 COMPUTE_WALKER 内联三个 GPU 地址，按编译器的本地 ID、遍历顺序和 SIMD 参数分派 64 组，每组 64 个线程。CPU 在提交前保存参考值，等待 user fence 后检查 PostSync 和每一项输出。

Stage 1.1 仅使用本目录生成的可信单内核样例。真机提交器仅支持这里约定的三缓冲区布局与一维线程网格。程序无需加载 NVMTLDriver，也不安装或替换系统组件。

## Stage 1.1 本机结果

2026-12-27，设备修订版 0x08，CCS0。以下为一次真机运行摘要。

```text
Decoded AIR kernel 'vec_add': types=9 values=24 first_param=13 params=4 args=4 insts=9
binary_size=512 bytes prog_offset=0 simd=16
local_size=(64,1,1) threads_per_tg=4 right_mask=0xffff
dyld_audit   : zero_vulkan=true zero_libLLVM=true zero_nvmtl=true
hw_sync      : user_fence=0x55aa0001 postsync=0xc0ffee123456789a
verify       : 4096/4096 exact matches (mismatches=0, max_err=0)
```

`otool -L` 仅列出 IOKit、libSystem、libc++、libz。脚本另用 `nm` 检查禁止的符号前缀，并在进程内枚举 dyld 映像。提交前后 `./hacktion counters` 均为 `dispatch_faults=0x0`、`missed_irq=0`、`stall:0/7`、`hang:0/4`（本次启动/近 24 小时）。脚本保留 before.txt 与 after.txt，检查本次启动的 stall 和 hang 计数未变。该结果只覆盖上述计算任务。

### dyld 审计边界

本机仅链接 IOKit 并调用 `IOServiceMatching` 的对照程序也会映射系统 Metal.framework 和 GPUCompiler.framework 下的 `Versions/32023/Libraries/libllvm-flatbuffers.dylib`。用 `ipsw dyld macho --symbols` 检查 25G342 共享缓存，该库提供 FlatBuffers 符号，未发现 LLVMContext、LLVMParse 或 LLVMModule 入口。审计按完整路径单列这份系统库并打印 `system_image`。其他名称包含 libLLVM 的映像仍会导致失败。`zero_libLLVM` 指无 LLVM 编译器库依赖。

## Stage 1.2a 离屏渲染

在同一台 MateBook 上从仓库根目录运行。脚本复用上面的 Mesa 构建和 IntelXe UAPI，向 GT0 的 RENDER 实例 0 提交一次绘制。

```sh
./native-metal/scripts/build_stage1_render.sh
```

[tri_render.metal](tests/tri_render.metal) 由 Xcode 编译成双入口 metallib。纯 C 解码器逐入口核对阶段、参数、position 输出及 RT0，读取函数局部常量、向量插入与提取、shuffle 和单字段结构体返回。[图形编译器](compiler/air_render.c) 使用 Mesa f01e9b0 的公共 brw_compile 按 NIR 阶段分派到 brw_compile_vs 和 brw_compile_fs。该版本的片元状态类型为 brw_fs_prog_data。VS 通过 VF_SGVS 接收 vertex_id，FS 使用 SIMD16，按 stage_in.position.x 生成绿色渐变。nir_lower_wpos_center 将整数像素坐标转换到采样中心。开发时漏掉该步骤曾导致 992 个像素差 1 LSB，补齐后通过精确比较。

[gen125 批处理](xe_submit/render_batch.h) 使用独立 PPGTT 中一个 UMA BO，分区放置批处理、两级 ISA、状态、同步和 256×256 线性 BGRA8Unorm 目标。屏幕顶点为 (64,160)、(192,160)、(64,96)。[真机校验](xe_submit/render_tri_live.c) 逐像素用两倍整数中心坐标判断覆盖，斜边不经过任何采样中心。内部期望 RGBA 为 (255, round((x+0.5)×255/256), 128, 255)，外部必须保持 0xDEADBEEF。没有忽略边界或使用误差容限。

2026-12-27 本机运行输出如下。

```text
AIR tri_vs: 11 instructions
AIR tri_fs: 4 instructions
VS 224B vertex_id=1 urb_read=1 grf_start=2 urb=3832x1@4 threads=546
FS 336B SIMD8/16/32=1/1/0 offsets=0/192/0 grf_start=4/6/0 flat=0 bary=0 kill=0
FS source depth=1 w=1 varying_inputs=0
gen125 batch=984B push=32KiB PS threads=64
device 8086:7d55 rev 0x08 RCS0
user_fence=0x55aa0002 postsync=0xc0ffee123456789a
BGRA8 linear UMA: inside=4096/4096 outside=61440/61440 written=4096 mismatches=0
  system_image : /System/Library/PrivateFrameworks/GPUCompiler.framework/Versions/32023/Libraries/libllvm-flatbuffers.dylib
dyld zero_vulkan=1 zero_libLLVM=1 zero_nvmtl=1 zero_spirv=1
```

本次绘制前后均为 dispatch_faults=0x0、missed_irq=0、stall:0/7、hang:0/4、fallback=18，uf 从 11 增至 12。otool -L 仅列出 libc++、libz、IOKit、libSystem。nm 和进程内映像检查通过。脚本在 /tmp/native-metal-proto/ 保留 render-before.txt、render-after.txt、render-dependencies.txt、render-symbols.txt。两条构建脚本都检查 dispatch_faults 为零以及 missed_irq、本次启动的 stall、hang 计数不变。

Stage 1.2a 样例仅覆盖可信直线程序、单采样、单个 RT 和 position 输入。自定义插值、IOSurface 和 Tile4 见下节。已有产物可用以下命令离线重建批处理，跳过 GPU 提交和像素验收。

```sh
/tmp/native-metal-proto/render_tri_live /tmp/native-metal-proto/tri.metallib --offline
```

## Stage 1.2c 纹理采样、插值与硬件混合

从仓库根目录运行。脚本在 `/tmp/native-metal-proto/` 生成双入口 metallib、独立可执行文件和 `textured-{dependencies,symbols,before,after}.txt`。第二条命令仅重建两份批处理，不提交 GPU。

```sh
./native-metal/scripts/build_stage1_textured.sh
/tmp/native-metal-proto/render_tex_live --textured /tmp/native-metal-proto/tex.metallib --offline
```

[Metal 样例](tests/tex_blend.metal)沿用 Stage 1.2a 的三角形。VS 返回 position、float2 UV、float4 tint。解码器按字段保留 insertvalue 和 extractvalue，核对 AIR 字符串表中的直接调用名 `air.sample_texture_2d.v4f32`，只取返回结构的颜色字段。支持当前工具链的中心透视插值、texture2d<float, sample> 和 sampler 各一个，均为位置 0。仅支持归一化坐标、隐式 LOD、零偏移。脚本先用[离线反例](tests/test_textured.py)检查错误调用、资源类型和语义不匹配。

[编译器](compiler/air_render.c)按语义名和向量宽度链接 VS 与 FS。实测 VUE 槽 2、3 对应 brw_fs_prog_data.urb_setup 的属性 0、1。SBE 跳过 header 与 position，读取一个 32 字节单元。FS 的 num_varying_inputs 为 2，barycentric_interp_modes 为 1。NIR nir_texop_tex 使用 BTI 1 和采样器 0，BTI 0 留给 RT。两个目标和源纹理由 ISL 创建并填充表面状态。采样器为 nearest、clamp，BLEND_STATE 与 3DSTATE_PS_BLEND 的 RGBA 混合因子均为 SrcAlpha 和 OneMinusSrcAlpha。

### 回读与精度

- 源为 128×128 RGBA8 非对称棋盘和双轴梯度。覆盖像素 (x,y) 对应源坐标 (x−64,159−y)。tint 将绿色减半，源 alpha 为 85/255。Stage 1.2d 恢复连续红色梯度，并按下文实测的先量化后混合公式逐通道比较，包含 alpha 和未覆盖区域。
- 线性 BGRA8 的背景为 0xff1854ba。IOSurface 的页通过 MAP_USERPTR 绑定到目标 GPU 地址，GEM BO 在该地址之前结束。等待 user fence 与 PostSync 后直接锁定并读取同一 IOSurface，无 GPU 到 CPU 的中间表面复制。
- RGB10A2 的背景为 (96,333,729,3)。Tile4 UMA BO 的目标地址按 ISL 要求对齐到 1 MiB。每个 128 字节宽、32 行高的 tile 按 2×4 个 512 字节块排列。每块含 4×2 条缓存线，每条存放 4×4 个像素。[CPU 校验](xe_submit/render_tri_live.c)独立计算地址，R/G/B/A 分别从位 0、10、20、30 开始。
- 初版连续梯度在 u=43 有 42 个点读到 236。Stage 1.2d 用独立不透明探针定位到混合前的源量化，已恢复该边界测试。

### 2026-12-27 本机结果

```text
device 8086:7d55 rev 0x08 RCS0
VS 320B, FS 640B, SIMD16, batch 992B
BGRA8 linear IOSurface: inside=4096/4096 outside=61440/61440 written=4096 mismatches=0
RGB10A2 Tile4 UMA: inside=4096/4096 outside=61440/61440 written=4096 mismatches=0
dyld zero_vulkan=1 zero_libLLVM=1 zero_nvmtl=1 zero_spirv=1
```

两次绘制均收到 user fence 0x55aa0002 和 PostSync 0xc0ffee123456789a。脚本前后 dispatch_faults=0x0、missed_irq=0、stall:0/7、hang:0/4、fallback=21，uf 从 20 增至 22。otool -L 仅列出 libc++、libz、IOKit、IOSurface、CoreFoundation 和 libSystem，nm 与进程内映像检查通过。Stage 1.1 和 1.2a 真机回归分别精确匹配 4096/4096、65536/65536。

本轮仅验证独立进程的离屏合成原语。未验证跨进程 IOSurface 同步、Tile4 IOSurface、OLED 扫描输出、系统 Metal 插件、SkyLight 或 QuartzCore 模块运行及白果对照。

## Stage 1.2d SkyLight 入口编译与双层合成

2026-12-27，25G342 本机。**离线编译和真机像素比较通过，整轮零故障门禁未通过**。调试中发生过一次 RCS0 队列重置，详情见下方。第一条命令只做离线验证，第二条还会提交 GPU。

```sh
./native-metal/scripts/build_stage1_skylight.sh --offline
./native-metal/scripts/build_stage1_skylight.sh
```

脚本从系统 SkyLight.framework/Resources 只读打开 SkyLightShaders.air64.metallib。[批量工具](tests/test_skylight_corpus.c)遍历函数表，逐项核对名称与阶段。产物位于 `/tmp/native-metal-proto/skylight/`。其中 `corpus.log` 列出各入口的 AIR、NIR、ISA 字节数和首个失败位置。独立 Mesa f01e9b0 采用 debugoptimized，测试拒绝 NDEBUG，以实际执行 nir_validate_shader。编译器按阶段调用 brw_compile，设备为 7D55。两份测试程序都检查 otool、nm 和 dyld 映像，未发现 Vulkan、ANV、SPIR-V、LLVM 编译器或 NVMTLDriver。xcrun metal 仅生成自有测试素材。

| 入口 | AIR 解码 | NIR 校验 | Xe-LPG ISA |
|---|---:|---:|---:|
| VS | 7/7 | 7/7 | 7/7 |
| FS | 24/24 | 17/24 | 17/24 |
| 总计 | 31/31 | 24/31 | 24/31 |

七项均停在直接 CALL。下表使用从零开始的指令序号，完整修饰名见日志。

| 片元入口 | 序号 | 首个未展开的函数 |
|---|---:|---|
| ShadowHorizontalBlurFragment | 10 | apply_gaussian_blur_horizontal_radius_12 |
| ShadowVerticalBlurFragment | 20 | apply_gaussian_blur_vertical_radius_12 |
| ShadowVerticalBlurRGBAFragment | 16 | apply_gaussian_blur_vertical_radius_12 |
| UberCompositeFragment | 12 | tap_rotbox |
| BlurComposite | 6 | tap_rotbox |
| UberResampleLanczosFragmentBGRA | 2 | ScaledSample |
| UberResampleLanczosFragmentYCbCr | 2 | ScaledSample |

这里统计单个入口的离线代码生成。按 AIR 元数据选择入口，跳过初始化器和其他函数体。未实现多函数内联、循环回边或 WindowServer 管线链接。独立 FS 按输入顺序构建 VUE，内联 sampler 分配独立槽位，描述符由宿主提供。原型按 4 KiB 分槽绑定只读 A64 地址。涉及内部 i8 全局量的入口假定宿主在第 31 槽按全局 SSA 编号提供初始化后的值，未执行系统库的初始化器。不能据此推断实际 SkyLight 渲染正确。另用 [air_math.metal](tests/air_math.metal) 验证 device 矩阵、fma、half 往返、fabs 和 clamp，生成 1568 字节 FS。

### 双层 RCS0 实测

[compositor.metal](tests/compositor.metal) 由 xcrun metal 和 metallib 构建。VS 从 constant buffer(0) 读取缩放、平移和 tint/alpha，FS 读取 buffer(1) 的矩形边界。测试要求 AIR 实际出现 GEP、LOAD、CMP2、SELECT、BR、PHI。前向分支按边谓词合并，BRW 可将其优化为选择指令。裁剪外返回透明黑，硬件按源 alpha 和 1−源 alpha 混合。

[合成器](xe_submit/compositor_live.c)在同一 VM、RCS0 队列和目标上提交两次三角形，前一次 user fence 和 PostSync 完成后更新固定地址参数及第二张纹理。CPU 在两层之间等待，尚未实现全 GPU 同步。目标通过 MAP_USERPTR 直接绑定 256×256 IOSurface，Tile4 使用不声明线性格式的原始存储，CPU 按 Tile4 地址回读，未验证其他进程对该布局的识别或显示直翻。

| 目标 | 逐像素完全匹配 | 背景 | 仅底层 | 仅上层 | 两层重叠 |
|---|---:|---:|---:|---:|---:|
| BGRA8 linear | 65536/65536 | 61152 | 1164 | 920 | 2300 |
| RGB10A2 Tile4 | 65536/65536 | 61152 | 1164 | 920 | 2300 |

### 1 LSB 边界

独立单层探针对每种目标覆盖 256 个源通道值 × 3 档 alpha，均为 768/768 组合、65536/65536 像素。先用全不透明样本测出量化阈值，再用 1/3、2/3 验证混合。设 c 为 RGBA8 最近邻采样后以 8 位表示的整数颜色，d 为目标原始通道值，k 为 1、2 或 3，方括号表示条件成立时取 1。

```text
Q10(c) = 4c + [c ≥ 43] + [c ≥ 130] + [c ≥ 214]
out10 = floor((k × Q10(c) + (3−k) × d + 1) / 3)
```

c=129、d=96 时，k=3、2、1 实测分别为 517、377、236。全不透明时已读到 517，因此用无限精度直接混合再一次舍入得到的 237 不适用。公式仅描述该设备、格式、采样方式和测试域，无法确定内部定点位宽。恢复 1.2c 的 3 × (u mod 85) 梯度后两目标均零误差。

### 故障与签收边界

开发中一次六顶点动态索引实验写入 PostSync，但 user fence 返回 EIO。驱动记有一次队列重置、一次 CAT 错误，dispatch_faults 从 0x0 变为 0x2，tlb/bind/irqw 从 1/2/1 自动回退至 0/0/0。具体触发原因未确认。提交版本使用两次固定地址绘制。没有清除标志、修改系统策略或重启。

最终按 skylight、compute、render、textured 顺序回归。10 次新提交全部完成，user fence 成功数 47→57，队列重置保持 1，CAT 错误保持 1，missed_irq=0，fallback=21，stall=0/7，hang=0/4，dispatch_faults=0x2→0x2。向量 4096/4096、三角形和两种纹理目标各 65536/65536，Python 引用与资产检查 7/7。四个真机脚本均因原有非零故障门禁退出 1。仍需在机主手动重启后的正常调度状态下重验，当前结果仅覆盖回退状态。

## Stage 1.2e 模块内调用与系统库覆盖率

2026-12-27，25G342 本机系统库，只读离线编译。下面的结果取代 1.2d 的入口覆盖率。每项均按导出名和阶段解码，图形入口在 Mesa 结构化前后各做一次 NIR 校验。ISA 以 7D55 后端返回非空机器码为准。

| 系统库 | 入口 | AIR | NIR | Xe-LPG ISA |
|---|---|---:|---:|---:|
| SkyLight | VS | 7/7 | 7/7 | 7/7 |
| SkyLight | FS | 24/24 | 24/24 | 24/24 |
| SkyLight | 合计 | 31/31 | 31/31 | 31/31 |
| QuartzCore | VS | 29/37 | 29/37 | 29/37 |
| QuartzCore | FS | 108/119 | 108/119 | 108/119 |
| QuartzCore | CS | 13/24 | 0/24 | 0/24 |
| QuartzCore | 合计 | 150/180 | 137/180 | 137/180 |
| 其中 imageblock | CS 子集 | 6/16 | 0/16 | 0/16 |

[解码器](air/air_bc.c)按定义顺序记录 FUNCTION_BLOCK 的位范围。字符串表就绪后，从入口沿直接调用逐层解码，每个可达函数只解码一次。各函数共享类型表，分别保存参数、局部常量、SSA 指令和基本块。[图形编译器](compiler/air_render.c)在调用点展开，传递 SSA 值、结构字段、纹理和采样器绑定，按真实前驱出口补齐 PHI 回边。按逆后序排列基本块后交给 Mesa 的 nir_lower_goto_ifs 处理嵌套循环和分支。每个入口最多 16 层调用帧（含入口）、100000 条展开指令。当前支持单个返回块，可位于循环体之前。递归超限、未知调用和不支持的控制流显式失败。

SkyLight 原有七个失败入口均生成 ISA，覆盖三个 Shadow 模糊、UberComposite、两种 Lanczos 和 BlurComposite。补齐 1D 数组采样、导数、discard、mix、整数及布尔转换。保留 1.2d 的宿主全局量和独立 VUE 约定。未运行系统库初始化器，未验证实际 WindowServer 管线链接、系统 shader 像素或白果对照。

[QuartzCore 评测器](tests/test_quartzcore_corpus.c)读取 default.metallib 的大端 FAT 目录，只解析 AIR64 直接切片。按模块内 imageblock 字符串单独标记 16 项，仍逐项尝试解码和编译。CS 调用计算后端，离线工作组假设为 32×1×1。按首个失败位置归类，每项只计一次。首轮补齐的共性缺口包括 half 顶点属性与插值、ushort 顶点及实例 ID、fwidth 和显式 LOD/偏移采样，另支持多目标槽号、帧缓冲读回、纹理尺寸及整数坐标读取。

非 imageblock 通过 137/164。其余 27 项为 ALLOCA 5、SWITCH 4、含前向引用的 SHUFFLEVECTOR 4、CS EXTRACTELEMENT 3、CS 多索引 GEP 2、VSELECT 2、函数常量控制的顶点输出 2、无颜色输出的写纹理片元 2、CS 转换与读采样器各 1、CALL 解码 1。imageblock 中 10 项停在 FUNCTION_BLOCK record 58，另 6 项在计算转换阶段失败。日志目录为 `/tmp/native-metal-proto/skylight/`，分别查看 `corpus.log` 和 `quartzcore.log`。

### 复现与真机验收

从仓库根目录执行。前两条只做离线编译，第三条仅验证辅助函数样例及批处理。

```sh
./native-metal/scripts/build_stage1_skylight.sh --offline
./native-metal/scripts/build_stage1_corpus.sh
./native-metal/scripts/build_stage1_helper.sh --offline
```

真机脚本默认要求 dispatch_faults 为 0。仅本次已知历史故障为 0x2 的启动使用以下命令。每项都核对实际值，变化或缺失立即失败。每次 RCS0 绘制前后另采样，与脚本起点比较。CCS0 脚本对两个内核分别执行提交前后检查。stall 与 hang 取本次启动计数，斜线后是滚动 24 小时历史。

```sh
for kind in compute render textured skylight helper; do
    NM_EXPECT_DISPATCH_FAULTS=0x2 ./native-metal/scripts/build_stage1_${kind}.sh || break
done
```

[三点滤波](tests/helper_blur.metal)有两层 noinline 调用。测试确认 tex_fs 调用 blur，blur 三次调用 tap，并用临时自调用反例验证深度限制。真机重新解码原文件，RCS0 对 128×128 RGBA8 源执行横向 [1,2,1]/4 滤波和绿色减半。[CPU 参考](tests/test_helper_live.c)用整数计算 clamp 边界与通道值，逐像素检查 256×256 目标，包含三角形内 4096 点和背景 61440 点。线性 BGRA8 IOSurface 与 RGB10A2 Tile4 UMA 均为 65536/65536，零误差。Tile4 此项使用独立 UMA 缓冲区。

最终回归按 compute、render、textured、skylight、helper、corpus 顺序运行，六个脚本均退出 0。user fence 成功计数依次为 64→65→66→68→74→76，最后的 corpus 仅离线编译。12 次提交前后 dispatch_faults=0x2→0x2、missed_irq=0→0、hang=0/4→0/4、stall=0/7→0/7，四项增量均为 0。fallback=21，tlb/bind/irqw=0/0/0，全程处于原有回退状态。相同故障位再次置位无法仅凭 sticky 位判断。

向量 4096/4096，三角形、纹理、双层合成及量化探针各目标 65536/65536。严格编译、otool、nm、dyld 映像审计及引用与资产单测 7/7 均通过。系统 libllvm-flatbuffers.dylib 仍按既有规则单独记录。此轮未改系统组件、引导或电源策略。

## Stage 1.2f · 共享 AIR 降低、系统语料和 CCS0 写回

2026-12-27，25G342，Xe-LPG 8086:7D55。复现沿用上节命令。语料脚本仅离线运行，日志位于 `/tmp/native-metal-proto/skylight/{quartzcore,coreui,coreimage}.log`。大型 `fixed_frag` 的寄存器分配可能使单个入口耗时超过一分钟。

### 编译范围

[计算入口](compiler/air_to_intel.c)与图形入口共用 [AIR 指令降低](compiler/air_render.c)。解码后检查前向 SSA 编号，按 CFG 从入口遍历基本块，在所有定义就绪后补 PHI。SWITCH 把指向同一目标的 case 合并，记录各条边的实际前驱。ALLOCA 使用函数局部 NIR 数组，GEP 按 AIR64 布局计算字节偏移。仅接受固定对象，单对象上限 16 KiB，支持 8/16/32 位分量的自然对齐访问。动态索引的小数组在计算阶段降低为条件分支。支持嵌套一层的聚合字段、向量条件选择、动态向量索引和函数内联。

独立编译保留函数常量可能启用的输出，包括点大小和多个颜色目标。空输出列表要求片元返回 void，并实际生成 image store。计算侧支持线程及工作组坐标、线程组内存、屏障、子组归约和纹理读写。以下绑定是离线编译约定，系统库未接入真实宿主。

- 计算缓冲区 0–3 用内联地址，更高槽位按 `NM_BUFFER_VA` 映射。线程组数量放在第 32 槽，工作组假定为 32×1×1，单个动态线程组缓冲区预留 16 KiB。
- 初始化后的全局结构体由宿主在 `0x10000000 + SSA编号 × 65536` 提供。独立纹理绑定从 1 开始，240 预留为空表面。纹理和采样器可经 PHI 或 select 传递动态索引。
- ISA 统计只证明通过 NIR 校验并生成目标机器码。尚未验证系统管线链接、函数常量特化、宿主资源布局、系统着色器输出和白果对照。

### CCS0 真机结果

[stack_switch.metal](tests/stack_switch.metal)先根据逐通道比较选择原向量或反序向量，再动态读取局部数组，用 switch 计算结果，写回 FP32 缓冲区。编译测试要求 AIR 中实际存在 ALLOCA、SWITCH、向量 VSELECT 和 SHUFFLEVECTOR。本次各 1 条，SIMD16，832 字节，64 组 × 64 线程。[提交器](xe_submit/vec_add_live.c)拒绝需要 scratch 的程序，验证 user fence、PostSync、哨兵覆盖和每个 CPU 参考值。两个内核分别 4096/4096 完全匹配，最大误差均为 0。此项验证缓冲区写回，二维纹理写入仅离线编译。

五个真机脚本 compute、render、textured、skylight、helper 均退出 0。三角形、纹理、合成和三点滤波的逐像素目标均为 65536/65536。最终回归 13 次提交，uf 99→112，dispatch_faults 0x2→0x2，missed_irq 0→0，hang 0/4→0/4，stall 0/6→0/6，四项开机增量均为 0。任务最初采样为 stall 0/7，滚动 24 小时窗口在最终回归前减少 1。fallback 保持 21，tlb/bind/irqw 为 0/0/0。已有 sticky 故障位无法指示同位重复置位。严格 C 编译、otool、nm、dyld 映像审计及引用与资产单测 7/7 通过。

### 系统语料

按每个文件中不同的 bitcode 切片计数。共享切片只计一次。QuartzCore 只读 FAT 中的 AIR64 切片。CoreImage 扫描 11 个 MTLB 文件，另 3 个 `*_bin.metallib` GPU 归档没有直接 AIR64 切片。CoreUI 的 17 个导出共享 1 个库模块。库导出没有可直接编译的 VS/FS/CS 入口，计入总数并单列。

| 系统库或子集 | AIR | NIR | Xe-LPG ISA |
|---|---:|---:|---:|
| SkyLight | 31/31 | 31/31 | 31/31 |
| QuartzCore VS | 37/37 | 37/37 | 37/37 |
| QuartzCore FS | 119/119 | 119/119 | 119/119 |
| QuartzCore CS | 14/24 | 8/24 | 8/24 |
| QuartzCore 全部 | 170/180 | 164/180 | 164/180 |
| 其中非 imageblock | 164/164 | 164/164 | 164/164 |
| 其中 imageblock | 6/16 | 0/16 | 0/16 |
| CoreUI | 0/1 | 0/1 | 0/1 |
| CoreImage 全部 | 43/2182 | 19/2182 | 19/2182 |
| 其中 CoreImage CS | 43/360 | 19/360 | 19/360 |

SkyLight VS 7/7、FS 24/24。QuartzCore 非 imageblock 从 137/164 升至 164/164。`glass_foreground_lph` 和 `glass_foreground_sdf_lph` 分别生成 16,672 和 25,760 字节 ISA，两个 lpf 变体也通过。`fixed_frag_lph_cph`、`fixed_frag_lph_cpf`、`fixed_frag_lpf_cpf` 分别生成 1,623,712、1,624,128、1,560,016 字节 ISA。当前门禁要求 37 个 VS、119 个 FS 和 8 个常规 CS 全部通过。

16 个 imageblock 入口仍未通过，按首个阻塞位置列出。

- 解码通过但参数 0 的 imageblock 资源尚未映射到 NIR 的 6 项包括 `variable_blur_copy_base_mip_compute`、`variable_blur_downsample_compute`、`variable_blur_downsample_compute_agx2`、`tile_downsample_1`、`tile_downsample_2`、`tile_average_luma`。
- FUNCTION_BLOCK record 58 阻塞 10 项，包括 `tile_downsample_4`、`tile_downsample_8`、`tile_simd_blur_27`、`tile_simd_blur_23`、`tile_simd_blur_19`、`tile_simd_blur_15`、`tile_simd_blur_11`、`tile_simd_blur_7`、`tile_simd_blur_5`、`tile_average_luma_quad`。

CoreUI 单个共享库切片的首个导出 `CUIScaleClampKernel` 在入口名称核对处失败。CoreImage 前五类缺口按首个失败归类，依次为无独立阶段的库导出 1822、FUNCTION_BLOCK record 34 CALL 300、入口元数据 16、`air.gather_texture_2d.v4f16` 4、`air.atomic.global.store.i32` 3。库导出的计数表示当前解码器要求独立阶段入口，未测试宿主拼接后的可用性。

## Stage 1.2g · imageblock、可见函数链接和 CCS0 二维纹理写回

2026-12-27，macOS 26.7.3 25G342，8086:7D55 rev 08。下表按不同 AIR 切片统计。库函数另按导出名核对，不能当作独立计算管线。

| 语料 | 1.2f ISA | 1.2g AIR | 1.2g NIR / ISA |
|---|---:|---:|---:|
| SkyLight | 31/31 | 31/31 | 31/31 |
| QuartzCore 非 imageblock | 164/164 | 164/164 | 164/164 |
| QuartzCore imageblock | 0/16 | 16/16 | 16/16 |
| QuartzCore 合计 | 164/180 | 180/180 | 180/180 |
| CoreUI 库 | 无独立入口 | 1/1，17/17 导出 | 不适用 |
| CoreImage 库 | 无独立入口 | 1822/1822，2887/2887 导出 | 不适用 |
| CoreImage CS 未绑定可见函数表 | 19/360 | 360/360 | 60/360 |
| CoreImage CS 绑定单一可见函数 | 未测 | 360/360 | 360/360 |

QuartzCore 分阶段为 VS 37/37、FS 119/119、CS 24/24。CoreImage 两行使用相同的 360 个入口。60 个独立通过，另 300 个需要指定链接目标。单目标编译没有剩余失败项，未绑定时只有一类失败，即 300 个 `unlinked visible function table`。上轮五类阻塞的处理如下。

| 1.2f 首个阻塞 | 1.2g 结果 |
|---|---|
| 1822 个无独立阶段的库切片 | 按 STRTAB 精确匹配函数名，解码指定函数体和可达 helper。只计 AIR |
| 300 个 record 34 CALL | 识别显式函数类型和指向该类型的指针，校验跨模块签名，单目标内联 300/300 |
| 16 个入口元数据错误 | 识别 read_write、uint、ushort 和二维数组纹理 |
| 4 个 gather | NIR tg4，显式通道和偏移 |
| 3 个 global atomic store | 32 位 relaxed exchange，另支持 add、signed min/max 与 SLM 原子操作 |

[语料门禁](tests/test_quartzcore_corpus.c)分别检查未绑定和绑定两种结果，并拒绝不存在的导出名和不相容的调用签名。[apply_gain](tests/visible.metal)由 Metal 工具链独立编译，从参数表读取输入索引和增益，返回经缩放的 float4。离线假定所有有效表项均指向该定义。比较返回类型、参数、结构布局与地址空间，opaque 资源仅比较外层结构和地址空间。未实现不同表项指向不同函数的运行时分派。没有以此验证系统 CoreImage 管线、CoreUI 宿主调用、实际参数布局或系统滤镜输出。

### imageblock 离线约定

10 个失败切片中首次出现的 FUNCTION_BLOCK record 58 均为单操作数 1，表示对前一个 SSA 结果执行 FREEZE。例如 `tile_simd_blur_27` 在纹理读取后冻结聚合返回值，再提取颜色。解码器保留源类型与独立 SSA 编号。降低沿用已具体化的值或聚合字段，未实现完整 poison 传播。另 6 个切片原先卡在参数 0。现在识别 `air.imageblock`、quad lane 和 quadgroup 编号，支持 quad XOR、SIMD shuffle、跨向量填充和屏障。

- 隐式布局使用 BTI 241 的浮点二维图集，工作组原点为组坐标乘 32，叠加块内坐标。仅覆盖当前语料的零附件、零样本选择。
- 显式布局把 SLM 前 32 KiB 留给线程组对象，后 8 KiB 存放 32×32 个 half4，行距 256 字节。切片导出每个线程写一个 texel，使用 AIR 提供的源偏移、目的位置和 LOD。
- 语料仍按 32×1×1 编译。这里的图集、SLM、四线程分组和逐线程导出都是离线约定。尚未验证 Apple tile 尺寸、跨阶段驻留、整块导出的覆盖范围或同步等价性。没有把这些系统着色器提交到 GPU。

### 真机闭环与复现

[write_2d.metal](tests/write_2d.metal)使用 `texture2d<float, access::write>`，要求 AIR 恰有一条 `air.write_texture_2d.v4f32`。[CCS0 测试](xe_submit/write_2d_live.c)使用 ISL 线性 B8G8R8A8_UNORM storage surface、BTI 1、gen125 Binding Table Pool 和 COMPUTE_WALKER。SIMD16，ISA 464 字节，8×256 组，每组 32×1。IOSurface 以 MAP_USERPTR 绑定，行距 1024 字节，无影子缓冲。GPU 覆盖哨兵后，CPU 等待 user fence 和 PostSync，重新锁定同一 IOSurface，按 B=x XOR y、G=y、R=x、A=255 逐字节核对，65536/65536，误差 0。此项只验证自编二维写入内核。没有白果对照。

从仓库根目录运行。下例的故障位只对应本次开机，先核对实际基线。独立检查新批次可用 `native-metal/scripts/build_stage1_write_2d.sh --offline`。

```sh
./hacktion counters
for kind in compute render textured skylight helper write_2d corpus; do
    NM_EXPECT_DISPATCH_FAULTS=0x2 ./native-metal/scripts/build_stage1_${kind}.sh || break
done
./hacktion counters
```

语料日志在 `/tmp/native-metal-proto/skylight/` 下的 `corpus.log`、`quartzcore.log`、`coreui.log`、`coreimage-unlinked.log` 和 `coreimage.log`。

最终六个真机脚本共 14 次提交，uf 137→151。向量与栈测试各 4096/4096，三角形、纹理、合成、量化探针、三点滤波及二维写入各目标均为 65536/65536。二维写入的 user fence 为 `0x55aa0002`，PostSync 为 `0xc0ffee123456789a`。严格 C 编译、otool、nm、dyld 映像审计和引用与资产单测 7/7 均通过。系统 libllvm-flatbuffers.dylib 沿用既有单独记录规则。验证版 gen125 打包器拒绝原 walker 的 L1CC_UC，两个计算路径统一使用 L1CC_WB 并重新实测。

| 真机窗口 | 前 | 后 | 开机增量 |
|---|---:|---:|---:|
| dispatch_faults | 0x2 | 0x2 | 0 |
| missed_irq | 0 | 0 | 0 |
| hang（开机/24h） | 0/4 | 0/4 | 0 |
| stall（开机/24h） | 0/6 | 0/6 | 0 |

fallback 保持 22，tlb/bind/irqw 为 0/0/0。本次仅覆盖已有回退状态。相同 sticky 位再次置位无法靠差值识别。未改动系统组件、引导和电源策略。

## Stage 1.2h · 系统 SkyLight 像素、动态可见函数与 MPS 语料

本机 macOS 26.7.3（25G342），Intel 8086:7D55 rev 08。下列真机验证使用独立进程、私有 PPGTT 和现有 IntelXe 提交通道。未接管 WindowServer，未在白果上对照。

### 原版 SkyLight 的两次 RCS0 绘制

[测试程序](xe_submit/skylight_live.c)只读加载系统 `/System/Library/PrivateFrameworks/SkyLight.framework/Resources/SkyLightShaders.air64.metallib`，SHA-256 为 `82c39211aaf913623f4cb0537f550780fe963b34c1c05b779b9fff17d2238f61`。从库目录按名称选择 AIR，未修改字节码。顶点缓冲区 0 按 vertex_id 拉取，每顶点 32 字节，两个属性分别从 0、16 字节开始。缓冲区 1 放列主序矩阵，位置变换为 (x−0.5, y/2−0.25, 0.5, 1)。链接时检查原始语义和向量类型，两组均为 VUE 2 → FS 0，SIMD16 像素着色。

| Apple VS + FS | 属性 0 / 1 | VS / FS ISA 字节 | BGRA8 精确匹配 |
|---|---|---:|---:|
| SimpleColorVertex + SimpleColorFragment | float4 颜色 / float2 位置 | 720 / 384 | 65536/65536 |
| SimpleVertex + SimpleTextureFragment | float2 位置 / float2 UV | 720 / 272 | 65536/65536 |

纹理 0 是 128×128 RGBA8，采样器 0 使用 nearest、clamp。纹理按 (u, v, u XOR v, 255) 填充。CPU 根据屏幕像素中心和三角形顶点 (64,160)、(192,160)、(64,96) 单独判断覆盖。内部 4096 点应为颜色 0xffff8040 或纹理 (x−64,159−y) 的 BGRA 值，外部 61440 点保留 0xdeadbeef。两次均直接绑定 256×256、行距 1024 的 IOSurface，user fence 0x55aa0002 和 PostSync 0xc0ffee123456789a 完成后重新 IOSurfaceLock，只读逐像素比较，误差为零。

### 两目标 visible_function_table

[编译器](compiler/air_render.c)保留运行时索引，按槽位生成条件跳转，在命中分支内联对应函数并通过 PHI 合并。每个目标独立校验签名。显式表支持 1–32 个无嵌套 helper 的标量或短向量返回目标。越界返回零是本原型约定。未指定数量时沿用单目标特化。

- [真机 Metal 样例](tests/dispatch.metal)把 add_values 和 subtract_values 绑定到 0、1。编译后由 CPU 填充索引 (i XOR (i >> 4)) AND 1，在同一 SIMD 组内切换。CCS0 SIMD16、592 字节 ISA，每个目标 2048 点，4096/4096 精确匹配，最大误差 0。另测了第二个目标签名错误时拒绝编译。
- CoreImage 系统语料使用[签名匹配的测试函数](tests/visible.metal) apply_gain 和 add_bias 进行链接。2887/2887 个导出完成 AIR 解码，未链接时 CS ISA 为 60/360，单目标与双目标均为 360/360，其中表调用各 300/300。系统语料测编译覆盖率，真机数值来自上面的自编 Metal 样例，未执行系统滤镜。

### MPS 首轮离线扫描

[扫描脚本](scripts/build_stage1_mps.sh)只取七个子框架 Resources 目录的直接 AIR 切片，按计算入口和库导出分别统计。每个 CS 在独立子进程内编译，异常退出计作失败，防止截断其余语料。计数按首次失败归类，消除首个缺口后可能暴露下一条不支持的指令。visible 只计 AIR 解码。未执行 MPS 工作负载。

基线 838ba40 的前五类为别名作用域元数据误作 SSA 操作数 532、air.convert.u.v2i32.u.v2i16 529、FUNCTION_BLOCK record 15（unreachable）277、入口元数据 177、air.sample_texture_2d_array.v4f32 146。本轮识别只含 metadata 参数的 void noalias 声明，补全带符号和无符号的两通道整数宽度转换、i32 极值运算，并扩充纹理资源类型识别。未将未支持的资源操作视作成功。

| 指标 | 基线 | 本轮 | 新增 |
|---|---:|---:|---:|
| CS AIR | 2718/3378 (80.46%) | 2790/3378 (82.59%) | 72 |
| CS NIR 验证及 ISA | 1268/3378 (37.54%) | 1609/3378 (47.63%) | 341 |
| 库导出 AIR | 3897/4445 (87.67%) | 4429/4445 (99.64%) | 532 |

逐条对齐七库扫描顺序与名称，原有 1268 个 ISA 入口全保留。新增项按原首错分组，272 个来自整数转换，69 个来自 i32 极值。剩余前五类为 record 15 共 277、二维数组采样 193、入口元数据 105、二维 gather 89、memset 87。MPSImage 的 generate_keypoint_list 在前后两轮都触发 Mesa nir_is_op_nuw 位宽断言（子进程 SIGABRT），计入失败。未关闭断言，未给该内核生成可用 ISA。

### 回归与复现

从仓库根目录执行。下列 0x22 只对应这次开机，脚本会拒绝与基线不符的故障位。仅测试 SkyLight 编译和批次时可加 `--offline`。MPS 详细日志在 `/tmp/native-metal-proto/skylight/mps.log`，CoreImage 双目标日志为同目录 `coreimage-dynamic.log`。

```sh
./hacktion counters
for kind in compute render textured skylight helper write_2d skylight_live corpus mps; do
    NM_EXPECT_DISPATCH_FAULTS=0x22 ./native-metal/scripts/build_stage1_${kind}.sh || break
done
(cd matebook14-native/tests && PYTHONDONTWRITEBYTECODE=1 python3 -m unittest test_references test_asset_hygiene)
./hacktion counters
```

离线 SkyLight 31/31、QuartzCore 180/180 生成 ISA，CoreUI 17/17 导出完成 AIR 解码。向量、栈与动态表各 4096/4096，三角形、纹理、双层合成、量化探针、三点滤波、二维写入和两次 SkyLight 绘制的每个目标均为 65536/65536。C11 使用 -Wall -Wextra -Werror，otool、nm 与 dyld 映像检查通过。系统 libllvm-flatbuffers.dylib 按既有规则单列。引用和资产测试 7/7 通过。整套 Python 测试共 339 项，跳过 4 项，其余通过。

| 本机计数器 | 开始 | 结束 | 开机增量 |
|---|---:|---:|---:|
| dispatch_faults | 0x22 | 0x22 | 0 |
| missed_irq | 0 | 0 | 0 |
| hang（开机/24h） | 1/4 | 1/4 | 0 |
| stall（开机/24h） | 0/6 | 0/6 | 0 |

fallback 保持 768。已有粘滞位再次置位无法由增量排除。以上只覆盖本次开机的设备状态。

## Stage 1.2i · QuartzCore 系统着色器真机验证与 MPS 七库回归

### QuartzCore · 25G342 本机 8086:7D55 rev 08

[真机脚本](scripts/build_stage1_quartzcore_live.sh)只读打开
`/System/Library/Frameworks/QuartzCore.framework/Resources/default.metallib`。
[切片解析](air/direct.h)只接受直接 MTLB 或 FAT 表中的 AIR64（0x01000017），不搜索 GPU 归档中的嵌套 MTLB。以下两组共享苹果原版 VS，原始 AIR 未改写。经 NIR 校验和 Intel 12.70 后端编译，RCS0 以四顶点 triangle strip 覆盖全屏，PS 使用 SIMD16。

| VS | FS | 源纹理 | VS / FS 字节 | BGRA8 匹配 | 错误 |
|---|---|---|---:|---:|---:|
| read_surf_vert | read_surf_frag | RGBA8 UNORM | 224 / 976 | 65536/65536 | 0 |
| read_surf_vert | read_surf_frag_rg_uint | RGBA8 UINT | 224 / 880 | 65536/65536 | 0 |

VS 只读 vertex_id，VUE 传位置，无用户 varying。FS 取像素中心坐标、只读 buffer 0 的 mip 0 和 texture 0（BTI 1），通过 `air.get_read_sampler` 和整数坐标读取，不需要外部 sampler 参数。输出为 RT 0（BTI 0）。源纹理和目标均为 256×256，源 RGBA 字节为 (x, y, x XOR y, 255)。[CPU 参考](xe_submit/quartzcore_live.c)对第一组独立计算 BGRA 通道顺序，第二组按原始 half 系数 0x1419 缩放 R/G，先舍入到 half 再量化至 UNORM8，B=0、A=255。两次均直接 MAP_USERPTR 到行距 1024 的 IOSurface。user fence 0x55aa0002 和 PostSync 0xc0ffee123456789a 完成后重新 IOSurfaceLock 逐像素检查。该测试覆盖这两条读取路径，未运行完整 Core Animation 合成器。

### MPS · 离线编译

对 0101a86 和本轮使用相同的七个系统库与 32 线程编译配置。按 CS 的首次失败统计，原先 1769 个失败的前五类为 FUNCTION_BLOCK record 15 共 261、二维数组 f32 采样 193、入口元数据 105、二维 f32 gather 89、私有内存 memset 87。上一节的 277 包括 16 个库导出。本轮分开统计库导出，按库内导出顺序汇总 CS，最多并行四个隔离的编译子进程。

- record 15 解为 unreachable，作为 CFG 终结指令处理，保留 PHI 前驱关系。GEP 和 BINOP 解码识别前向 SSA 引用附带的类型。
- 二维数组采样将层索引与坐标组合，偏移仍为二维。gather 和写入支持经 helper 传递的动态资源句柄。栈上的 64 位句柄由两个 32 位字重组。非易失、常量长度且按整字覆盖的栈基址 memset 复制字节模式并检查分配长度。
- 入口识别 array_ref、额外纹理类型、网格线程数和 SIMD 宽度。离线 ABI 为符号位置保留 BTI 129–239 并记录位置全局量，array_ref 描述符按参数序号放在 0x20000000 起的 64 KiB 槽。buffer 31 基址加 4112 存网格线程数，加 8192 存函数常量存在位。需要宿主填充这些资源，未在真机运行 MPS 内核或验证框架绑定。
- `generate_keypoint_list` 基线在 Mesa 访存向量化过程中触发 `nir_is_op_nuw` 等宽断言。窄整数左移使用 32 位移位量。[Mesa 补丁](patches/mesa-f01e9b0.diff)在操作数宽度不同时放弃该左移的无符号无溢出推断，保留断言及 `nir_validate_shader`。本机离线生成 2848 字节 ISA。

| 七库指标 | 0101a86 | 1.2i | 新增 |
|---|---:|---:|---:|
| CS AIR | 2790/3378 (82.59%) | 3217/3378 (95.23%) | 427 |
| CS NIR 校验 | 1609/3378 (47.63%) | 2592/3378 (76.73%) | 983 |
| CS ISA | 1609/3378 (47.63%) | 2592/3378 (76.73%) | 983 |
| 库导出 AIR | 4429/4445 (99.64%) | 4445/4445 (100%) | 16 |

[逐项门禁](tests/check_mps.py)按名称与扫描顺序核对，原有 AIR、NIR、ISA 通过项全部保留，最终无子进程信号退出。原五类按同一批入口跟踪，record 15 的 261 项中有 255 项通过 AIR、89 项生成 ISA，二维数组 f32 采样 193/193、入口元数据 16/105（AIR 102/105）、二维 f32 gather 89/89、memset 84/87 生成 ISA。剩余两个 memset 超出当前处理范围，另一个入口未支持 ctz。50,000 多条 AIR 指令的 copyWeightsAndBiasesApple 生成 5,611,568 字节 ISA，寄存器分配耗时数分钟。

剩余 786 个 CS 按首错分类。下表合并同类可见函数名和 BR 的目标块号，保留完整日志便于逐项诊断。BR 表示最后记录的指令，可能在后续 PHI 连边时才失败，不能据此认定跳转指令本身有误。

| 剩余前五类 | CS 数 |
|---|---:|
| MTL_VISIBLE_FN_REF 外部可见函数引用 | 150 |
| BR 及其后续控制流处理 | 130 |
| AIR bitcode decode failed，未细分 | 34 |
| FUNCTION_BLOCK record 19，alloca | 30 |
| FUNCTION_BLOCK record 7，insertelement | 29 |

### 复现与计数器

从仓库根目录执行。基线日志须在旧版本运行扫描后另存，避免被新日志覆盖。可通过 `NM_MPS_BASELINE` 指定，未设置时仍检查总量、最低覆盖率、关键内核及异常退出。可用 `NM_MPS_LOG` 指定输出文件。本轮实际使用 `/tmp/native-metal-proto/skylight/mps-1.2i.log`。

```sh
./hacktion counters
for kind in compute render textured skylight helper write_2d skylight_live quartzcore_live corpus mps; do
    NM_EXPECT_DISPATCH_FAULTS=0x22 ./native-metal/scripts/build_stage1_${kind}.sh || break
done
(cd matebook14-native/tests && PYTHONDONTWRITEBYTECODE=1 python3 -m unittest test_references test_asset_hygiene)
./hacktion counters
```

上述 0x22 仅适用于本轮开机。十个脚本均退出 0。C11 编译使用 -Wall -Wextra -Werror，otool、nm 与 dyld 映像审计通过，系统 libllvm-flatbuffers.dylib 单列。SkyLight 31/31、QuartzCore 180/180、CoreUI AIR 17/17、CoreImage 单目标及双目标各 360/360。向量、栈、动态表各 4096/4096，所有绘制与二维写入目标各 65536/65536。引用与资产单测 7/7。额外 Python 测试共 339 项，跳过 4 项，其余通过。额外的全仓宿主测试 `./hacktion test --all` 有 91 项通过、20 项失败，其中 IntelXe 固件测试打开文件失败，11 个历史插件测试和 8 个旧媒体测试缺少 Vulkan 或 vk_video 头文件。

| 本机计数器 | 最终回归开始 | 最终回归结束 | 开机增量 |
|---|---:|---:|---:|
| dispatch_faults | 0x22 | 0x22 | 0 |
| missed_irq | 0 | 0 | 0 |
| hang（开机/24h） | 1/4 | 1/4 | 0 |
| stall（开机/24h） | 0/6 | 0/6 | 0 |

真机脚本期间 uf 233→252，fallback 771→771。包括离线扫描的最终窗口内 fallback 771→790，任务首次采样为 768。计数器全机共享，无法仅凭采样归因。已有粘滞故障位再次置位无法由增量排除。本轮没有白果对照。

## Stage 1.2j · 原版 MPS 计算内核与七库回归

### CCS0 真机验证

[独立脚本](scripts/build_stage1_mps_live.sh)只读打开系统的
`MetalPerformanceShaders.framework/Frameworks/MPSNeuralNetwork.framework/Resources/default.metallib`。
[提交器](xe_submit/vec_add_live.c)选择直接 AIR64 切片，按名称查找原始入口，核对参数顺序、读写属性、地址空间和标量宽度。两个内核均无需可见函数或额外函数常量。原始 AIR 不做改写，经过 NIR 校验和 gfx 12.70 编译后，由 IntelXe UserClient 提交到 `8086:7D55` CCS0。当前验证范围是独立进程、这两个入口及三缓冲区 ABI，尚未验证系统 Metal 插件、MPS 框架自动绑定或其他 MPS 内核的数值结果。

`buffer(0)` 为 FP32 输出，`buffer(1)` 为源数组或填充值，`buffer(2)` 为 16 位无符号长度。64 组 × 64 线程覆盖 4096 个位置。长度取 4079，刻意让最后一组跨过边界。输入按 `((4051 * i mod 4096) - 2048) / 32 + 1/64` 排列，含正负值。复制测试按索引读取，填充测试统一读取第一个值。CPU 在提交前保存参考值，输出预填 -99999。等待 user fence 并核对 PostSync 后逐项按位比较，末尾 17 项须保持哨兵。

### 离线编译范围

- AIR 解码保留动态 alloca 的计数 SSA，静态分配按元素数检查 16 KiB 上限。没有大小上界的动态分配在降低阶段拒绝。向量常量最多记录 64 个分量，普通 NIR 向量路径支持 8 和 16 分量。64 分量矩阵指令仍需专门实现。
- PHI 在建立时保留线程组地址空间，包括同空间的空指针。私有指针从已有入边取得栈对象，连回边时检查每个输入的位宽、分量数、栈对象和共享标记。多个动态线程组缓冲区按参数顺序平分 16 KiB，向下对齐到 64 字节，宿主须满足该容量约束。
- 增加 BF16 布局与转换、整数和浮点向量转换、子组操作、数组 gather 和有符号纹理路径。BF16 经 FP32 处理后按最近偶数舍入。sinpi/cospi 先对 2 取余再换算弧度，这些路径没有真机 ULP 结论。
- 仅七库扫描显式启用 `strided_callbacks`。它为指定的 `.MTL_VISIBLE_FN_REF` 提供离线张量读写实现，使用四维坐标和额外索引，不解释两个不透明上下文参数。宿主须在 `NM_BUFFER_VA(31) + 16384` 起按 64 字节槽依次提供 prefixPrimary、prefixSecondary、prefixTertiary、postfixPrimary、prefixQuaternary、postfixPrimaryAccumulate 的基址和五个有符号 64 位字节步长。复数使用相邻两个 FP32，累加按分量执行浮点原子加。此项属于显式特化的 ISA 覆盖，不代表苹果运行时实际选用的函数或资源布局。普通编译与真机测试默认关闭该选项。

### 25G342 实测

| CCS0 原版入口 | SIMD | ISA | 位匹配 | 有效写入 | 未改动尾部 | 最大误差 |
|---|---:|---:|---:|---:|---:|---:|
| batchNormSimpleBufferCopy | 16 | 512 B | 4096/4096 | 4079 | 17 | 0 |
| batchNormSimpleBufferFillFloat | 16 | 480 B | 4096/4096 | 4079 | 17 | 0 |

两次 user fence 均为 `0x55aa0001`，PostSync 均为 `0xc0ffee123456789a`。最终一轮 GPU 等待分别为 0.070 和 0.135 ms，仅为单次观测。SkyLight 的颜色和纹理目标、QuartzCore 的 RGBA unorm 和 RG uint 目标各自 65536/65536，均零误差。未做白果对照。

复现时先确认本次开机的粘滞位。以下 `0x22` 仅适用于本轮，旧日志须在切换版本前保存。

```sh
./hacktion counters
export NM_EXPECT_DISPATCH_FAULTS=0x22
for kind in compute render textured skylight helper write_2d skylight_live quartzcore_live mps_live corpus; do
    ./native-metal/scripts/build_stage1_${kind}.sh || exit 1
done
NM_MPS_BASELINE=/tmp/native-metal-proto/skylight/mps-1.2i.log \
NM_MPS_LOG=/tmp/mps-1.2j-bounded.log ./native-metal/scripts/build_stage1_mps.sh
(cd matebook14-native/tests && PYTHONDONTWRITEBYTECODE=1 python3 -m unittest test_references test_asset_hygiene)
./hacktion counters
```

### 七库限时扫描

原先无超时的全量扫描在 MPSNeuralNetwork 阶段停止。个别入口在 Intel 后端寄存器分配耗时数十分钟，未完成的日志不参与最终统计。为限制整机负载和等待时间，七库 CS 采用 8 个独立子进程并发，AIR 解码和 NIR → ISA 编译各有 2 秒墙钟预算。子进程在编译前写回解码状态。计时器触发时以专用退出码 124 结束，父进程区分 `timeout decode` 与 `timeout compile`，均按 `ISA=0B` 计。未收到完整返回值的 NIR 也不计成功。编译器意外信号退出、非超时回退、库导出回退或入口顺序变化仍令门禁失败。超时受并发负载影响，跨轮比较须保留日志。此前 1.2i 基线没有时间上限。

其余十个脚本退出 0。SkyLight 31/31，QuartzCore 180/180，CoreUI AIR 17/17，CoreImage 单目标与双目标各 360/360。向量、栈、动态表分别 4096/4096，所有绘制和二维写入目标零误差。构建使用 `-Wall -Wextra -Werror`，otool、nm 和运行时映像审计通过，系统 FlatBuffers 支持库单列。引用与资产单测 7/7。

本机限时扫描含构建用时 **2 分 38.84 秒**。这是一次实测，未承诺整轮硬截止时间。脚本完成扫描后，最初新增的卷积断言因超时未通过。限时门禁改为要求短入口 `canny_trace_edges` 生成 ISA，单独检查大型卷积 `cnnConvArray_1xIn_8xOut_1_1` 必须生成 ISA 或明确记录编译超时。用同一份完整日志重新运行 [check_mps.py](tests/check_mps.py) 通过，该卷积仍按失败计。

| 七库指标 | 1.2i 不限时 | 1.2j 限时 | 净变化 |
|---|---:|---:|---:|
| CS AIR | 3217/3378 (95.23%) | 3311/3378 (98.02%) | +94 |
| CS NIR 已确认 | 2592/3378 (76.73%) | 2740/3378 (81.11%) | +148 |
| CS ISA | 2592/3378 (76.73%) | 2740/3378 (81.11%) | +148 |
| 库导出 AIR | 4445/4445 | 4445/4445 | 0 |

新增 305 个 ISA，基线通过的 157 个本轮编译超时，未发现其他逐项回退，未出现编译器信号异常。全部 359 个超时均发生在编译阶段。未达到 3000 或 90% 目标。按入口及可达辅助函数中实际出现的可见函数调用清点，297 个入口引用 `.MTL_VISIBLE_FN_REF`，其中 124 个在离线特化下生成 ISA，计入上述 2740 个。

| 剩余 638 个 CS 按首错归类 | 数量 |
|---|---:|
| 编译超时 | 359 |
| FUNCTION_BLOCK record 6，extractelement | 40 |
| 内联深度或指令数上限 | 32 |
| MTL_VISIBLE_FN_REF | 13 |
| PHI、ALLOCA、air.atomic.global.cmpxchg.weak.i32 并列 | 各 12 |

| 整机计数器 | 任务开始 | 限时扫描前 | 限时扫描后 | 开机增量 |
|---|---:|---:|---:|---:|
| dispatch_faults | 0x22 | 0x22 | 0x22 | 0 |
| missed_irq | 0 | 0 | 0 | 0 |
| hang（开机/24h） | 1/4 | 1/2 | 1/2 | 0 |
| stall（开机/24h） | 0/6 | 0/3 | 0/3 | 0 |

全机 fallback 792 → 873，限时扫描窗口 872 → 873。四项开机计数无增量，24 小时滚动窗口中旧事件移出，已有粘滞位重复置位无法从差值排除。

## Stage 1.2k · CoreImage、计算 ISA 缓存与单批双层合成

### 25G342 真机结果

从系统 CoreImage.framework 的 Resources/default.metallib 只读选择直接 AIR64 切片。[真机入口](xe_submit/coreimage_live.c)核对两个函数的 bitcode SHA-256，拒绝未知版本。两者均无需可见函数链接，原始字节不变。每个 ushort2 线程处理四个 RGB8 像素。参数为宽度 252、输入行距 768 字节、输出行距 1024 字节。每行发射 64 个线程，最后一个由原内核宽度检查屏蔽。输出 256×256，右侧四列及底部三行保留 0xdeadbeef。CPU 独立按坐标和通道计算期望值，逐字比较全部输出。

| 7D55 CCS0 系统入口 | SIMD16 ISA | 目标 | 有效像素 | 哨兵 |
|---|---:|---|---:|---:|
| convert_rgb8_to_rgba8_buffer | 2432 B | RGBA8 UMA | 63756/63756 | 1780/1780 |
| convert_rgb8_to_rgba8_texture | 4192 B | BGRA8 IOSurface | 63756/63756 | 1780/1780 |

纹理入口首次等待 fence 返回 EIO，PostSync 和 user fence 均为零。旧 STATE_BASE_ADDRESS 只声明一页指令，4192 字节跨两页。[计算批次](xe_submit/compute_batch.h)改为按 ISA 字节数向上取整，入口在提交前回读 DW15。修正后两个入口各两轮磁盘回读执行通过。此次覆盖四个系统库的选定入口，尚未覆盖完整 CoreImage 滤镜管线或系统 Metal 插件。

### 缓存与基准

[isa_cache](compiler/isa_cache.h)仅接受独立计算入口。键包含原始 bitcode 的 SHA-256、入口名、local_x、PCI 0x7d55 和 NM_ISA_ABI。修改编译语义、后端版本或调度布局时需提升 ABI。进程内每个句柄有互斥锁和 8 个轮换槽，返回可独立释放的副本。磁盘保存固定小端头、调度字段和 ISA，排除指针与时间。校验魔数、版本、目标、键、长度与头部及代码的 SHA-256。损坏时重编译并在同目录通过 mkstemp 和 rename 替换。使用当前用户私有目录，摘要用于检出损坏。默认目录位于临时构建树，可用 NM_ISA_DIR 指向持久目录，未实现磁盘容量淘汰。

[专测](tests/test_isa_cache.c)覆盖选项变化、错误入口与截短 bitcode、代码及元数据篡改、ABI 不匹配、截断文件和 8 个独立进程并发重建。8 个写入者完成，最终文件摘要与初次生成一致。buffer 入口冷编译 7.260612 ms（从已解码 AIR 开始），内存命中 2000 次平均 0.012694 ms（572.0×），重新打开句柄读磁盘 200 次平均 0.041301 ms（175.8×）。命中包含键计算、复制、比对与释放。文件读数允许系统页缓存命中。

### RCS0 双层

[合成器](xe_submit/compositor_live.c)在提交前填好两套纹理与 UBO 0/1、2/3。上层按新槽位编译，使用独立 VS、PS 地址和绑定表。[单条批次](xe_submit/render_batch.h)先画底层，依次用带 CS Stall 的 PIPE_CONTROL 刷新 RT 和 Tile Cache、失效纹理缓存，再切换上层资源并绘制。结尾一次 PostSync、一次 user fence，等待上限 2 秒。两种目标各覆盖背景 61152、仅底层 1164、仅上层 920、重叠 2300 像素。单层探针仍覆盖 768/768 个源值与透明度组合。

| IOSurface | 原两次 EXEC 至 fence 时间合计 | 单次 EXEC 至 fence | CPU 逐像素 |
|---|---:|---:|---:|
| BGRA8 | 701 + 790 µs | 810 µs | 65536/65536 |
| RGB10A2 Tile4 | 862 + 578 µs | 690 µs | 65536/65536 |

时间为同机单次墙钟样本，包含驱动排队和等待，排除采样、编译及两次提交之间的 CPU 改写。不能据此推算稳态帧率。

### 复现

仅本次开机已确认历史故障位为 0x22。其他启动需先核对基线。脚本默认期望 0。

```sh
./hacktion counters
export NM_EXPECT_DISPATCH_FAULTS=0x22
for kind in isa_cache coreimage_live skylight compute render textured helper write_2d skylight_live quartzcore_live mps_live corpus; do
    ./native-metal/scripts/build_stage1_${kind}.sh || exit 1
done
./native-metal/scripts/build_stage1_mps.sh
(cd matebook14-native/tests && PYTHONDONTWRITEBYTECODE=1 python3 -m unittest test_references test_asset_hygiene)
./hacktion counters
```

七库 MPS 保持 8 进程、解码和编译各 2 秒的单入口上限。AIR 3311/3378，ISA 2734/3378，365 个编译超时。对比 1.2j 限时日志，12 个原超时入口通过，18 个原通过入口超时，无其他回退。按原顺序筛出这 18 个入口，保留相同 2 秒限制，单进程复测 18/18，未将复测结果合并进全量数字。

最终快速回归和限时语料脚本通过。SkyLight 31/31、QuartzCore 180/180、CoreUI AIR 17/17。CoreImage 独立 ISA 60/360，单目标和双目标各 360/360。SkyLight 单入口限 5 秒，QuartzCore 三个大型 fixed_frag 入口各限 300 秒，其余非 MPS 扫描入口各限 15 秒。C11 使用 -Wall -Wextra -Werror，otool、nm、dyld 映像审计通过，系统 libllvm-flatbuffers 单列。缓存专测另通过 ASan 和 UBSan。引用与资产单测 7/7。

本次启动从任务开始至离线扫描结束，dispatch_faults 0x22、missed_irq 0、hang 1、stall 0 均未变。全机 fallback 从 874 增至 907，在首次纹理 EIO 后的回归期间保持 907。已有粘滞故障位无法排除同位重复置位，全机计数也无法用于归因单个进程。

## Stage 1.2l · 7D55 RCS0 双目标、深度和 SkyLight 横向模糊

本机 25G342 离屏验证。两个脚本均支持 `--offline`，只编译、审计并生成批次。真机模式核对 PCI ID，每次 EXEC 等待 user fence 最长 2 秒，同时核对 PIPE_CONTROL PostSync 和提交前后故障计数。

```sh
./hacktion counters
# 仅当本次启动已核实历史粘滞位为 0x22 时设置，默认期望 0
export NM_EXPECT_DISPATCH_FAULTS=0x22
./native-metal/scripts/build_stage1_3d_primitives.sh
./native-metal/scripts/build_stage1_skylight_blur_live.sh
```

[primitives.metal](tests/primitives.metal) 用 vertex_id 选择顶点、instance_id 区分左右半屏。一次 EXEC 先用 UINT16 索引绘制中间 128 行（Z=0.25），再用 UINT32 索引覆盖全屏（Z=0.75）。每次 RANDOM 绘制 6 个索引、2 个实例，base vertex 和 base instance 均为 0。ISL 为 R32_FLOAT 深度用途生成 gen125 D32_FLOAT Tile4、空模板、空 HiZ 和 CLEAR_PARAMS 状态。未启用 HiZ 快清，提交前 CPU 将深度逐点初始化为 1。LESS 测试与深度写入开启。片元结构体同时写绑定槽 0 和 1，各槽映射一张独立的线性 BGRA8 IOSurface。当前双目标样例不绑定纹理，单目标纹理仍使用槽 1。

| 256×256 读回 | 本机结果 |
| --- | --- |
| RT0 实例和远近标记 | 65536/65536 精确 |
| RT1 互补标记 | 65536/65536 精确 |
| Tile4 D32 逐点解址 | 65536/65536 精确，近远各 32768 |
| SkyLight 横向模糊 | 64110/65536 精确，65536/65536 在 1 LSB 内 |

[模糊测试](xe_submit/skylight_blur_live.c) 只读解析系统 SkyLightShaders.air64.metallib，链接 SimpleVertexShadow 和 ShadowHorizontalBlurFragment。按名称设置横向、半径 12、关闭 rim 的布尔常量，检查原始半径 12 辅助函数的 13 次采样后内联。输入是逐行变化的高频 alpha 图案，采用非归一化像素坐标、线性过滤和边缘钳制，关闭颜色混合。CPU 用双精度把六对线性采样展开为 25 点卷积。BGRA8 的 B 为原始 alpha，R 和 A 为零，三者必须精确。G 为卷积结果，允许线性过滤和 UNORM 量化带来 1 级误差。实测 1426 个像素相差 1 级，最大绝对误差 1。该验证仅覆盖上述特化，未接入 WindowServer。

同轮快速回归通过。除上述两项外，还运行了 compute、render、textured、skylight、helper、write_2d、skylight_live、quartzcore_live、coreimage_live、mps_live 和 isa_cache。SkyLight 语料 31/31，引用与资产单测 7/7。另取 MPSCore 前 8 个计算入口，沿用解码和编译各 2 秒的限制，AIR、NIR、ISA 均为 8/8，未重跑七库全扫。严格编译、otool、nm 和运行时映像审计通过。全程 stall 0、hang 1、missed_irq 0、dispatch_faults 0x22，四项增量均为 0，fallback 保持 907。粘滞位无法识别同位重复置位。

## Stage 1.2m · 7D55 硬件顶点拾取、裁剪、共享内存归约与 QuartzCore 模糊

在仓库根目录运行。默认要求 `dispatch_faults=0`。本次 25G342 启动已有 `0x22`，仅在确认本机基线相同时设置下方环境变量。

```sh
./hacktion counters
export NM_EXPECT_DISPATCH_FAULTS=0x22
./native-metal/scripts/build_stage1_vbuf_slm.sh --offline
./native-metal/scripts/build_stage1_vbuf_slm.sh
# 包括上述三项真机验证、另外 13 个快速脚本和仓库单测
./native-metal/scripts/regress_stage1_fast.sh
```

| 本机提交 | CPU 参考与实测 |
| --- | --- |
| RCS0 [stage_in 与裁剪](xe_submit/vbuf_scissor_live.c) | BGRA8 IOSurface 65536/65536 精确。框内 29568 个渐变像素，框外 35968 个 0xdeadbeef |
| CCS0 [线程组归约](xe_submit/slm_reduce_live.c) | 4096 个 FP32 输入，64/64 组与串行求和逐位相等，最大误差 0。输出尾部 4032 个哨兵全部保留 |
| RCS0 [QuartzCore 四次双线性采样](xe_submit/quartzcore_fx_live.c) | BGRA8 IOSurface 65536/65536 精确，100%，最大误差 0 LSB，门槛为每通道 ≤1 LSB |

[顶点测试](tests/vbuf_scissor.metal) 使用步长 32 字节的交错数据，偏移 0 和 16 处分别为 float2 和 float4。编译器将属性降为 NIR 顶点输入，提交前检查 BRW 输入掩码、URB 读长和 vertex_id 禁用状态。gen125 的 VERTEX_BUFFERS 和 VERTEX_ELEMENTS 提供属性。超大三角形覆盖整个 256×256 目标，RASTER 开启硬件裁剪，SCISSOR_RECT 的闭区间为 X 37–212、Y 29–196。CPU 直接从像素坐标构造预期颜色。

[归约内核](tests/slm_reduce.metal) 依次以 32、16、8、4、2、1 为步长，每轮全部线程在分支前同步。BRW 报告 4 个 SIMD16 线程、256 字节静态 SLM。INTERFACE_DESCRIPTOR_DATA 使用 Encodes1K，首选分配编码 9（16 KiB），BarrierEnable 开启，NumberOfBarriers 为 1。此处测试只覆盖 1 KiB SLM 分配粒度。ISA 缓存 ABI 升至 2，保存共享字节数、首选分配编码和屏障标记，专测验证内存和磁盘回读。

QuartzCore 从系统框架 Resources/default.metallib 的直接 AIR64 切片读取 downsample_blur_vert_lph 和 single_pass_blur_3_lph。仅将解码后的纹理槽 3 绑定到唯一的采样表项，保留系统字节码。使用归一化坐标、四个半像素偏移和边缘钳制，输入含双色棋盘及 X/Y 渐变。CPU 在整数域用两个方向的 [1, 2, 1] 权重计算 3×3 卷积，独立核对 BGRA 四通道。结果限于该参数组合和独立进程离屏提交，未验证系统合成器接入。

本机 14 个快速脚本、引用与资产单测 7/7 全部通过。C11 严格编译无警告，otool、nm 和运行时映像审计通过，系统 libllvm-flatbuffers 支持库单列。每次提交均使用 2 秒 user fence 超时并检查 PostSync。回归前后 stall 0、hang 1、missed_irq 0、dispatch_faults 0x22，四项增量均为 0，fallback 保持 907。粘滞位无法识别同位重复置位。未跑全量 MPS 语料。

## Stage 1.2n 半精度渲染、Mipmap 和全局原子

从仓库根目录运行。先核对本次启动的计数器。默认要求 `dispatch_faults=0`，本次实测已有 `0x22`，仅在确认基线相同时沿用上一节的环境变量。

```sh
./hacktion counters
./native-metal/scripts/build_stage1_hdr_atomic.sh --offline
./native-metal/scripts/build_stage1_hdr_atomic.sh
./native-metal/scripts/regress_stage1_fast.sh
```

以下结果来自 25G342 的 8086:7D55。两项 RCS0 用例都直接绑定 256×256 线性 RGhA IOSurface，每行 2048 字节。CPU 在 IOSurfaceLock 内逐像素比较全部四个 binary16 分量的原始位。

- [HDR 与 Mipmap](xe_submit/hdr_mipmap_live.c) 实测 65536/65536。ISL 计算两级 RGBA16Float 纹理的偏移和行距。64×64 的红色分量为 1.5–2.5，32×32 为 4 和 5 交替。[片元函数](tests/hdr_mipmap.metal) 将 LOD 0、LOD 1、LOD 0 双轴偏移半个纹素、LOD 0.5 分别写入 RGBA。CPU 独立计算边缘钳制、四点加权和跨级插值。首轮 L1 使用四分之一步长时仅 48000/65536 逐位匹配，观察到半精度舍入差异。最终向量使用可精确表示的插值结果，未放宽比较条件。任意数据的舍入行为仍待验证。
- [CCS0 直方图](tests/atomic_hist.metal) 以 64 组各 64 线程竞争同一组全局地址。16/16 桶与串行计数一致，最大值 8189，总和 16816655，4078 个尾部哨兵完好。
- [QuartzCore 轴向着色](xe_submit/quartzcore_edr_live.c) 实测 65536/65536，最大绝对误差 0。从系统 default.metallib 直接解码 std_vert1_lph 与 axial_shading_frag_lph。绑定属性 0、1、3 和纹理 3，使用 half4 顶点色调制中间 128 列的采样值及两侧的区间外颜色。仅绑定颜色附件 0，未改写原始 AIR。未验证第二附件、edr_scale_lph、Liquid Glass 或屏幕 EDR 输出。

本机快速回归 15/15，仓库单测 7/7。严格编译、otool、nm 与加载映像审计通过。每次提交均检查 2 秒 user fence 与 PostSync。回归前后 stall 0、hang 1、missed_irq 0、dispatch_faults 0x22，四项增量均为 0。粘滞位无法识别同位重复置位。仅运行快速 MPS 用例。

## Stage 1.2o  BCS0 双向 Tile4、S8 模板与 QuartzCore EDR

在仓库根目录运行。默认要求 dispatch_faults 为零。仅当本次启动已确认基线为 0x22 时，才按前文设置 NM_EXPECT_DISPATCH_FAULTS。

```sh
./hacktion counters
./native-metal/scripts/build_stage1_bcs_stencil.sh --offline
./native-metal/scripts/build_stage1_bcs_stencil.sh
./native-metal/scripts/regress_stage1_fast.sh
```

以下为 macOS 26.7.3 25G342、8086:7D55 rev 08 的 256×256 离屏结果。每次 EXEC 均设 2 秒 user fence 超时，检查 PostSync，并在 IOSurfaceLock 内核对输出。

- [GT0 BCS0](xe_submit/bcs_blit_live.c) 在同一批次中对三块直接 MAP_USERPTR 的 IOSurface 连做两次硬件复制。Linear BGRA8 → 不透明 Tile4 和 Tile4 → 独立 Linear BGRA8 各匹配 65536/65536。两次 MI_FLUSH_DW 分别写回 1 和 0xc0ffee123456789a。CPU 只初始化、读回及按 Tile4 地址公式核对，未参与布局转换。固定 Mesa f01e9b0 的 gen125_pack.h 无 GFX125_XY_FAST_COPY_BLT，实际使用 GFX125_XY_BLOCK_COPY_BLT。按仓内 bcs_gen125_test 核对系统内存标志、MTL UC 索引 9、HALIGN_128 和 VALIGN_4。线性 pitch 以字节计，Tile4 以 dword 计。此结果覆盖该硬件复制路径，未验证 FAST_COPY 指令或完整 MTLBlitCommandEncoder API。
- [RCS0 模板](xe_submit/stencil_live.c) 由 ISL 生成含 3DSTATE_STENCIL_BUFFER 的 Tile4 S8 状态。[第一遍](tests/stencil_mask.metal) 绘制中心 128×128，禁用四通道颜色写入，以 ALWAYS/REPLACE 写 0x5A。第二遍全屏 EQUAL/KEEP，写掩码为零。S8 原始字节和 BGRA8 输出各匹配 65536/65536，中心为洋红，外围保留 0xdeadbeef。
- [RCS0 QuartzCore](xe_submit/quartzcore_glass_live.c) 从系统 QuartzCore.framework/Resources/default.metallib 的 AIR64 切片读取原版 std_vert1_lph 和 edr_scale_lph，未改写字节码。FS 4208 字节，专用指令区为 8 KiB。通过 framebuffer fetch 读取 RGBA16Float 颜色附件 0，缓冲区 7 提供两张各 32768 项的 half 查找表，纹理 9 映射到唯一采样表项。测试使用 alpha 1、精确可表示的渐变、缩放系数 2 和 0.5、32×32 边缘钳制棋盘噪声。CPU 直接计算各 RGB 分量的两倍加 0.5，再对非黑像素叠加 ±0.125。四通道逐位匹配 65536/65536，最大绝对误差 0。该组参数不代表系统合成器配置，未验证 Liquid Glass 或面板 EDR 输出。

本机快速回归 16/16、仓库单测 7/7 通过。严格编译、otool、nm 和加载映像审计通过。回归前后 stall 0、hang 1、missed_irq 0、dispatch_faults 0x22，四项增量均为 0，fallback 保持 907。粘滞位无法识别同位重复置位。仅运行快速 MPS 用例。

## Stage 1.2p  4x MSAA、SIMD 子组与 Tahoe Liquid Glass

在仓库根目录运行。默认要求 `dispatch_faults=0`。仅当本次启动已确认基线为 `0x22` 时，才按前文设置 `NM_EXPECT_DISPATCH_FAULTS`。

```sh
./hacktion counters
./native-metal/scripts/build_stage1_msaa_glass.sh --offline
./native-metal/scripts/build_stage1_msaa_glass.sh
./native-metal/scripts/regress_stage1_fast.sh
```

以下为 macOS 26.7.3 25G342、8086:7D55 rev 08 本机离屏结果。每次 EXEC 分别检查 2 秒 user fence 和 PostSync。

- [RCS0 4x MSAA](xe_submit/msaa4x_live.c) 使用 ISL 创建 1 MiB BGRA8 颜色面。当前 Mesa 的 `isl_gfx12.c` 要求多采样使用 Tile64，颜色样本按 ARRAY 排列。实测 ISL 拒绝 Tile4。标准 4x 采样位置配合 mask 0xf 和 DXMultisampleRasterizationEnable。实测打开 ForceMultisampling 会使全部 160 个部分覆盖像素退化成黑白两值，因此保持该位关闭。两次提交共用同一个 VM 和多采样面，第二个 [Metal 片元着色器](tests/msaa4x.metal) 通过四次 `texture2d_ms.read` 取平均，直写 256×256 线性 BGRA8 IOSurface。CPU 使用八分之一像素整数边函数，匹配 65536/65536。覆盖率 0%、25%、50%、75%、100% 各有 54192、48、64、48、11184 个像素。
- [CCS0 子组](xe_submit/simdgroup_live.c) 的 [Metal 核函数](tests/simdgroup_ops.metal) 对一组输入执行 `simd_sum`，对另一组执行 `simd_shuffle_xor(...,13)`。整数和与 1/32 通道标记可精确相加。脚本分别选择 BRW cs16 和 cs32，核对实际派发宽度。SIMD16（864 B）和 SIMD32（1616 B）分别逐位匹配 4096/4096，max_err=0。
- [RCS0 Liquid Glass](xe_submit/liquid_glass_live.c) 只读加载系统 QuartzCore 的 `default.metallib`，核对 AIR64 入口 HASH。原版 `glass_background_no_bleed_lph` 和内联 helper 生成 30400 B 片元 ISA。测试顶点着色器提供两组同名 UV。纹理 3、4 分别绑定 RGBA8 底图和 RGBA16Float 距离场，映射到 BTI 1、2。两个内置采样器在单 mip 测试中均使用线性钳制。缓冲 1 使用 AIR 元数据规定的 224 B、16 B 对齐 GlassBackgroundUniforms，缓冲 6 提供 half 类型的 EDR 比例 1。全内区、恒等色矩阵和不透明参数下，三次 BGRA8 输出均与 CPU 通道重排结果逐位匹配 65536/65536。相同输入两次差异为 0，红色由 64 改为 192 后差异为 65536。该门禁验证恒等参数下的最终像素，无法从 UNORM 回读判定每个中间浮点值，也不覆盖系统合成器的动态折射或屏幕效果。

本机快速回归 17/17，仓库单测 7/7。严格编译无警告，otool、nm 和运行时映像审计通过。首次预跑 ISA 缓存磁盘读取 0.161487 ms 超过 0.1 ms 门槛，完整回归时为 0.037619 ms，门槛未改。回归前后 stall 0、hang 1、missed_irq 0、dispatch_faults 0x22，四项增量均为 0，fallback 保持 907。粘滞位无法识别同位重复置位。仅运行快速 MPS 用例。

## Stage 1.2q · 函数常量、四层数组和间接执行

从仓库根目录运行。首次执行先核对本次启动的故障位，默认要求零。只有确认历史基线仍为 `0x22` 时才设置 `NM_EXPECT_DISPATCH_FAULTS=0x22`。

```sh
./hacktion counters
native-metal/scripts/build_stage1_fc_array_indirect.sh --offline
native-metal/scripts/build_stage1_fc_array_indirect.sh
native-metal/scripts/regress_stage1_fast.sh
```

### 编译期特化

`nm_air_module_t.specialization` 借用按 Metal index 严格递增的 `nm_func_const_t` 表，按分量填写原始位。空表和 NULL 含义不同。空表表示未提供任何值，NULL 保留现有离线语料路径。缺失必需值、重复索引、非法布尔值及类型不匹配会失败。可选常量的存在性由 `air.is_function_constant_defined` 单独决定，显式 false 仍然算已定义。

解码 `air.function_constants`，以初始化对象的 SSA ID 定位常量。编译器内联单基本块的 AIR 静态初始化函数，把写入派生全局变量的结果保留在 SSA 中，再由 NIR 折叠常量、删除死分支和无用指令。多基本块初始化函数尚不支持。计算缓存入口 `nm_isa_get_specialized` 使用 ABI 3，对是否特化、条目数量、索引、类型和有效分量逐项散列，不读取结构体填充字节。

| 7D55 CCS0 实测 | ISA 字节 | SHA-256 | FP32 逐位匹配 |
|---|---:|---|---:|
| false、2.0、未定义 bias、mask 341 | 272 | `ffca9c5a67d3adffdc53721e0981c5f4470e3a19a0bf596046f27e2a5908bfef` | 65536/65536 |
| true、0.5、bias −7、mask 341 | 304 | `7fb7ec0d685f11247914dcf556c12c13470bd5dcaec25450e1445dc7a9498c01` | 65536/65536 |

仅把第一组的 mask 改成 13 会重新编译，得到完全相同的 ISA，证明未选分支的值已经消除。再次请求原值命中内存缓存，关闭并重新打开后第二组命中磁盘缓存。

25G342 定向离线门禁读取 SkyLight、QuartzCore、CoreImage 和七个 MPS 库的直接 AIR。2,136 个含初始化符号的模块共 8,662 项常量，逐项核对元数据索引、类型和 NIR 立即数位模式。该项跳过函数体。另对 MPSCore 的 `reduce_add_int8_int32` 做完整 AIR → NIR → BRW 编译，index 127 分别设为 0 和 1024，派生谓词产生 9,568 和 9,312 字节的不同 ISA。没有将 2,136 个模块全量编译或提交到 GPU。

### CCS0 写入与 RCS0 采样

ISL 在同一 VM 的 GEM 中创建四层 128×128 BGRA8 线性纹理，pitch 512 B，共 262144 B。CCS0 每组 32 线程，4×128×4 组写入各层。检查 2 秒 user fence 和 PostSync 后切换到 RCS0，仅替换命令、程序和状态页，保留纹理。RCS0 以最近邻采样四个象限，输出 256×256 BGRA8 IOSurface。两次提交都检查计数器和独立的完成值。

| 实测路径 | RCS0 片元特化 | BGRA8 精确匹配 |
|---|---|---:|
| 直接 dispatch 和 draw | 原通道，倍率 1，624 B | 65536/65536 |
| 间接 dispatch 和 draw | 红蓝互换，倍率 0.5，640 B | 65536/65536 |

间接参数由 CPU 预填到 GPU 可读的 GEM，命令内直接尺寸和顶点数为零。按 Mesa f01e9b0 的 gen125_pack.h、genX_cmd_compute.c、genX_cmd_draw.c 和 common/mi_builder.h 核对。MI_LOAD_REGISTER_MEM 对 0x2000 至 0x3fff 的寄存器减去 0x2000 并设置 AddCSMMIOStartOffset。CCS0 依次加载 GPGPU_DISPATCHDIMX/Y/Z，RCS0 加载顶点数、实例数、起始顶点、起始实例和基顶点，分别启用 COMPUTE_WALKER 与 3DPRIMITIVE 的 IndirectParameterEnable。

本机快速回归 18/18，引用与资产单测 7/7。补完 MPSCore 派生谓词、非法表和 AIR 类型检查后，单独重跑本节一键脚本通过。严格编译、otool、nm 和加载映像审计均通过。全程 stall 0、hang 1、missed_irq 0、dispatch_faults 0x22，四项增量为零，fallback 保持 907。粘滞位无法识别同位重复置位。

## Stage 1.2r · 体积纹理、立方体贴图、Argument Buffer 和 QuartzCore SDF

在仓库根目录运行。单项脚本支持 `--offline`。真机模式默认要求故障位为零。仅当已核实本次启动的历史值为 `0x22` 时，才设置 `export NM_EXPECT_DISPATCH_FAULTS=0x22`。计数器采集通过受限 PATH 运行，跳过提权探针。

```sh
python3 native-metal/tests/check_counters.py --sample
./native-metal/scripts/build_stage1_3d_cube_argbuf.sh
./native-metal/scripts/regress_stage1_fast.sh
python3 -m unittest matebook14-native/tests/test_references.py matebook14-native/tests/test_asset_hygiene.py
```

2026-12-27，25G342、8086:7D55 rev 08，独立进程离屏实测。下表时间为一次回归中从 EXEC 到 user fence 的主机耗时，包含提交和等待。每次等待上限 2 秒。

| 路径 | SIMD16 ISA 字节 | 校验 | 耗时 |
|---|---:|---|---|
| 64×64×8 BGRA8 3D | CS 560，FS 960 | 65536/65536 | CCS0 3471 µs，RCS0 787 µs |
| 64×64×6 BGRA8 Cube | CS 560，FS 3728 | 65536/65536 | CCS0 2253 µs，RCS0 1367 µs |
| Args，FP32 乘 −1.5 | CS 848 | 4096/4096，最大误差 0 | CCS0 提交 20 µs，等待 142 µs |
| QuartzCore `glass_background_sdf_lph` | VS 304，FS 64912 | 三次各 65536/65536 | RCS0 1352、606、1245 µs |

[Metal 样例](tests/volume.metal)由 Xcode 生成真实 metallib。CCS0 用 typed image store 写入 XY 渐变和分层蓝色值，RCS0 直接读取同一 VM 的原纹理。256×256 BGRA8 IOSurface 上半部做最近邻采样，下半部做整数 texel fetch。两条路径均覆盖全部切片和六个面，Cube 的最后两格重复 ±X。CPU 只计算期望像素。ISL 线性行距 256 B。3D backing 的 array_len 为 1，视图的 array_len 必须为 8，才能让 RenderTargetViewExtent 覆盖全部深度。Cube 方向采样使用 CUBE 视图，整数读写使用同一分配的二维数组视图。此处限定 float、单 mip、纹理槽 0，Cube 整数读取预留 BTI 2。

AIR64 的 `air.indirect_buffer` 记录为 24 B、8 B 对齐。解码器核对四个 `air.indirect_argument` 的 id、偏移、大小和指针类别。src、dst、count、scale 分别位于 0、8、16、20 B。COMPUTE_WALKER 只内联 buffer(0) 的地址，其余槽为零。既有 GEP 和 NIR global load/store 路径从结构中取出 0x102000000 和 0x203000000，两个地址高 32 位不同。该门禁只验证平坦结构的设备指针和标量，未验证资源数组或通用 MTLArgumentEncoder。

对系统直接 AIR64 切片按 `air.indirect_buffer` 字符串筛选后解码。MPSRayIntersector 66 个入口中确认 14 个，MPSNDArray 366 个入口中命中 2 个，确认 1 个，另一个 `onesweep_scatter` 函数体解码失败。SkyLight 31 个、QuartzCore 180 个、CoreImage 60 个入口均未命中。未提交这些 MPS 内核。

[QuartzCore 测试](xe_submit/liquid_glass_live.c)核对系统原版片元入口 HASH 并编译其四个 helper，保留 AIR 字节码。测试顶点程序提供 sdf_uv 和 src_uv。纹理 3 映射到 BTI 1。缓冲 1 的 272 B 由 48 B SDF 参数和 224 B 玻璃参数组成，缓冲 6 的 EDR 比例为 1。矩形模式半宽高均为 2，全图在内部，恒等色矩阵、无位移。CPU 用源图通道重排逐像素核对。相同输入两次差异为 0，红通道从 64 改为 192 后 65536 个像素全部按预期变化。未覆盖边缘抗锯齿、动态折射或 WindowServer 集成。

本次快速回归 19/19，引用与资产单测 7/7。严格编译、动态依赖、链接符号和加载映像审计通过。156 次计数器检查均通过，前后 stall 0、hang 1、missed_irq 0、dispatch_faults 0x22，四项增量均为零。粘滞位不能区分同一位重复置位。平台源码许可检查返回 MIT。

## Stage 1.2s · 管线二进制归档、CoreImage 双分派与 MPS 解码

在仓库根目录运行。先核对本次启动的故障位，默认要求零。本次已确认历史值为 `0x22`，仅在同样的基线下设置 `export NM_EXPECT_DISPATCH_FAULTS=0x22`。

```sh
python3 native-metal/tests/check_counters.py --sample
bash native-metal/scripts/build_stage1_archive_ci_chain.sh
bash native-metal/scripts/regress_stage1_fast.sh
NM_MPS_LOG=/tmp/mps-after.log NM_MPS_BASELINE=/tmp/mps-before.log bash native-metal/scripts/build_stage1_mps.sh
NM_MPS_RETRY=,2115,2117, bash native-metal/scripts/build_stage1_mps.sh
```

没有历史日志时省略 `NM_MPS_BASELINE`。复测用七库去重后的 CS 序号，从 1 开始，逗号包围，避免同名内核混淆。七库全扫独立于快速回归。

### 固定布局的 MTLBinaryArchive 原型

[归档层](compiler/binary_archive.c)使用私有小端格式。头部记录魔数、版本、PCI 8086:7D55、gfx 12.70 和 ISA ABI。按 SHA-256 键排序，键覆盖整份 metallib、入口名、管线类型、固定布局选项与按索引排列的 Function Constant 类型及有效分量。每条摘要覆盖版本、设备、键、长度、打包后的 Gen125 命令和绑定状态、CS 或 VS+FS 代码。临时文件写完后原子替换。仅加载本用户私有目录内可信构建产生的归档，摘要仅用于检错。这里没有实现系统 Objective-C 协议、苹果磁盘格式互通或任意地址重定位。

[真机测试](xe_submit/archive_live.c)分为两个进程。创建器从 Xcode 生成的同一份 metallib 编译三条管线。加载器使用原文件算键，既不解析 AIR 也不链接 NIR 或 BRW。对相同输入的独立进程单次测量，冷编译连同绑定生成 10.423 ms，文件读取、校验及恢复 0.503 ms。均不计 Xcode 构建、公共键计算和 GPU 提交，未清空系统文件缓存。

| 8086:7D55 rev 08 | ISA 字节 | 逐项精确匹配 |
|---|---:|---|
| CCS0 vec_add | 512 | 4096/4096，剩余 61440 项保护值不变 |
| RCS0 tri_vs + tri_fs | 224 + 336 | 4096 个三角形内部像素及 61440 个外部像素全部匹配 |
| CCS0 specialize | 304 | 65536/65536，掩码 341、缩放 0.5、偏移 −7 |

[归档单测](tests/test_binary_archive.c)验证乱序输入生成相同文件、特化键分离、重复键拒绝及原文件保留。逐字节篡改、逐位置截断和尾随数据共 585 例均拒绝。Apple ASan 不提供 LeakSanitizer，本机另以 leaks --atExit 检测同一单测，泄漏 0 B。

### CoreImage 原版双分派

[CoreImage 测试](xe_submit/coreimage_live.c)核对 25G342 系统 default.metallib 两段 AIR 的 SHA-256。第一条 CCS0 命令运行 convert_rgb8_to_rgba8_buffer（2432 B），第二条运行 convert_rgb8_to_rgba8_texture（4192 B）。两次使用相同队列、VM 和 1024 B 行距的中间 UMA 缓冲区。第一条 fence 完成后只更新命令、代码及状态页。第二级将每行前 756 B 的 RGBA 字节流按 RGB 三字节重新分组，故 alpha 也进入后续颜色通道。这是跨内核数据依赖实验，未模拟高层滤镜语义。CPU 从原始坐标独立计算通道及保护区。BGRA8 IOSurface 有效区 63756/63756，保护区 1780/1780，位差为零。单次 EXEC 到 fence 分别为 827 和 887 µs，包含主机提交和等待，每次上限 2 秒。

### MPS 七库离线验证

基线 72a81da。前五类非超时首错中，339 个通用解码错误对应多翻译单元静态构造函数，11 个 record 8 和 8 个 record 6 涉及单元素向量，10 个为全局弱比较交换，7 个为私有到全局的 memcpy。前四类在首轮复扫中均不再作为首错出现。额外修复了 5 个 device fence。新增解码路径保留每个构造函数，显式特化在构造顺序不明时仍拒绝多构造函数。弱比较交换仅支持设备作用域 relaxed i32 和私有 expected 指针，按 Xcode 生成的 AIR 返回旧值并更新 expected。ISA 缓存 ABI 提升至 4。

| 3378 个 CS，单次扫描 | AIR | 非超时失败 | 超时 | ISA | 扫描耗时 |
|---|---:|---:|---:|---:|---:|
| 72a81da，8 进程 | 3003 | 461 | 349 | 2568 | 152.41 s |
| 修复后，10 进程 | 3360 | 254 | 431 | 2693 | 150.78 s |
| 与快速回归并行复核，10 进程 | 3358 | 252 | 451 | 2675 | 157.93 s |

全扫每条解码和编译各限 2 秒。前两轮耗时按新日志创建到最后写入计算，首轮修复后含构建和校验为 155.42 秒。三轮库导出均为 4445/4445。首轮新增 137 个 ISA，其中 135 个原为非超时错误。先前通过的 12 个入口转为超时，按原序号串行复测 12/12。并行复核包含 2 个解码超时。数字未合并复测结果，不同并发度会影响墙钟超时。剩余首错集中在内联预算、协作张量尺寸、ALLOCA、PHI、AGX edgecheck。

OneSweep 采用离线 u8 步长回调、组合的设备与线程组内存屏障。轮询循环中的 AGX yield(0) 只在该离线模式下用设备内存屏障保持访问顺序，未验证调度让出或工作组间前进性。未向 GPU 提交 OneSweep。全扫后根据采样将包含 yield 声明的离线模块改用 BRW LICM，覆盖 helper 中的调用。单独复测预算为解码 2 秒、编译 18 秒。

最终独立复测 onesweep_scatter 用时 14.470 秒（含进程启动及七库遍历），ISA 722352 B。并发负载下也观察到 18 秒超时。两轮中原先通过后超时的入口去重后共 30 个，与 onesweep_histogram（106176 B）串行复测，按序号和名称核对 31/31。未发现原通过项回退，进程表确认扫描无残留。LICM 调整后做了定向复测，表中全扫数字保留原始记录。

快速回归 20/20，引用与资产单测 7/7。归档创建器在两个冷进程产生逐字节相同的文件。严格编译、依赖和符号审计通过。快速回归的 170 次计数器检查及整个任务首尾比较均通过。stall 0、hang 1、missed_irq 0、dispatch_faults 0x22，四项增量均为 0，粘滞位无法识别同一位重复置位。全部为本机独立进程及离线结果，未做白果对照。

## Stage 1.2t · 双平面视频采样、LU 列缩放与 MPS 第二轮

在仓库根目录运行。计数器默认要求 dispatch_faults 为零。本机已确认本次启动的历史值为 0x22，只有基线相同时才设置下面的环境变量。

```sh
python3 native-metal/tests/check_counters.py --sample
export NM_EXPECT_DISPATCH_FAULTS=0x22
bash native-metal/scripts/build_stage1_yuv_mps.sh
bash native-metal/scripts/regress_stage1_fast.sh
```

### 256 × 256 双平面 IOSurface → RCS0

[输入与 CPU 参考](xe_submit/yuv_live.c)用 IOSurfaceCreate 分配 420v 和 x420。两个平面共享一次 MAP_USERPTR，UV 起点前留出 4096 B，填充区写入 0xcd。逐平面核对实际地址、行距、尺寸和元素宽度后，ISL 以两个独立纹理视图绑定同一分配。[片元程序](tests/yuv.metal)由 xcrun metal 编译，两个版本均为 976 B Xe ISA。按像素中心最近邻采样，NV12 使用 R8/RG8 UNORM 和 BT.709，P010 使用 R16/RG16 UNORM 和 BT.2020 非恒定亮度矩阵，10 位码值存于高 10 位。两者都按视频范围处理。

输出直接写入另一个 IOSurface。BGRA8 使用线性布局，RGB10A2 使用不透明 IOSurface 存储与 Tile4 硬件布局。CPU 从坐标重新生成码值，使用双精度 Kr/Kb 公式计算参考值，独立寻址 Tile4。RGB 每通道最多允许 1 个目标码值，alpha 必须精确全满。25G342、8086:7D55 单次结果如下。

| 输入 | Y/UV 行距 B | UV 偏移 B | 输出 | 完全相同像素 | 容差内像素 | 最大误差 | EXEC 至 fence |
|---|---:|---:|---|---:|---:|---:|---:|
| NV12 | 320/384 | 86016 | BGRA8 | 65159 | 65536 | 1 | 747 µs |
| NV12 | 320/384 | 86016 | RGB10A2 Tile4 | 64179 | 65536 | 1 | 468 µs |
| P010 | 576/640 | 151552 | BGRA8 | 65153 | 65536 | 1 | 969 µs |
| P010 | 576/640 | 151552 | RGB10A2 Tile4 | 64073 | 65536 | 1 | 774 µs |

另做 CPU 负对照，将 P010 码值低两位截断后再计算 RGB10A2，46258 个像素与完整参考相差超过 2 个码值，最大差 10。该图案能检出直接截断到 8 位的路径。

零拷贝范围为 CPU 生成视频图案之后到 RCS0 写出为止，无中间纹理上传或 CPU 重排。没有接入解码器、跨进程共享、WindowServer、面板扫描输出、HDR 传递函数或 120 Hz 帧节奏验证。

### 原版 MPSMatrix 计算

[CCS0 测试](xe_submit/compute_live.h)校验系统 MPSMatrix.framework 的 MPSMatrixLUColumnScale AIR SHA-256，原样解码并生成 SIMD16 ISA 768 B。矩阵共 2031 行，行距 8 B，主元 −4，列元素取正负可精确表示的二进制小数。4096 个线程执行带边界判断的原位除法。CPU 逐位核对 2030 个缩放值、主元和 2065 个行间及尾部保护值，4096/4096，max_err=0。单次提交 34 µs，等待 84 µs，合计 118 µs，包含主机开销。没有验证完整 LU 分解或系统 MPS API 调度。

### MPS 离线覆盖

沿用 1.2s 的七库和序号。完整扫描用独立进程组，179 秒截止，10 个工作进程，单入口解码与编译各限 2 秒。独立串行复测仍为解码 2 秒、编译 18 秒。下例中的 before.log 指 1.2s 原始日志。复测时使用比较输出中的 NM_MPS_RETRY 序号列表。

```sh
NM_MPS_BASELINE=/tmp/before.log NM_MPS_LOG=/tmp/after.log bash native-metal/scripts/build_stage1_mps.sh | tee /tmp/mps-summary.log
retry=$(sed -n 's/^NM_MPS_RETRY=//p' /tmp/mps-summary.log)
if [ -n "$retry" ]; then
    NM_MPS_RETRY="$retry" bash native-metal/scripts/build_stage1_mps.sh > /tmp/retry.log
    python3 native-metal/tests/check_mps.py /tmp/after.log /tmp/before.log /tmp/retry.log
fi
```

基线首错前五类为内联深度或指令预算 31、协作张量尺寸 30、ALLOCA 29、PHI 14、AGX edgecheck 11。扩展 extractvalue 前向引用解码，放宽函数体和基本块数量上限。仅启用离线 strided_callbacks 的 CS 将内联预算提高至 20 万条，深度仍限 16。补齐有界非易失 memcpy、整数原子 OR、前导零计数、布尔向量转换、子组操作和部分纹理变体。ISA 缓存及二进制归档 ABI 升至 5。内联后会暴露更深层的 AGX 操作，首错消失不保证编译成功。保留协作张量、超大私有分配、宽向量 PHI 和 AGX 专用指令的失败检查。

| 单次扫描，3378 个 CS | AIR | 非超时失败 | 超时 | ISA | 扫描耗时 |
|---|---:|---:|---:|---:|---:|
| 1.2s 留存完整日志 | 3360 | 254 | 431 | 2693 | 150.78 s |
| 1.2t 首轮 | 3365 | 220 | 437 | 2721 | 152.20 s |
| 1.2t 最终，与快速回归并行 | 3365 | 205 | 446 | 2727 | 160.24 s |

最终库导出 4445/4445。全扫 444 个编译超时、2 个解码超时。基线通过的 2693 项中 2687 项直接通过，另外 6 项超时后按序号与名称串行复验 6/6，未发现原通过项回退。40 个新增 ISA 含 13 个旧超时和 27 个旧非超时失败。原 254 项另有 22 项转为超时，205 项仍失败。复测不并入全扫。剩余首错前五类为协作张量尺寸 30、ALLOCA 29、AGX edgecheck 26、PHI 14、AGX wide.edgecheck 13。抽查 mps_gather_qvm_n_float，edgecheck 返回的 i16 直接参与带掩码的全局读取。mps_gather_qmm_rhs_t_float_16 的张量大小调用还含运行时参数。未将这些操作替换为常量或无掩码读取。离线 ISA 统计不代表数值验收。

对 22 个原非超时失败转超时项另做复测。串行批次触及 179 秒上限后改为独立进程逐条留存结果，最多并行 5 项。7 项生成 ISA，13 项仍在编译 18 秒时超时，scan_max 与 scan_min 解码成功后分别停在 air.max.s.i64 与 air.min.s.i64。合计有 34/254 项在全扫或复测中生成过 ISA。

快速回归 21/21，引用与资产单测 7/7。C 和 Metal 使用 -Wall -Wextra -Werror，动态依赖、符号与运行时映像审计通过。真机提交 fence 上限 2 秒。184 次计数器核查均为 stall 0、hang 1、missed_irq 0、dispatch_faults 0x22，四项增量为零。粘滞位无法识别同位重复置位。

## Stage 1.2u · 2880 × 1920 离屏帧预算与系统 LU 更新

在仓库根目录运行。先核对本次启动的故障计数。本轮历史值为 dispatch_faults=0x22、hang=1、stall=0、missed_irq=0。仅当历史值确认为 0x22 时使用下例，默认仍要求 dispatch_faults=0。

```sh
python3 native-metal/tests/check_counters.py --sample
export NM_EXPECT_DISPATCH_FAULTS=0x22
bash native-metal/scripts/build_stage1_oled_2880x1920.sh
bash native-metal/scripts/regress_stage1_fast.sh
```

### RCS0 实测

25G342，8086:7D55。用 IOSurfaceCreate 分配 2880 × 1920、行距 11520 B 的不透明存储，ISL 将目标绑定为 R10G10B10A2_UNORM Tile4，大小 22118400 B。两个线性 RGB10A2 输入分别为全屏不透明背景和 alpha 交替为 1/3、2/3 的全屏前景。两次采样与合成在同一片元程序（640 B）完成。每帧一个全屏 draw、一个 batch、一次 EXEC、一个独立递增的用户 fence，等待上限 2 秒。重复使用同一组驻留表面，连续提交 60 帧，末帧以 CPU 整数加权、独立 Tile4 寻址逐像素核验，**5529600/5529600 精确相等**。

[计时实现](xe_submit/oled_frames.h)从 GT 查询得到 19.2 MHz。两条 PIPE_CONTROL WriteTimestamp 包围状态设置、绘制和目标缓存刷新，按时间戳差计算 GPU 区间。每帧另记主机 EXEC 到 fence 的耗时。分位数用升序第 30 和 57 个样本。计数器采样和 CPU 比对在循环外。以下均为本机单轮观测，超预算按 1000/120 ms 统计。

| 测试时负载 | 合成 GPU p50 ms | p95 ms | 最大 ms | 超预算 | P010 单帧 GPU ms |
|---|---:|---:|---:|---:|---:|
| 最终独立运行 | 3.410 | 3.629 | 3.744 | 0/60 | 2.407 |
| 快速回归，无七库全扫 | 1.307 | 1.405 | 1.448 | 0/60 | 1.003 |
| 七库全扫并发 | 7.556 | 8.568 | 8.616 | 18/60 | 9.826 |

快速回归无全扫时合成主机耗时 p50/p95/max 为 1.359/2.281/3.414 ms，P010 为 1.781 ms。并发轮出现超预算，尚未隔离频率、其他进程与内存争用的影响。以上只覆盖驻留输入到离屏写回，未经过 WindowServer、直翻、VBL 或 OLED 面板扫描，不能据此签收桌面 120 Hz。

[缩放测试](xe_submit/yuv_live.c)分配 1920 × 1080 x420 双平面 IOSurface，Y/UV 行距为 3904/3968 B，UV 偏移 4222976 B。用覆盖视频范围的连续三角坡度验证低位和插值，避免输入突变放大采样器有限的小数精度。硬件按像素中心分别双线性采样 R16 与 RG16，边界 clamp，按 BT.2020 非恒定亮度转换，直接拉伸至 3:2。片元 ISA 976 B。双精度 CPU 参考独立插值并从 Kr/Kb 计算 RGB，**5331764 个像素完全相等，5529600/5529600 在 1 LSB 内**，alpha 精确。另做 CPU 最近邻负对照，4807441 个像素与双线性参考相差超过 2 LSB。该误差界限只适用于所测图案，未测解码和任意高对比度素材。

追加压测时曾出现 GPU 区间比主机区间长 38 µs 的样本。主机换用 CLOCK_UPTIME_RAW 后仍观察到一次相差 178 µs，原因未确定。最终版本检查 GPU 时间戳顺序、非零、单帧上限及 fence，分别报告主机短于 GPU 的帧数和整段跨度，不按主机单帧时间剔除样本。最终独立运行的 60 帧首尾 GPU 跨度 256.306 ms，主机跨度 256.458 ms，包含提交间隔。再连续运行 5 组各 60 帧，末帧均精确通过。以上 6 组均未出现主机区间偏短，最大 GPU 区间 4.077 ms。

### CCS0 原版系统入口

[计算测试](xe_submit/compute_live.h)校验 MPSMatrix.framework 原版 MPSMatrixLUUpdate 的完整 AIR SHA-256，直接编译得到 SIMD16 ISA 1808 B。503 行、5 列、行距 32 B，主元偏移 12 B 以对齐后续 float4。对每个非首行执行一次秩一更新，CPU 按元素扣除首列与首行的乘积。2008 个更新值和 2088 个未改动值逐位匹配，4096/4096，最大误差 0。最终独立运行提交 8 µs、等待 90 µs，合计 98 µs，含主机开销。只覆盖该核的四列向量路径，未验证整个分解或 MPS 框架调度。

### 七库首错分类

[比较脚本](tests/check_mps.py)沿用 1.2t 的入口顺序与超时规则。A 统计通用降级、解码、链接和资源上限等缺口，含可分解的 SIMD 矩阵运算。B 统计明确的 AGX intrinsic、cooperative_tensor 和 Apple imageblock 访问。每项只按当前首错归类，后续仍可能遇到另一类限制。超时、成功单列。复测只用于追踪具体入口，独立于全扫统计。

扩展 8/16 分量 PHI、私有 64 位向量读写、整型纹理、子组投票与重排、定长非易失 memset、窄整数 min/max、漏斗移位和浮点数学降级。ISA 缓存及二进制归档 ABI 升至 6。29 个超限 ALLOCA 分别申请每线程 32 KiB × 1、64 KiB × 24、128 KiB × 1、256 KiB × 3。保留 16 KiB 限制，输出实际申请量。未把超限对象映射为虚假全局指针，也未跳过 AGX 掩码语义。

| 3378 个 CS | 通用 A | 专有 B | 非超时合计 | 超时 | ISA | 全扫耗时 |
|---|---:|---:|---:|---:|---:|---:|
| 1.2t 留存日志 | 113 | 92 | 205 | 446 | 2727 | 160.24 s |
| 1.2u 与快速回归并行 | 87 | 94 | 181 | 480 | 2717 | 158.99 s |

原 A 的 113 项中，87 项仍属 A，14 项生成 ISA，10 项转为超时，2 项消除 PHI 首错后暴露 llvm.agx3.load.with.emask.global.v1i16。原 B 的 92 项仍属 B。本次 AIR 3365/3378，导出 4445/4445，编译超时 478，解码超时 2。全扫新增 24 个 ISA，其中 10 个来自原超时。原通过项 2693 个直接通过，另 34 个超时后按序号和名称串行复验 34/34，未发现原通过入口回退。全扫 ISA 净减少 10，复验不计入全扫。新增 ISA 仅代表离线编译覆盖，未经逐核数值验证。

使用 1.2t 段落的命令，将 NM_MPS_BASELINE 设为对应的 1.2t 完整日志。扫描器在独立进程组内执行，全扫截止 179 秒，单项解码和编译各 2 秒。串行复验解码 2 秒、编译 18 秒。检查脚本要求 LU 更新、窄整数漏斗移位、quad shuffle、设备 memset 等代表入口实际产出 ISA。

对原 A 中转为超时的 10 项另做串行复验，3 个 I4 宽向量 PHI、2 个多轴 min/max、NDArrayCostVolume 及 MPSCNNPoolingGradient_inStateTex_batch 共 7 项生成 ISA。ndArrayPooling_tgMem、ndArrayPooling_tgMem_tmpOutput 和 raytraceKernel 在 18 秒编译上限内仍未完成。合计原 205 项中有 21 项在全扫或复验中生成 ISA。未清零的缺口包括私有分配、聚合 PHI、SIMD 矩阵、入口元数据、可见函数链接和局部原子访问等。

本轮快速回归 22/22 组通过，引用与资产卫生单测 7/7。调整计时诊断后另跑完整 OLED 脚本和上述 5 组压测。快速回归及最终独立验收的 stall、hang、missed_irq、dispatch_faults 增量均为 0。

## Phase B2-Prep · 反射驱动的 CCS0 与 RCS0

从仓库根目录运行 `./native-metal/scripts/build_stage1_generic_v2.sh`，包含原 generic_encoder 用例。加
`--offline` 只做构建、依赖审计、ASan + UBSan 和 leaks 检查。默认模式还会检查
PCI 身份，使用现有 IntelXe UserClient 和私有 VM 提交，每次 fence 超时 2 秒。
脚本在编译编码器之后随机改名本地 Metal 入口，再用 Xcode 生成 metallib。
系统库取自本机 SkyLight 和 QuartzCore 的直接 AIR64 切片。只有测试调用方按名字选择函数和准备参考数据。

### 调用契约

[generic_encoder.h](xe_submit/generic_encoder.h) 提供库序号和已解码模块两种链接方式。
`nm_link_library` 接受库字节和函数序号，fragment 序号为 `SIZE_MAX` 表示计算。
`nm_link` 接受已解码模块，函数常量通过模块的 `specialization` 传入。
`nm_link_at` 用指定 VM 基址编译指针表，另两个入口沿用原型 BASE。顶点流的 buffer、offset、stride、浮点分量数以及深度和模板开关由管线创建者传入。
链接时借用输入，成功后由 `nm_pipeline_free` 释放程序。编译与编码都不查入口白名单或库哈希。

[反射结构](compiler/reflection.h) 按 AIR stage 保存独立资源表。每阶段支持 31 个缓冲、
16 个纹理和 16 个显式采样器。缓冲使用 64 位地址表，VS 和 FS 可在同一索引绑定不同对象。
AIR 提供访问方式、对齐、常量大小或设备指针元素大小。CS 的 BTI 0 保留，纹理 N 使用 1+N。
图形阶段各有独立的表，FS 从 BTI 0 开始放颜色附件，纹理使用颜色附件数加 N。
采样器索引保持不变。反射也记录工作组上限、实际 local size、SIMD、SLM、插值、
early fragment tests 和 BRW 的 kill 标志。

`nm_encode` 只生成命令。调用者提供零初始化的绑定描述、可写 arena 和已链接的管线。
绑定中的 `vm` 必填。用 `nm_va_init` 设置页对齐基址和长度，前 `0x6000` 字节保留给
命令、ISA、状态、fence 和指针表。`nm_va_alloc` 按至少 4 KiB 的二次幂对齐分配区间，
在已分配区间之间寻找首个可用空隙。调用者负责 GEM / IOSurface 映射和同步，最后一次
fence 完成后按原区间 `nm_va_free`，最后用 `nm_va_destroy` 释放分配表。
实测夹具将 GEM 数据和各 IOSurface 分开登记。离线另测基址 4 GiB、四张
2880×1920 BGRA8、D32 和 S8，包含重叠附件、释放后绑定、耗尽与空隙复用负例。
仅在返回 `NM_OK` 且批长度非零时提交。
编码器检查声明范围、对齐、ISL 布局、顶点读取范围和必选绑定。
设备指针的元素大小无法证明任意动态下标安全，调用者仍须保证资源实际驻留、数组长度和着色器访问范围。

### 7D55 / 25G342 实测

| 测试 | 回读结果 |
|---|---|
| CCS0，buffer 2、7、13 和 8 字节常量结构 30 | 4096/4096，最大误差 0，其余 61440 个哨兵不变 |
| CCS0，纹理 3、7 融合到纹理 12 | BGRA8 IOSurface 65536/65536 |
| RCS0，两路顶点、VS/FS 各一份 UBO、两张纹理、Alpha 混合和裁剪 | BGRA8 65536/65536 |
| RCS0，先近后远两个三角形、early tests、D32 LESS | BGRA8、Tile4 RGB10A2、Tile4 深度各 65536/65536 |
| RCS0，SkyLight SimpleColor 与 QuartzCore read_surf | 两个系统管线各 65536/65536 |

### B2 Gen2 验证与故障记录

BRW 的活动输入数决定 SBE 读取长度和有效分量，flat 掩码与重心插值模式来自 FS。
PS 按 BRW 实际生成的 SIMD8/16/32 组合选择 KSP、ISA 偏移和 GRF 起始寄存器。
计算按 BRW 共享字节数编码 SLM，限制为 32 KiB。8 KiB 和 32 KiB 都用真实 AIR
编译并离线编码，只有前者做了真机归约。

下表记录开发期间同一轮 7D55 实测。测试只在调用侧按名字选入口，编码器不读取入口名或 SHA。

| 路径 | 逐点读回 |
|---|---|
| RCS0，6 / 8 个活动 varying，smooth + flat，VS 显式 LOD 采样，U16 / U32 直接索引，双实例，D32 LESS + S8 EQUAL | 两组各四张独立 BGRA8 IOSurface 和 D32 均 65536/65536。S8 预填匹配值，未测拒绝分支 |
| CCS0，间接派发，函数常量，8 KiB SLM，64 线程和 barrier | 4096/4096，最大误差 0，61440 个哨兵不变 |
| RCS0，非索引间接绘制，2DArray + 3D + Cube 混合采样 | 65536/65536，Cube 覆盖 ±X 面 |
| SkyLight SimpleColor、QuartzCore read_surf | 各 65536/65536 |

**整轮安全门禁未通过。** 额外的 U32 索引间接双实例试验出现覆盖不全。
后续诊断与快速回归交叠，期间 `dispatch_faults` 从 `0x0` 变成 `0x2`，
stall、hang、missed_irq 均未增加。无法从这些计数单独归因。快速回归在
`archive_ci_chain` 中止，停止后续 GPU 提交。最终代码拒绝索引与间接参数组合，
移除了试验命令，收紧 VM 和绑定检查。最终版本只做了离线验证，尚待干净启动后串行复测。

Gen2 支持单采样、单 mip、连续颜色槽、FP32 顶点格式和连续的 VUE 输入。
每个图形阶段 ISA 上限 4 KiB，计算 8 KiB，工作组 X×1×1。
间接参数需由调用者保证范围，并提供匹配的 `groups` 或 `vertices`，base instance 为零。
索引内容和间接参数在 GPU 内存中，编码器仅验证声明区间。暂不支持 scratch、
同一纹理读写、内嵌采样器、顶点属性与系统 ID 同时输入。未修改系统 Metal 插件，未做白果对照。

### B2 Gen3 通用桌面编码器

从仓库根目录运行 `./native-metal/scripts/build_stage1_generic_v3.sh --offline`。
脚本随机化 Metal 入口名，桌面与 OLED 两个程序都经过依赖审计、ASan/UBSan 和
`leaks --atExit` 离线检查后，真机模式才会提交。默认要求故障位为零。
以下命令仅适用于本次启动已核实的粘滞基线，两个脚本串行运行。

```sh
export NM_EXPECT_DISPATCH_FAULTS=0x20
./native-metal/scripts/build_stage1_generic_v3.sh &&
    ./native-metal/scripts/regress_stage1_fast.sh
```

`nm_image` 的 pitch 以字节为单位，按 ISL 格式位宽、实际分配区间和对齐检查。
`nm_link_msaa4` 创建 4× 颜色管线，附件设 `msaa4=true`，要求 Tile64 和
ARRAY 布局，关闭 ForceMultisampling。第二遍由单采样管线通过
`texture2d_ms<float>` 读取四个样本并求平均。暂未覆盖多采样深度和模板。
NV12 和 P010 各只映射一次 IOSurface，分别用 R8/RG8 和 R16/RG16 UNORM 视图。
两平面使用不同 pitch，逐面核对地址和尺寸，P010 从高十位取码值。

#### Indexed Indirect Draw 仍拒绝

Gen2 的 U32 覆盖缺失和故障位变化没有可归因的单次轨迹。恢复稿把普通间接绘制也换成了
扩展包，并修改了通用 VS 的 vertex ID 计算。这些改动均未迁入。
固定 Mesa `f01e9b0` 的 `gen125_pack.h` 中，普通 `3DPRIMITIVE` 为 7 DWORD，
扩展包为 10 DWORD，DW0 位 10 和 11 分别控制间接参数和扩展参数，DW1 位 8 选择随机索引。
`MI_LOAD_REGISTER_MEM` 为 4 DWORD，DW0 位 19 启用 CS 相对偏移，
DW1 位 2–22 放寄存器偏移，DW2–3 放四字节对齐的地址。
恢复稿的 42 DWORD 比较覆盖索引缓冲、六次加载、一次立即数写入和扩展绘制包。
它不能证明 GPU 中的 firstIndex、indexCount 和有符号 baseVertex 组合落在有效范围内，
也不能证明 SGVS 的 XP0 和 BRW 顶点 ID 在非零偏移时只应用一次偏置。
因此未运行该试验，未将重启归因于它。Gen2 的 U16/U32 负测要求
`NM_UNSUPPORTED` 且输出长度为零。直接索引与非索引间接绘制保留原路径。

#### Gen3 独立脚本实测，2026-12-28，8086:7D55 rev 08，25G342

| RCS0 路径 | 回读 |
|---|---|
| BGRA8Unorm_sRGB 写入再采样，改为线性视图采样作对照 | 各 65,536/65,536，分别为 `ff2040ff` 和 `ff6389ff` |
| RG11B10Float、RGBA16Float、R32Float、RG32Float 写入再采样到 BGRA8 | 各 65,536/65,536 精确匹配 |
| NV12、P010 双平面直采到 BGRA8 | 各 65,536/65,536 在 ±1 内，精确匹配 65,159 和 65,153 |
| MSAA 4× Resolve | 65,536/65,536 精确匹配，25% / 50% / 75% 覆盖各 48 / 64 / 48 像素 |
| 2880×1920 两层 RGB10A2 合成到 Tile4 IOSurface | 连续 60 帧，末帧 5,529,600/5,529,600 精确匹配 |

颜色测试的 shader 无显式 gamma 运算，两个 sRGB 用例只改变采样视图。
首次输入红色 0.5 时回读 127，预期 128，编码值约 187.516 接近舍入边界。
表中改用 (0.125, 0.25, 1)，未放宽逐像素断言。该测试未覆盖整个转换曲线或浮点动态范围。

`nm_va_alloc` 在 4 GiB 以上分配，arena 基址 `0x1000e0000`，输出 `0x100300000`，
两张线性输入 `0x101900000` 和 `0x102f00000`。提交、USERPTR、fence、时间戳和解绑定使用相同地址。
GT 参考时钟 19.2 MHz，GPU p50 / p95 / max 为 3.566094 / 3.768542 / 3.820833 ms，
超过 8.33 ms 的帧数为 0/60。首尾 GPU 跨度 250.124 ms，主机 250.498 ms，
有一次主机单帧读数短于 GPU，统计保留全部样本。每帧检查 fence、PostSync 和时间戳，
复用相同输入和命令，最后读回一次。该预算只含 GPU 合成，未测 WindowServer 呈现和物理扫描输出。

#### 安全门禁未通过

Gen3 独立真机测试前后 stall、hang、missed_irq 和 dispatch_faults 均 Δ=0。
随后串行快速回归通过 22/24 组，在第 23 组 `generic_v2` 的 fixture 7
（`fetch8`，U32 **直接**索引、双实例、8 个 varying、四个 RT、D32/S8）
提交前后检测到 `dispatch_faults=0x20 → 0x22`，其余三项 Δ=0。
该次 EXEC 到 fence 为 428.729 ms，fence 与 PostSync 到达，计数检查先于像素校验失败。
第 24 组未执行。未更换门禁基线，未继续提交。

仓库驱动定义新增位为 `kXeDispatchReset`。事后 `debug.intelxe.stats` 显示本次启动累计
GuC context resets 1、GT resets 0、CAT errors 0、page faults 0。全局计数无法单独证明因果。
用该轮 metallib 离线复建 fixture 7，与 `7d13b5a4` 的 1,966,080 字节 arena
仅偏移 392–395 的 4× 样本位置不同。最终版只在多采样时写这些位置，
单采样 fixture 7 已逐字节相同（SHA-256 `7e2eabfe9078118dcab22fac4e929cdde86aba4d3cac3401f31f7686a6d2e1db`）。
这项隔离没有证明重置原因。上表实测在隔离前取得，最终版仅做离线验证。

### B2 Gen4 通用状态与索引间接绘制（离线）

从仓库根目录执行 `./native-metal/scripts/build_stage1_generic_v4.sh --offline`。
测试随机化两个入口名，编译并检查同一条管线中的 8 路顶点输入和 4 路 BGRA8 输出。
顶点格式覆盖 Float2/3/4、UChar4Normalized、Half2/4、Int4/UInt4。每个 RT 可独立选择
开关、源和目标因子及运算，同一 RT 的 RGB 和 alpha 共用配置。
四个输出分别检查 Repeat + 源 alpha、MirrorRepeat + 加法、自定义边框 + 覆写、
线性深度比较 + MAX。PCF 使用单层 R32Float，中心四个深度值中三个通过 LESS，
预期 0.75。当前比较采样限片元阶段的归一化 2D 坐标、隐式 LOD、无偏移和 bias。

Gen125 硬件字段按固定版本的 genxml 和公开寄存器定义核对。普通 7 DWORD
`3DPRIMITIVE` 无 XP 参数，DW0 的 bit 11 保持零。索引间接绘制的 DW0 为
`0x7b000405`，三角形列表 DW1 为 `0x104`。5 DWORD 索引缓冲后是五次
4 DWORD 的 CS 相对加载，依次写入 `0x434/438/430/43c/440`，参数字节偏移
为 0、4、8、16、12。U16 和 U32 直接绘制各 12/12 DWORD 匹配，间接各
32/32 匹配。测试的 firstIndex 为 1，baseVertex 和 baseInstance 为 0。
索引间接仅开放给硬件顶点属性输入，保留 Gen2 系统 ID 路径的拒绝测试。
编码器检查 VM、字节长度和对齐，调用方必须保证 GPU 参数和索引内容在绑定范围内。

**未通过硬件验收。** 25G342 本次启动的 IntelXe 0.1.8 未在
`debug.intelxe.waitlat_stats` 提供 `dispatch_faults`，快速回归在首组前报
`Incomplete counters`。没有 GPU 提交或像素回读。不得把未提供的位图当作零。
保留每次提交前后四项计数检查和 2 秒 fence 上限。

#### MPS 七库离线复测

按 1.2t 的命令运行两次独立进程组扫描，单项解码与编译各限 2 秒。缓存 ABI 升至 7。

| 25G342 | A | B | 非超时失败 | 超时 | ISA / 3378 | 耗时 |
|---|---:|---:|---:|---:|---:|---:|
| 同机基线 | 87 | 94 | 181 | 413 | 2784 | 142.53 s |
| Gen4 | 74 | 92 | 166 | 438 | 2774 | 148.05 s |

原非超时失败中，10 项在全扫生成 ISA。线程组全局变量的常量 bitcast 保留 SLM
地址，解除 4 个局部原子阻断。修正 ptrtoint 与 inttoptr 方向、跟踪私有数组
常量 GEP 偏移以校验 memset、按显式 imageblock 元素宽度计算共享内存步长，
各新增 2 项。另有 5 项由失败转为超时，未计入新增 ISA。原超时项中 5 项生成 ISA。
原通过项 2759 个直接通过，25 个超时项按序号与名称串行复验 25/25 通过。
两次导出均为 4445/4445。协作张量尺寸 30、超限私有分配 29、AGX edgecheck
26 和 wide.edgecheck 13 仍阻断。以上是编译覆盖，未验证 MPS 数值。

单独复验这 5 个新增超时项，`gatherNDGradient_base` 生成 117888 B ISA，
4 个 `ndArrayFFTRadixCombined` 变体在 18 秒上限内仍未完成，复验返回失败。
双浮点字段 PHI 已不再是它们的首错。复验结果不并入全扫，结束后扫描进程数为 0。

### Phase B2 Gen5 — MPS 边界访存与 SIMD32 矩阵

仅离线编译。缓存和归档使用 ABI 8。按七库原顺序对 3378 个计算入口逐一解码、
验证 NIR 和生成 Xe-LPG ISA。解码和编译各限 2 秒，10 个 worker，全扫进程组
限 179 秒。复验单独串行运行，编译限 18 秒，结果不回填全扫。所有扫描均使用
相同的离线 strided callbacks 契约。

- 在 Gen4 同机重建中，协作张量尺寸 30 项、ALLOCA 29 项、普通 edgecheck 26 项、
  wide.edgecheck 13 项、掩码全局读 9 项、可见函数引用 6 项。按首个阻断统计。
  有些私有分配实际是内含 64 元素向量的矩阵数组。保留分配上限，未将它们
  直接当作每线程 scratch。协作张量对象布局与运行期尺寸仍缺失。
- 处理零下界的 i16 元素掩码。每个有效元素进入独立的全局或 SLM 访存分支，
  屏蔽的读经 PHI 返回零，屏蔽的写不访问内存。对照同一 AIR 中的分支实现。
  显式 imageblock 的 size-valid 控制二维裁剪，与像素宽度无关。
- [矩阵降级](compiler/air_matrix.h)只接受完整的 SIMD32 线程组倍数。每个 lane
  持有两行各四个元素。按 SDPA 的 AIR 寻址核对映射，转置交换 lane 与分量位，
  用子组 shuffle 取数，逐项浮点 FMA 或整数扩宽乘加。支持 FP32、FP16、BF16、
  E5M2、E4M3、E4M3FN 及有符号或无符号 8 位整数。CPU 模型核对 4 种转置的
  1024 个结果。该模型不执行实际 ISA，尚无硬件数值或性能结论。
- 保留嵌套数组、常量 GEP 与 bitcast 的地址关系，解码前向 freeze。扩展
  SIMD 投票、向量 shuffle、漏斗移位、i64 一致性访存、纹理 fence 和浮点原子减。
  复数累加是两次分量原子加，不保证整个复数原子更新。离线回调追加第 5–8
  路输入，已有描述符位置不变。内联后释放局部 SSA 表，离线指令预算 40 万，
  深度上限仍为 16。大型矩阵展开与寄存器分配仍可能超时。

从仓库根目录运行下列命令。新增探针由自写 AIR 汇编生成，无需系统 MPS 资产。
每个探针编译两次，核对已验证 NIR、非空 ISA、程序偏移、SIMD 宽度和逐字节一致性。
矩阵另测拒绝不足一个 SIMD32 子组的输入。

```sh
./native-metal/scripts/build_stage1_mps_lowering.sh
NM_MPS_LOG=/tmp/gen5.log ./native-metal/scripts/build_stage1_mps.sh
python3 -B native-metal/tests/check_mps_gen5.py /tmp/gen5.log
```

[通过项清单](tests/mps_gen5.txt)只存顺序名称摘要和从 1 开始的序号区间。
若检查器输出 NM_MPS_RETRY，把该变量传给扫描脚本并将输出保存为 retry.log，
再把 retry.log 作为检查器第二个路径参数。检查器会拒绝缺项、乱序、名称变化、
未生成 ISA 的复验及编译器信号退出。

#### 25G342 离线对照

原 Gen4 文档的 2784 是 Gen4 之前的通过数，Gen4 当时直接通过 2774 项。
未找到当时按入口保存的日志。重新构建 65a57777 的父提交和本轮修改前的
631e2aa2，按序号与名称比较。两个重建基线的成功入口并集为 2820 项。
不能从历史总数反推出当时的确切名单。

| 七库扫描 | AIR / 3378 | A | B | 非超时失败 | 超时 | ISA | 耗时 |
|---|---:|---:|---:|---:|---:|---:|---:|
| Gen4 前重建 | 3367 | 89 | 94 | 183 | 398 | 2797 | 138.23 s |
| Gen4 重建 | 3367 | 76 | 92 | 168 | 395 | 2815 | 138.13 s |
| Gen5 与离线测试并跑 | 3368 | 65 | 38 | 103 | 465 | 2810 | 152.38 s |
| Gen5 最终复扫 | 3370 | 67 | 38 | 105 | 430 | 2843 | 143.60 s |

每轮七库导出解码 4445/4445。并跑出现两次解码超时，最终复扫全为编译超时。
Gen4 复现的 168 个失败中，9 项直接产出 ISA，54 项转为超时，105 项仍失败。
从新超时中另取 13 项串行复验，6 个 QVM、4 个 lookback 扫描及 1 个 LUT GEMV
生成 ISA。NDArrayQuantizedMatmul 和 ndArrayLUTGEMV_xReduce 在这次复验中
仍超时。复验与 CPU 路由模型均不构成 GPU 数值验收。

Gen4 前重建通过项 2796 项直接通过，1 项复验通过。Gen4 重建通过项 2812 项直接
通过，3 项复验通过。连同开发期间扫描，最终清单记录 2865 项，其中本次直接通过
2843 项、串行复验 22/22。清单不含另选的 13 项延时探针。无编译器信号退出，
进程表检查残留 0。21 个自写 AIR 探针通过严格编译、依赖审计、ASan/UBSan 和
leaks 零泄漏检查。Gen2–4 离线测试通过。QuartzCore 180/180、SkyLight 31/31、
CoreUI 导出 17/17、CoreImage 单目标与动态链接各 360/360。

### Phase B2 Gen6 — MPS 协作张量、私有存储与聚合 PHI

- [协作张量](compiler/air_tensor.h)按 AIR 内建函数的参数解析二维形状、元素类型和参与线程数。
  每个 SIMD32 子组按四列一组分配线程元素。私有描述符保存基址、两个维度和两个元素步长。
  在调用者结束临时数组生命周期前复制描述符。按坐标和范围执行带边界判断的设备或 SLM 读取，
  支持打包右操作数的 shuffle、右转置、FP16/BF16/FP32 输入和 FP32 累加。当前范围为
  16 的整数倍、至多 512 的维度和 32/64/128 线程布局。全扫使用 32 线程编译配置，
  尚未验证多子组调度、实机结果或吞吐。
- [矩阵](compiler/air_matrix.h)在使用 AIR 8×8 矩阵内建函数的模块中，将 64 分量表示
  降为每 lane 的两个有效元素。私有分配和 GEP 使用相同的紧凑步长，保留原始
  shuffle 掩码中第二个源的基数 64。支持对角初始化、带边界的读写和乘加。
  二维异步拷贝当前采用子组内同步搬运，每个 lane 写入独立的 SLM 元素，
  越界源补零，等待事件时执行子组共享内存屏障。没有测量访存与计算重叠。
- [AIR 降级](compiler/air_render.c)保留内联尺寸查询和整数转换后的常量，拒绝无界动态分配。
  单个分配上限 256 KiB。超过 16 KiB 的间接寻址数组交由 NIR scratch 降级，
  实际可编译大小仍受 SIMD 宽度及 BRW 每线程 scratch 限制。固定偏移指针字段跟踪
  原分配，冲突时拒绝。数组与嵌套结构体按已物化的字段分别建立 PHI，延后核对前驱与回边。
  ISA 缓存 ABI 升至 9。
- [自写 AIR 测试](tests/mps_air.py)增加间接 scratch、嵌套 PHI、8×8 矩阵、
  二维拷贝与二维协作乘加。CPU 模型核对 64 个 8×8 输出、四种协作形状的覆盖和
  三种打包右操作数的索引。CPU 检查只验证路由模型，未执行生成的 ISA。

从仓库根目录运行离线门禁。扫描器保持 10 个进程，每项解码和编译各限 2 秒，
整组限 179 秒。检查器若给出 `NM_MPS_RETRY`，将该变量传给同一扫描脚本并重定向
标准输出，再把复验日志作为检查器第二个参数。复验为串行，每项编译限 18 秒。
[Gen6 清单](tests/mps_gen6.txt)保留完整 Gen5 清单。全扫统计不计入复验成功项。

```sh
./native-metal/scripts/build_stage1_mps_lowering.sh
NM_MPS_LOG=/tmp/gen6.log ./native-metal/scripts/build_stage1_mps.sh
python3 -B native-metal/tests/check_mps_gen5.py /tmp/gen6.log
python3 -B native-metal/tests/check_mps_gen6.py /tmp/gen6.log
```

#### 25G342 七库离线结果

| 轮次 | AIR / 3378 | A | B | 非超时失败 | 超时 | 直接 ISA | 耗时 | 残留进程 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Gen5 历史记录 93cbaa06 | 3370 | 67 | 38 | 105 | 430 | 2843 | 143.60 s | 0 |
| Gen5 本机重建 | 3370 | 67 | 38 | 105 | 459 | 2814 | 149.61 s | 0 |
| Gen6 首扫 | 3370 | 21 | 6 | 27 | 509 | 2842 | 158.67 s | 0 |
| Gen6 最终复扫 | 3370 | 21 | 6 | 27 | 517 | 2834 | 162.33 s | 0 |

四轮均解码 4445/4445 个库导出。最终复扫和其他离线任务并跑，517 项均为编译超时，
未出现编译器信号退出。Gen5 清单包含历史直接通过 2843 项及复验 22 项。
最终复扫命中其中 2830 项，按顺序及名称串行复验其余 35/35，零回退。

| 本机重建首错 | 数量 | Gen6 直接 ISA | 转入超时 | 仍有非超时错误 |
|---|---:|---:|---:|---:|
| 协作张量尺寸 | 30 | 2 | 28 | 0 |
| 私有分配 | 29 | 0 | 28 | 1 |
| PHI | 7 | 0 | 7 | 0 |
| 其他 | 39 | 1 | 12 | 26 |

另用仅运行到 NIR 验证的诊断构建抽取这 105 项，97 项解码、78 项通过 NIR 验证。
在正式全扫的 2 秒预算内，只有 3 项新增 ISA，75 项从首错转为超时。
剩余 B 类均为 `llvm.agx2.f32matmad4x4`。A 类包括 8 项 AIR 解码错误、4 项内联限制、
3 项函数指针选择、2 项深层插入、2 项可见函数引用、1 项浮点转换和 1 项加载。

离线自写探针 27 项两次 ISA 逐字节一致，另 1 项确认拒绝无界动态分配。
Gen2、Gen3 桌面与 OLED、Gen4 和 Gen5/6 探针均通过严格编译、依赖审计、
ASan/UBSan 和 leaks 零泄漏检查。SkyLight 31/31，QuartzCore 180/180，
CoreUI 导出 17/17，CoreImage 单目标及动态链接各 360/360，动态可见函数 300/300。

最终清单逐项验证 2879 项，其中全扫直接通过 2834 项、串行复验通过 45 项。
相对 Gen5 清单增加 14 项。原 105 项中，最终有 6 个协作张量、3 个池化和
2 个全连接入口生成 ISA。池化序号 2360 首次复验超时，单独重试通过。
原私有分配簇没有新增已验证 ISA，额外抽测 2244、2320、2343–2346
仍全部超出 18 秒编译预算。尚不能把消除首错视为这些入口已可执行。

### Phase B2 Gen7 — MPS 编译耗时与首错

25G342 离线统计按 3,378 个入口的库顺序和名称校验，另有 4,445 个库导出。
全扫用 10 个隔离子进程，AIR 解码和编译分别限 2 秒，全程限 179 秒。
串行复验仍给编译 18 秒，单独报告成功数。保留 NIR 校验和 BRW 硬件资源检查。
[逐项首错表](tests/mps_gen7_failures.tsv)保留 Gen6 的 27 个入口及本轮去向。
8 项解码错误属于 A 类。重建基线中 2073、2074 首扫解码超时，串行再现内联上限。

| 七库测量 | AIR | A | B | A+B | 超时 | 直接 ISA | 含复验 ISA | 全扫秒数 | 残留 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Gen6 历史 071eaa7f | 3370 | 21 | 6 | 27 | 517 | 2834 | 2879 | 162.33 | 0 |
| Gen6 本机重建 | 3368 | 19 | 6 | 25 | 556 | 2797 | 未全量复验 | 171.39 | 0 |
| Gen7 首扫 | 3378 | 11 | 0 | 11 | 359 | 3008 | 3110 | 118.57 | 0 |
| Gen7 最终复扫 | 3378 | 11 | 0 | 11 | 371 | 2996 | 3110 | 124.53 | 0 |

两次均无编译器信号退出。末轮全扫与部分串行复验并行，直接 ISA 受主机负载影响。
末轮 2,996 项直接通过，另有 114 项经相同序号和名称的串行复验通过，覆盖 92.07%。
首扫完成后，新增探针补出三层 extractvalue 的解码缺口，修正后复扫。
复验沿用已通过入口的日志，补测剩余缺项。新增解码分支仅接受此前会拒绝的记录，
首扫全部入口已解码。清单增加 231 项，未达到非超时失败少于 10、超时少于 250 的目标。

#### 编译策略和实际瓶颈

- AIR 的符号名由根模块持有。辅助函数只借用名称。每个 SSA 值无需预留 512 字节，长名称保留完整内容。
  函数体与可达辅助函数按全局 ID 索引。条件分支允许相对 ID 为零，函数结束后仍检查前向引用。
- 先折叠私有地址、消除死代码和公共子表达式，再决定是否展开间接寻址。超过 32 字节的间接数组
  交给每次调用私有的 scratch。小数组最多展开 8 个字。原先常量偏移也可能被扩成条件树。
- 进入 BRW 时 SSA 分配数超过 1,500 的计算内核保留循环，使用 LICM，寄存器压力阈值为 64。
  首次着色失败后按已溢出寄存器数的四分之一批量溢出，至少一个。硬性子组宽度要求继续生效。
  减少重复寄存器分配和候选 SIMD 编译可能影响执行速度或 scratch 占用，尚未测 GPU 执行时间。
  ISA 缓存 ABI 升至 10。
- 4×4 乘加按 8 个 lane 一组，每 lane 两列，FP16 输入用 FP32 累加后舍入。
  普通 32、64、128 分量向量拆为 vec16，分块处理 PHI、动态索引及私有存取。
  三层聚合插入按修改路径复制。新增半精度纹理数组、i1 字节读取、部分字 memset、
  标量及四分量 FP8 转换、内部 void 函数指针选择、二维张量切片和小累加器布局。
  切片位移以元素记录，使用时按类型换算字节。

以下是独立诊断构建的单项计时。用子进程 `clock()` 记录 CPU 秒，起点为进程开始，
AIR 列包含进入降低前的少量初始化。NIR 列为 `brw_preprocess_nir` 周边，
优化列为 `brw_postprocess_nir_opts`，RA 列累加各 SIMD 候选的 `brw_allocate_registers`。
BRW 其余部分包含针对宽度的二次优化、指令选择、调度和汇编。与全扫墙钟分开看。

| 序号与版本 | AIR | AIR→NIR | NIR | 优化 | BRW 其余 | RA | 总 CPU 秒 |
|---|---:|---:|---:|---:|---:|---:|---:|
| 219 Gen6 | .004 | .025 | .893 | .106 | .683 | .220 | 1.931 |
| 219 Gen7 | .002 | .003 | .020 | .008 | .025 | .023 | .081 |
| 2244 Gen6 | .005 | .044 | 1.277 | .664 | 进入 RA 前 6.653 | 未返回 | 墙钟超时 |
| 2244 Gen7 | .005 | .010 | .047 | .059 | .497 | 1.816 | 2.434 |
| 2343 Gen6 | .005 | .015 | .207 | .240 | 进入 RA 前 1.389 | 未返回 | 墙钟超时 |
| 2343 Gen7 | .004 | .006 | .027 | .064 | .302 | 3.035 | 3.438 |
| 2419 Gen6 | .010 | .071 | .552 | .335 | 1.864 | 2.106 | 4.938 |
| 2419 Gen7 | .007 | .051 | .309 | .189 | 1.888 | 1.552 | 3.996 |

219 的 SSA 分配数从 27,246 降到 5,692，单次 CPU 时间缩短约 23.8 倍。
2419 的降幅较小，约 1.24 倍。2244 和 2343 在 Gen6 均达到 18 秒墙钟上限，
无法据此计算精确 CPU 加速倍数。2343 的 RA 仍占约 88%。这些是单次采样，未取多轮中位数。

#### 验证与边界

```sh
bash native-metal/scripts/build_stage1_mps_lowering.sh
NM_MPS_LOG=/tmp/gen7.log bash native-metal/scripts/build_stage1_mps.sh
check=native-metal/tests/check_mps_gen7.py
if ! result=$(python3 -B "$check" /tmp/gen7.log 2>&1); then
    retry=$(printf '%s\n' "$result" | sed -n 's/^NM_MPS_RETRY=//p')
    test -n "$retry" || { printf '%s\n' "$result"; exit 1; }
    NM_MPS_RETRY="$retry" bash native-metal/scripts/build_stage1_mps.sh > /tmp/gen7-retry.log &&
        python3 -B "$check" /tmp/gen7.log /tmp/gen7-retry.log
else
    printf '%s\n' "$result"
fi
```

Gen6 清单 2,879 项中 2,871 项首扫直接通过，另 8 项串行复验通过。末轮有 9 项需复验，均通过。
原 27 项中 2 项直接生成 ISA，8 项串行生成 ISA，7 项转为编译超时，10 项仍失败。
余下 5 项外部可见函数需要真实的颜色变换、归约或中间回调定义。另 5 项超过
40 万条内联预算。不同函数指针选择的调用目标必须有本模块定义，外部回调缺失时拒绝编译。
原超时入口 2245 首扫暴露新的 scratch 超限。串行复验的失败不改变全扫首错统计。
未经真机派发、像素测试或白果对照，不能用离线 ISA 覆盖率推断运行时精度、性能或硬件签收。

在清单外，2282 和 2351 串行触发同一 scratch 上限，2372、2373、2463、2488、3000
复验仍超时。未对全部超时项穷举 18 秒复验。7D55 的 BRW 每硬件线程上限为 256 KiB，
2245 的私有累加器单项即为 16×16×2×8×4 字节每 lane，SIMD32 下合计 512 KiB。
不提高硬件限额，也不把 NIR 成功计入 ISA。

离线验证覆盖严格编译、依赖审计、Gen2、Gen3 桌面与 OLED、Gen4、Gen5–7 AIR 探针。
39 个探针两次编译的 ISA 逐字节一致，另 1 个拒绝无界分配。ASan/UBSan 未报错，leaks 为 0。
QuartzCore 180/180、SkyLight 31/31、CoreUI 导出 17/17、CoreImage 单目标与动态链接各
360/360，动态可见函数 300/300。仓库单测运行 339 项，跳过 4 项。

### Phase B2 Gen8 — MPS 编译成本与可达调用目标

仅适用于 25G342 的七库离线编译。沿用 Gen7 的 10 个并发子进程、解码与编译各
2 秒墙钟、串行复验编译 18 秒、全扫进程组 179 秒上限。ISA 缓存 ABI 为 11。
清单按七库中所有内核名称的有序摘要和序号验证，保留同名入口。

#### 编译器改动

- 对内部函数指针的嵌套 select 维护可达目标位图，函数参数传递保留位图。
  仅按签名枚举会把不可能被选择的同签名包装函数递归展开。
  新增 nested-targets 探针覆盖该情形。跨模块禁止复用辅助函数编号。
- 计算着色器构建时折叠常量 ALU，结构化后先清理死分支。分配 scratch 前
  将可直接寻址的局部变量提升为 SSA，重新折叠下标并清理无读取的变量。
- BRW 按每 32 个虚拟寄存器的活跃区间包围范围跳过无交集分组，组内仍按原顺序逐项判定。
  首次溢出时索引原始指令的读写位置，同一指令多次引用只记录一次。新增的溢出消息只用
  新临时寄存器。溢出收益复用图增删边时维护的整数 q_total，一次除以寄存器类别容量。
  浮点求和顺序变化可能改变近似并列候选的优先级。
- 活跃变量前向和反向分析首次遍历所有块。后续只在输入有变化时重算，回边和自环
  继续迭代到不动点。标志寄存器与普通寄存器的变化都传播给前驱。

#### 11 个非超时首错

| 序号 | 证据与边界 |
|---|---|
| 1401、2106–2108、2322 | 直接调用外部可见函数声明，body_index 和 helper_index 均为 0。缺少 color_conversion、middlefixPrimary_f 或 reductionStitched::invariantValue_fn 的真实实现，不能用恒等函数代替。 |
| 2071–2074 | 按直接调用点递归加总，分别为 959821、1035085、1270567、1277181 条 AIR 指令。只解码一次的函数体总量为 290106、292716、295514、296784 条。 |
| 2549 | 入口有 208 个直接内部调用点，含辅助函数共 167246 条指令，直接调用展开后 558491 条。 |
| 2245 | 前置 SSA 清理后，私有区仍为每 lane 17920 字节，强制 SIMD32 即 573440 字节。诊断样本含溢出为 585408 字节，硬件每线程限额 262144 字节。 |

直接调用计数包含所有静态分支，未计间接调用。五个预算失败仍保留 400000 条上限和
16 层深度保护。单纯提高深度无法消除这些重复展开。需要共享合法调用路径，或由调用方
提供实际特化常量，才能进一步裁剪。未对硬件执行、精度、吞吐和功耗做签收。

#### 计时复现

```sh
bash native-metal/scripts/profile_mps.sh >/tmp/profile.log 2>/tmp/profile.trace
python3 -B native-metal/tests/summarize_mps_profile.py /tmp/profile.log /tmp/profile.trace
NM_MPS_CALLS=1 NM_MPS_RETRY=,1401,2071,2072,2073,2074,2106,2107,2108,2245,2322,2549, \
    bash native-metal/scripts/profile_mps.sh >/tmp/calls.log 2>/tmp/calls.trace
```

诊断脚本独立编译带计时的目标文件，不覆盖正式扫描器。末条命令包含预期拒绝项，
退出码为 1。子进程用 clock() 记录 CPU 时间，父进程用 wait4 收集截断时的结束时间。
按嵌套阶段计算独占时间。BRW 的 NIR pass 另列单次至少 100 微秒的采样，包含 pass
触发的校验，不能再次加到阶段总数。超时样本只统计中断前的时间，越晚的阶段越容易低估。

Gen7 历史末轮只保存了 3110 项合并清单，没有保存 371 项超时的完整序号，
无法从合并清单还原那一轮的超时集合。Gen7 首次带计时复扫为 429 项超时，
其中 176 项停在预处理、76 项停在后处理。第一版 Gen8 计时复扫的 408 个超时入口中，
AIR→NIR、预处理、NIR 后处理分别消耗 223.466、341.394、93.869 CPU 秒，
合计占 83.07%。代数化简、CSE、复制传播、DCE 分别为 45.355、42.008、
41.735、39.891 秒。该版尚未加入活跃变量增量传播、构建期折叠和早期死分支清理。
带计时复扫有额外输出和并发负载，只作诊断。

以下在同机重建 Gen7 与最终 Gen8，取同一组 18 秒串行探针的单次 CPU 秒数。
总计从解码结束到进程退出。着色含建图、寄存器分配与溢出，不含预调度。
两版均开启逐 pass 计时。并发的其他任务与 CPU 频率会带来波动。

| 序号 | Gen7 着色 | Gen8 着色 | Gen7 总计 | Gen8 总计 | 总计加速 |
|---|---:|---:|---:|---:|---:|
| 219 | .001 | .001 | .095 | .091 | 1.04× |
| 2244 | 2.533 | .789 | 3.431 | 1.741 | 1.97× |
| 2270 | 2.698 | 1.510 | 5.176 | 3.684 | 1.41× |
| 2343 | 3.914 | 1.304 | 4.735 | 2.208 | 2.14× |
| 2419 | 1.187 | .472 | 4.876 | 4.126 | 1.18× |

2419 的 AIR→NIR 与 NIR 预处理、后处理合计从 .830 增至 1.255 秒。
着色收益只覆盖部分入口，不能从上述样本推断整库提速。

用最终版正式扫描的 368 个超时序号筛选独立计时复扫。两轮有序名称相同，复扫时
这 368 项中 363 项再次超时，5 项成功。后者不作为串行通过的证据。以下时间为
368 项之和，单位 CPU 秒：

| AIR→NIR | BRW 预处理 | NIR 后处理 | BRW 其他 | 预调度 | 着色 | RA 其他 | 其他 |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 209.770 | 309.745 | 94.227 | 98.073 | 1.126 | 10.877 | 7.017 | 1.165 |

前三列约 83.84%。逐 pass 耗时前六位为 nir_opt_algebraic 42.155、
nir_opt_cse 41.446、nir_opt_dce 37.919、nir_opt_copy_prop 34.934、
nir_lower_alu_to_scalar 21.169、nir_opt_uub 19.510。预调度只统计
brw_schedule_instructions_pre_ra，不包括调度器初始化与后调度。

另用同一套 wait4 计时器重建 e06b27e5，扫描得到 AIR 3378、A 11、B 0、
超时 377、直接 ISA 2990。377 项中 AIR→NIR 188.813 秒、BRW 预处理
337.320 秒、NIR 后处理 80.087 秒，合计约 83.95%。BRW 其他 98.092 秒、
预调度 1.040 秒、着色 11.078 秒、RA 其他 4.735 秒、其余 1.012 秒。
该样本中 13 项在 Gen8 正式扫描直接通过。两个超时集合不同，不能按 CPU 总和计算加速。

#### 清单门禁

```sh
NM_MPS_LOG=/tmp/gen8.log bash native-metal/scripts/build_stage1_mps.sh
check=native-metal/tests/check_mps_gen8.py
if ! result=$(python3 -B "$check" /tmp/gen8.log 2>&1); then
    retry=$(printf '%s\n' "$result" | sed -n 's/^NM_MPS_RETRY=//p')
    test -n "$retry" || { printf '%s\n' "$result"; exit 1; }
    NM_MPS_RETRY="$retry" bash native-metal/scripts/build_stage1_mps.sh > /tmp/gen8-retry.log &&
        python3 -B "$check" /tmp/gen8.log /tmp/gen8-retry.log
else
    printf '%s\n' "$result"
fi
```

复验按序号逐一选择同一二进制的入口，优先旧清单，之后按诊断阶段挑选。
每个序号只取一次串行结果。清单门禁复现时只需复验清单内本轮超时的入口，
按升序传入。清单不包含超时、编译失败或仅 NIR 成功的入口。

Gen2、Gen3 桌面和 OLED、Gen4 离线通过。Gen5、6、7 清单分别验证
2865、2879、3110 项，其中分别串行复验 3、6、111 项。Gen5–8 结构和数值探针
覆盖嵌套目标选择、160 个跨存储活跃值的寄存器溢出等，41 项两次编译的 ISA
逐字节一致，另拒绝 1 项无界分配。严格编译与依赖审计通过。离线脚本对本仓
代码运行 ASan、UBSan 和 leaks，未发现错误或泄漏，链接的 Mesa 静态库为
debugoptimized 构建。QuartzCore 180/180、SkyLight 31/31、CoreUI 17/17，
CoreImage 单目标和动态链接均 360/360，各自可见函数 300/300。
ISA 缓存测试通过，仓库单测 339 项中跳过 4 项，其余通过。

#### 最终七库结果

| 版本 | AIR | A | B | 非超时失败 | 首扫超时 | 直接 ISA | 含串行复验 ISA | 覆盖率 | 首扫秒数 | 残留进程 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Gen7 e06b27e5 历史末轮 | 3378 | 11 | 0 | 11 | 371 | 2996 | 3110 | 92.07% | 124.53 | 0 |
| Gen8 最终 | 3378 | 11 | 0 | 11 | 368 | 2999 | 3215 | 95.17% | 128.21 | 0 |

七库导出 4445/4445 解码，未出现编译器信号退出。Gen7 的 3110 项有 2999 项首扫通过，
111 项串行复验通过。Gen8 穷举首扫的全部 368 个超时入口，216 项产出 ISA，
其中 105 项为清单新增。另有 143 项仍超时，9 项暴露 scratch 上限（2087、2088、
2230、2232、2237、2238、2282、2342、2351）。复验的逐项进程墙钟累计约
3885 秒，含启动和库枚举，另计于首扫之外。Gen7 历史复验未穷举。
新增覆盖不能全部归功于编译器提速。首扫多 3 项直接 ISA，耗时增加 3.68 秒，
未达到 96%、首扫超时少于 180、减少非超时失败或缩短全扫时间的目标。

### Phase B2 Gen9 — AIR 控制流与 BRW 大图编译

仅测 25G342 系统库离线编译，目标为 7D55。ISA 缓存 ABI 升至 12。首扫保持
10 个子进程、解码和编译分别 2 秒、全扫 179 秒上限。串行编译仍限 18 秒，
不放宽 SIMD 要求、内联预算和 256 KiB scratch 上限。

#### 成本来源与改动

- AIR switch 先按目标块串起 case，再按原顺序生成比较。相同目标只有一个
  PHI 前驱，指向默认目标的 case 仍归入默认边。避免每个目标重扫剩余 case。
- 大型计算着色器在间接寻址展开前先尝试将短分支合并为 select 并去除冗余 PHI。
  只有发生改写才再传播、折叠和清理死代码。内存访问能否移出分支仍由 NIR 判定。
  支配分析在一次调用内复用按源码顺序收集的块列表，保留原有不动点和校验。
- 大图的 BRW 活跃分析按分量记录写点和先读后写的使用点。按 CFG 非空路径
  判断定义可达性，沿前驱只传播活跃分量。部分写入提供可达定义但不截断活跃区间。
  CFG 可达性随块依赖失效，校验构建还会比较边列表。复制传播按目标寄存器索引
  入口候选，寄存器合并和调度按有序指令区间定位相交块。
- 在 2454 的一次 10 秒采样中，1613 个栈样本有 479 个停在 MAC 路径数组清零。
  原实现每块清零整个着色器的路径数组。现在按最大块预留空间，每条路径由
  `path::init` 完整初始化，按块编号标记候选，按定义定位源路径。溢出临时寄存器
  只查相同指令位置的既有节点，保持插边顺序。
- 曾尝试把小私有数组的动态索引全部改为逐元素选择。2129 的 BRW 预处理没有
  提速，已撤去。2119 和 2129 在 Gen8 间接寻址等后续处理后的块数分别达到
  226431 和 41656。这个规模问题仍需要单独处理。

#### 复验方法

```sh
native-metal/scripts/verify_metal_fast.sh
native-metal/tests/test_liveness.sh
native-metal/tests/test_dump_3layer.sh
python3 -B native-metal/tests/mps_air.py --subset 219,2244,2270,2339,2343,2419,2422
NM_MPS_RETRY=,2422,2441,2454,2498,2514,2527,2547, \
    bash native-metal/scripts/profile_mps.sh >/tmp/gen9-profile.log 2>/tmp/gen9-profile.trace
python3 -B native-metal/tests/summarize_mps_profile.py --subset \
    /tmp/gen9-profile.log /tmp/gen9-profile.trace
```

计时子集存在超时或拒绝时返回 1，保留诊断日志。正式扫描使用无计时插桩的二进制。
全量门禁按首扫所有超时序号升序串行复验，检查每行的序号和名称，防止同名入口混淆。

```sh
export NM_STAGE_DIR="$(mktemp -d /tmp/native-metal-gen9.XXXXXX)"
export NM_MPS_LOG="$NM_STAGE_DIR/full.log"
bash native-metal/scripts/build_stage1_mps.sh
check=native-metal/tests/check_mps_gen9.py
result=$(python3 -B "$check" "$NM_MPS_LOG" 2>&1) || {
    retry=$(printf '%s\n' "$result" | sed -n 's/^NM_MPS_RETRY=//p')
    test -n "$retry" || { printf '%s\n' "$result"; exit 1; }
    NM_MPS_RETRY="$retry" bash native-metal/scripts/build_stage1_mps.sh \
        >"$NM_STAGE_DIR/retry.log" || test "$?" = 1
    python3 -B "$check" "$NM_MPS_LOG" "$NM_STAGE_DIR/retry.log"
}
```

#### 同机子集剖析

Gen8 清单只保存合并成功项，无法从中还原 368 个首扫超时的耗时排名。
选取 19 个疑难入口，外加 8 个已通过入口作为对照。Gen8 两批合计 18 个超时，
Gen9 一批 13 个超时。各次均为串行插桩单样本，系统负载和频率有波动。
表中前三阶段为 AIR→NIR、BRW 预处理、NIR 后处理的独占 CPU 秒数之和。
总计从解码结束至 wait4 回收。超时行列出最后观测阶段，截断时间不能计算提速。
各阶段采样按毫秒舍入，未观测到的后续阶段不计入。子集结果不并入正式清单。

| 序号 | Gen8 前三阶段 | Gen9 前三阶段 | Gen8 总计 | Gen9 总计 | 总计加速或超时阶段 |
|---:|---:|---:|---:|---:|---|
| 219 | 0.036 | 0.041 | 0.100 | 0.097 | 1.03× |
| 2119 | 16.825 | 18.086 | 16.826 | 18.087 | pre → pre |
| 2129 | 17.718 | 17.997 | 17.753 | 18.049 | opts → opts |
| 2130 | 17.830 | 18.002 | 17.869 | 18.047 | opts → opts |
| 2131 | 18.019 | 18.008 | 18.046 | 18.037 | opts → opts |
| 2160 | 1.385 | 1.303 | 18.090 | 17.870 | color → color |
| 2170 | 14.763 | 14.246 | 18.043 | 17.943 | backend → backend |
| 2184 | 18.108 | 18.011 | 18.109 | 18.012 | pre → pre |
| 2190 | 18.088 | 17.536 | 18.090 | 17.537 | pre → pre |
| 2205 | 18.000 | 17.805 | 18.065 | 17.858 | opts → opts |
| 2236 | 18.112 | 18.109 | 18.114 | 18.111 | pre → pre |
| 2244 | 0.097 | 0.123 | 1.256 | 1.337 | 0.94× |
| 2270 | 0.289 | 0.217 | 3.872 | 2.509 | 1.54× |
| 2287 | 1.052 | 0.421 | 3.507 | 1.322 | 2.65× |
| 2339 | 2.049 | 0.465 | 5.281 | 1.347 | 3.92× |
| 2343 | 0.144 | 0.124 | 2.038 | 1.859 | 1.10× |
| 2419 | 0.794 | 0.524 | 3.495 | 2.305 | 1.52× |
| 2422 | 7.247 | 6.449 | 17.390 | 14.001 | backend → ISA |
| 2431 | 6.463 | 4.360 | 17.472 | 11.108 | backend → ISA |
| 2435 | 2.732 | 2.629 | 11.791 | 7.180 | 1.64× |
| 2441 | 5.738 | 4.658 | 18.016 | 12.252 | RA → ISA |
| 2454 | 7.197 | 7.239 | 17.986 | 18.070 | backend → color |
| 2498 | 5.980 | 5.561 | 17.763 | 17.345 | backend → ISA |
| 2514 | 6.212 | 6.621 | 17.931 | 18.077 | backend → RA |
| 2527 | 6.734 | 7.489 | 16.570 | 18.016 | backend → RA |
| 2542 | 1.595 | 1.209 | 6.011 | 3.098 | 1.94× |
| 2547 | 3.143 | 0.948 | 16.265 | 17.638 | color → ISA |

Gen8 插桩中，代数化简、CSE、DCE 和复制传播在 19 项上分别累计
23.316、18.504、17.979、14.783 CPU 秒，包含由 pass 触发的验证。
Gen9 仍有 4 项停在预处理、4 项停在 NIR 后处理。2244 总耗时略增。
2454、2514、2527 已进入寄存器分配阶段，仍未在这次插桩中完成。

#### 离线门禁

- 固定 Gen9 AIR 前端，对比 Gen8 和 Gen9 Mesa 后端。43 个非空探针的 ISA 逐字节一致，
  无界动态分配被拒绝。新增带回边的条件加载、共享目标 switch 两个探针。
  同一 CFG 的稀疏与稠密活跃分析逐块比较 2332 次，其中 30 次达到大图阈值，
  覆盖入口与出口可达定义、活跃分量、标志和每分量区间。
- 2339 的 ndArrayHammingDistance_tgMem 三层转储与旧后端逐字节相同。
  NIR 优化前后各保留 144 个 barrier，优化后 NIR、BRW 和 EU 各有 24 个
  位计数操作，EU 以 send.gtwy EOT 结束。这些是离线一致性证据，未验证 GPU 数值。
- 快速门禁、Gen2、Gen3 桌面和 OLED、Gen4、ISA 缓存、严格编译和禁用依赖审计通过。
  QuartzCore 180/180、SkyLight 31/31、CoreUI 导出 17/17。CoreImage 单目标与
  动态链接各 360/360，可见函数各 300/300。仓内代码的 ASan、UBSan 无报告，
  五次 Gen2–4 与 MPS leaks 检查均为 0。Mesa 静态库为 debugoptimized。
  整机仓单测 339 项，跳过 4 项，余下通过。

#### 七库正式结果

| 版本 | 内核 AIR | 导出 AIR | A | B | 首扫超时 | 直接 ISA | 串行新增 ISA | 合计 ISA | 覆盖率 | 首扫秒数 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Gen8 历史末轮 | 3378 | 4445 | 11 | 0 | 368 | 2999 | 216 | 3215 | 95.17% | 128.21 |
| Gen9 正式一轮 | 3378 | 4445 | 11 | 0 | 325 | 3042 | 201 | 3243 | 96.00% | 113.07 |

首扫缩短 15.14 秒（11.81%），超时减少 43 项（11.68%）。同一二进制按序串行
复验全部 325 项，另用 3149.21 秒。201 项成功，112 项仍超时，12 项触及 scratch
上限（2087–2090、2230–2232、2237–2238、2282、2342、2351）。全程无编译器
信号退出，结束后扫描和复验进程残留为 0。这里的 A/B 只计首扫首错。

Gen5、6、7 清单分别通过 2865、2879、3110，含串行复验 0、2、72 项。
Gen9 正式新增 29 项，Gen8 旧项 3214/3215，净增 28 项。唯一未复现的旧项
2159（ndArrayFFTRadix9_half）在 18 秒截止时超时，原始日志的 Gen8、Gen9
严格门禁均失败。正式结果未达到首扫少于 220 项超时、97% 覆盖与单轮零回退目标。

全量复验结束后，仅对 2159 用原二进制、相同 18 秒限制单独复查，产出经验证的
1504208 字节 ISA。加入这次独立证据可验证 Gen8 全部 3215 项，时间余量仍不足。
`mps_gen9.txt` 是后续必须保住的 3244 项集合（Gen8 全集和 29 项新增），包含
这项单独通过的旧入口。正式成绩只按原始日志统计，严格检查器不接受第二次结果
替换本轮超时。未进行 GPU 提交或白果对照。
