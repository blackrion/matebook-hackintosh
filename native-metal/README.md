# Intel Xe-LPG 独立进程计算与离屏渲染验证

SPDX-License-Identifier: MIT

Stage 1.1 在 MateBook 14 2024 的 Meteor Lake UMA 核显上验证一个一维 FP32 向量加法内核。目标为 `8086:7D55`、gfx 12.70、macOS 26.7.3 Tahoe（25G342）。[整机路线图](../docs/native-macos-roadmap.md)中的系统 Metal 插件与标准 IOAccelerator 接入仍待完成。

## Stage 1.1 计算构建与真机自检

从仓库根目录执行，进程会向当前运行的 IntelXe 服务提交一次 CCS0 任务。

```sh
./native-metal/scripts/build_stage1_compute.sh
```

需要 Xcode 和 Metal Toolchain、Git、Python 3.8+、Meson、Ninja、Mako、PyYAML、pkg-config 及可用的 IntelXe UserClient。脚本可复用本机 `~/.cache/hacktion-mesa-anv/` 中的 Python 虚拟环境和 Git 对象库。也可设置 `MESA_REPO` 指向含指定提交的本地 Mesa 仓库，或在没有缓存时让脚本从上游获取。用 `JOBS` 控制并行度，默认 6。

所有产物保存在 `/tmp/native-metal-proto/`。首次构建从 Mesa `f01e9b07a91f7e7ab730edfbb383b083f146067b` 导出源码，用 [两行补丁](patches/mesa-f01e9b0.diff) 启用独立 Intel 后端和完整 NIR。后续运行复用该提交及补丁对应的构建目录。Meson 关闭 Vulkan 驱动、Gallium、LLVM 和 SPIRV-Tools。只链接指定的静态库，不链接 ANV 或 SPIR-V 前端。Mesa 的 C++ 表使用 C99 指定初始化器，仅对第三方 C++ 关闭此扩展警告。本目录的原型程序均按 C11、`-Wall -Wextra -Werror` 编译。

1. Xcode 将 [vec_add.metal](tests/vec_add.metal) 编译为 AIR 和真实 metallib。`test_metallib` 用纯 C 解码容器、元数据和指令，核对三个缓冲区与全局线程 ID。
2. `test_air_compile` 把 AIR 的 SSA 操作映射为 NIR，经独立 Mesa `brw_compile` 生成 EU ISA。编译时从 Meson 编译数据库提取宏，保证 NIR 数据结构布局一致。
3. `vec_add_live` 在独立进程重新编译，核对 PCI 身份后使用仓库的 IntelXe UAPI 分配 UMA 缓冲区。gen125 COMPUTE_WALKER 内联三个 GPU 地址，按编译器的本地 ID、遍历顺序和 SIMD 参数分派 64 组，每组 64 个线程。CPU 在提交前保存参考值，等待 user fence 后检查 PostSync 和每一项输出。

只使用本目录生成的可信单内核样例。解码器仅覆盖直线标量指令子集，不支持通用 AIR、任意缓冲区布局或任意线程网格。程序无需加载 NVMTLDriver，也不安装或替换系统组件。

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

- 源为 128×128 RGBA8 非对称棋盘和双轴梯度。覆盖像素 (x,y) 对应源坐标 (x−64,159−y)。tint 将绿色减半，源 alpha 为 85/255。CPU 以整数计算每通道 `round((c × max + 510 × d) / 765)`，其中 c 是染色后的 8 位值，d 是背景原始通道值，max 取 255、1023 或 3。逐点比较全部 32 位，包括 alpha 和未覆盖区域。
- 线性 BGRA8 的背景为 0xff1854ba。IOSurface 的页通过 MAP_USERPTR 绑定到目标 GPU 地址，GEM BO 在该地址之前结束。等待 user fence 与 PostSync 后直接锁定并读取同一 IOSurface，无 GPU 到 CPU 的中间表面复制。
- RGB10A2 的背景为 (96,333,729,3)。Tile4 UMA BO 的目标地址按 ISL 要求对齐到 1 MiB。每个 128 字节宽、32 行高的 tile 按 2×4 个 512 字节块排列。每块含 4×2 条缓存线，每条存放 4×4 个像素。[CPU 校验](xe_submit/render_tri_live.c)独立计算地址，R/G/B/A 分别从位 0、10、20、30 开始。
- 初版连续红色梯度 `3 × (u mod 85)` 在 u=43 的 42 个点读到 236，理想值约 236.506，按公式应为 237。尚未定位硬件内部精度差异。验收图案把两轴低 5 位编码在红绿通道，高位编码在蓝色棋盘中，使理想值远离半整数。比较仍为零容差。结果仅覆盖该图案，不能推断所有临界值均与无限精度公式一致。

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
