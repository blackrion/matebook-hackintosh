# XeGraphics、XeFramebuffer 与 XeMTLDriver

目标为 MateBook 14 2024，Core Ultra 5 125H，Xe-LPG UMA `8086:7D55`，macOS Tahoe 26.7.3 `25G342` x86_64。私有 ABI 仅适用于该版本。

## 系统分工

- [XeGraphics](XeGraphics/) 继承 `IOGraphicsAccelerator2`，以 `IOAccelerator` 匹配。Family2 UserClient 管理资源和队列，内核负责 PPGTT、DMA、驻留、GuC、IRQ、Fence、恢复与电源。
- [XeFramebuffer](XeFramebuffer/) 继承 `IOFramebuffer`，内置 AGDC，负责 DPT、VBlank、显示事务锁存、色彩及背光。与图形驱动和插件共用 [Surface.h](XeMTLDriver/Surface.h) 校验平面布局。
- [XeMTLDriver](XeMTLDriver/) 是唯一生产插件。系统属性为 `MetalPluginName=XeMTLDriver`、`MetalPluginClassName=XeMTLDevice`。用户态通过 [native-metal](../native-metal/README.md) 完成 AIR → NIR → Intel BRW → Xe-LPG ISA、管线重定位和批编码。
- 设备工厂核对端口和 XeGraphics 身份。默认分配关闭。隔离实测按进程设置 `XE_MTL_LIVE=1`。保持系统级开关关闭，避免影响 WindowServer。

## 25G342 Metal ABI

[verify_metal.m](abi/25G342/verify_metal.m) 直接加载生产包，核对本机 DSC 的父类链、实例字节数和方法编码。

| 生产类 | 直接父类 | 父类字节 | 生产类字节 |
| --- | --- | ---: | ---: |
| XeMTLDevice | MTLIOAccelDevice | 54424 | 54424 |
| XeMTLNativeCommandQueue | MTLIOAccelCommandQueue | 712 | 712 |
| XeMTLNativeCommandBuffer | MTLIOAccelCommandBuffer | 768 | 808 |
| XeMTLNativeBuffer | MTLIOAccelBuffer | 376 | 384 |
| XeMTLNativeTexture | MTLIOAccelTexture | 536 | 592 |

Blit、Compute、Render 编码器分别继承对应的 `MTLIOAccel*CommandEncoder`。[metal_resources.m](tests/metal_resources.m) 对照 AppleIntelICLGraphicsMTLDriver 的 12 个类，检查协议及必选方法。

`IOAccelNewResourceArgs` 公共区长 0x68 字节，后备存储联合体位于 +0x40。IOSurface 子资源使用 type 0x82，并传入 ID、plane 和 field。
`MTLIOAccelResource._res` 位于对象 +0x20。向 `IOAccelResourceListAddResource` 传入 `_res+0x20` 的内嵌描述符，资源 ID 位于描述符 +0x10。读标志为 0，写为 1，重复引用合并标志。

## XeBatchExec v1

[Segment.h](XeMTLDriver/Segment.h) 定义 6 个小端 uint32 字段。在第一块共享内存的 `[begin,end)` 中按 4 字节对齐写入命令。

| 字节偏移 | 字段 | 约束 |
| ---: | --- | --- |
| 0 | opcode | 0x58454201，版本 1 |
| 4 | bytes | 24 |
| 8 | engine | 0 RCS0、1 CCS0、2 BCS0 |
| 12 | batchResourceID | 当前 Shared 的非零 Family2 资源 ID，须在本段已准备的资源表中 |
| 16 | batchOffset | 资源内字节偏移，8 字节对齐 |
| 20 | batchBytes | 至少 4，4 的倍数，包含末尾 0x05000000 |

Queue Submit 为 8 字节头加 count 个 24 字节项。Family2 处理回调 cookie。用户态编码跨引擎等待，提交后不得改写批。内核检查范围和末尾并发出 PPGTT BBS，未逐条审查 GPU 指令。

## 离线验证

在本目录运行，使用本机同版本 KDK、DSC、Metal 工具链和 Mesa。完整模式还会生成隔离实验包。

```bash
bash scripts/verify_abi_and_build.sh --fast
bash scripts/verify_abi_and_build.sh
```

单独复核生产包的 M1 编译结果及 Metal 回放的 Gen12.5 批命令。

```bash
build/xe_m1_live_probe --verify-bundle "$PWD/build/XeMTLDriver.bundle/Contents/MacOS/XeMTLDriver"
mesa_src=$(python3 -B -c 'import sys; sys.path.insert(0,"../native-metal/scripts"); import mesa_brw; print(mesa_brw.mesa()[0])')
build/xe_batch_decode --verify build/metal.exec "$mesa_src/src/intel/genxml"
```

离线回放覆盖编码、提交结构和宿主完成逻辑。GPU 执行、像素、IRQ、故障恢复及桌面稳定性须在隔离实机验证。

## 隔离实机验证

仅在实验系统确认已加载同版双 Kext 和插件后逐项执行。每项核对回读、回调和故障计数。出现错误、超时或异常增量即停止。

1. 运行 `build/xe_m1_live_probe --stage=handshake`，再依次将阶段改为 `mi`、`copy`、`compute`、`render`。
2. 运行 `XE_MTL_LIVE=1 build/xe_metal_live_probe --stage device`，再依次测试 `blit`、`compute`、`render`、`iosurface`。
3. 普通进程独立运行 `build/xe_metal_live_probe --default-device`。此项拒绝进程及全局开关，显式启用的结果不能用于默认发现验收。

[隔离冷启动记录](docs/TIER3_COLD_BOOT_25G342.md)
