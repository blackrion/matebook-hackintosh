<!-- SPDX-License-Identifier: MIT -->
# Xe-LPG 用户态编译与批编码

目标为 MateBook 14 2024 的 8086:7D55，系统为 macOS Tahoe 25G342。
本模块离线生成机器码和命令包，不打开设备、不提交 GPU 工作。

## 编译与编码

- [air](air/) 解析 metallib、入口及 AIR bitcode。编译路径为 AIR → NIR → Intel BRW → Xe-LPG ISA。
- [compiler](compiler/) 降低计算、顶点和片元程序，生成 ISA、资源反射和管线元数据。
  [mesa_brw.py](scripts/mesa_brw.py) 固定 Mesa 修订及补丁，提供编译参数与静态库。
- [generic_encoder](xe_submit/generic_encoder.h) 根据反射、虚拟地址范围、资源绑定和绘制或调度参数
  生成 Gen12.5 批命令。测试使用宿主内存验证命令字段、布局、访问范围和拒绝条件。
  驻留、执行、同步和故障恢复由 XeGraphics 负责。

## 离线校验

从仓库根目录运行。需要 Xcode Metal 工具链和本机系统 metallib。
Mesa 构建依赖见 [requirements.txt](scripts/requirements.txt)。可用 MESA_REPO 指定已有的 Mesa Git 仓库。

```sh
bash native-metal/scripts/verify_metal_fast.sh
bash native-metal/scripts/regress_stage1_fast.sh
bash native-metal/scripts/build_stage1_compute.sh --offline
```

快检覆盖计算、通用编码、MPS 降低和系统样本。回归额外检查 ISA 缓存和三层反汇编。
单独的计算入口编译 vec_add 和 stack_switch，检查 metallib 解析与 ISA 生成。

[dump_3layer.sh](scripts/dump_3layer.sh) 接受 .metal、.air 或 .metallib，输出 AIR、NIR 和 BRW 反汇编。
传入第二个文件可比较输出。[mps_air.py](tests/mps_air.py) 支持快速抽样、按序号选择和完整扫描。

```sh
bash native-metal/scripts/dump_3layer.sh --entry vec_add native-metal/tests/vec_add.metal
python3 -B native-metal/tests/mps_air.py --fast
python3 -B native-metal/tests/mps_air.py --subset 1,128,1024
python3 -B native-metal/tests/mps_air.py
```

离线通过不能证明默认 Metal 设备发现、GPU 回读或桌面显示正确。
