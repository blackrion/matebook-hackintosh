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

仅支持本目录生成的可信直线样例、单采样、单个 RT 和 position 输入，未验证用户自定义插值、IOSurface、Tile4、系统 Metal 插件、桌面显示或白果对照。已有产物可用以下命令离线重建批处理，跳过 GPU 提交和像素验收。

```sh
/tmp/native-metal-proto/render_tri_live /tmp/native-metal-proto/tri.metallib --offline
```
