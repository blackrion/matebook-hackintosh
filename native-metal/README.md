# Stage 1.1 · Intel Xe-LPG 独立进程计算验证

SPDX-License-Identifier: MIT

本阶段在 MateBook 14 2024 的 Meteor Lake UMA 核显上验证一个一维 FP32 向量加法内核。目标为 `8086:7D55`、gfx 12.70、macOS 26.7.3 Tahoe（25G342）。[整机路线图](../docs/native-macos-roadmap.md)中的系统 Metal 插件与标准 IOAccelerator 接入仍待完成。

## 一键构建与真机自检

从仓库根目录执行，进程会向当前运行的 IntelXe 服务提交一次 CCS0 任务。

```sh
./native-metal/scripts/build_stage1_compute.sh
```

需要 Xcode 和 Metal Toolchain、Git、Python 3.8+、Meson、Ninja、Mako、PyYAML、pkg-config 及可用的 IntelXe UserClient。脚本可复用本机 `~/.cache/hacktion-mesa-anv/` 中的 Python 虚拟环境和 Git 对象库。也可设置 `MESA_REPO` 指向含指定提交的本地 Mesa 仓库，或在没有缓存时让脚本从上游获取。用 `JOBS` 控制并行度，默认 6。

所有产物保存在 `/tmp/native-metal-proto/`。首次构建从 Mesa `f01e9b07a91f7e7ab730edfbb383b083f146067b` 导出源码，用 [两行补丁](patches/mesa-f01e9b0.diff) 启用独立 Intel 后端和完整 NIR。后续运行复用该提交及补丁对应的构建目录。Meson 关闭 Vulkan 驱动、Gallium、LLVM 和 SPIRV-Tools。只链接指定的静态库，不链接 ANV 或 SPIR-V 前端。Mesa 的 C++ 表使用 C99 指定初始化器，仅对第三方 C++ 关闭此扩展警告。三个原型程序均按 C11、`-Wall -Wextra -Werror` 编译。

1. Xcode 将 [vec_add.metal](tests/vec_add.metal) 编译为 AIR 和真实 metallib。`test_metallib` 用纯 C 解码容器、元数据和指令，核对三个缓冲区与全局线程 ID。
2. `test_air_compile` 把 AIR 的 SSA 操作映射为 NIR，经独立 Mesa `brw_compile` 生成 EU ISA。编译时从 Meson 编译数据库提取宏，保证 NIR 数据结构布局一致。
3. `vec_add_live` 在独立进程重新编译，核对 PCI 身份后使用仓库的 IntelXe UAPI 分配 UMA 缓冲区。gen125 COMPUTE_WALKER 内联三个 GPU 地址，按编译器的本地 ID、遍历顺序和 SIMD 参数分派 64 组，每组 64 个线程。CPU 在提交前保存参考值，等待 user fence 后检查 PostSync 和每一项输出。

只使用本目录生成的可信单内核样例。解码器仅覆盖直线标量指令子集，不支持通用 AIR、任意缓冲区布局或任意线程网格。程序无需加载 NVMTLDriver，也不安装或替换系统组件。

## 本机结果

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
