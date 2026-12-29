<!-- SPDX-License-Identifier: MIT -->
# Xe-LPG 媒体离线编码与发现契约

目标为 MateBook 14 2024 的 8086:7D55，系统为 macOS Tahoe 25G342。
**真机硬件提交待接入 XeGraphics Family2 GT1 VCS/VECS 队列。**
当前没有硬件编解码、色彩转换或普通应用冷启动自动发现的验收结论。

## 硬件命令包

[vdbox](vdbox/) 在宿主内存中构造 H.264 MFX、HEVC HCP、AV1 AVP 和 VEBOX 命令。
离线测试比较 DWORD、重建 AVC/HEVC PAK 载荷，检查参考帧、平面布局、步幅与资源范围。
合成地址只用于测试。Intel 与 Mesa 的包长和字段覆盖存在差异，
[DW51](vdbox/PIPE.md) 低七位的硬件解释仍待验证。

## AppleGVA 与 AVD

[25G342 发现契约](abi/25G342/Discovery.md) 记录 KDK、系统插件依赖和 AppleGVA 查找条件。
[工厂](avd_driver/factory.c) 导出 AVD_CreateAVDAccelerator 和 AVD_DestroyAVDAccelerator。
发现输入要求 services 非空且 mask 非零，不解释保留字段，不接管服务端口。
能力前缀为零引擎、零路由。私有时间戳重排测试不代表系统发布编解码能力。

## 离线校验

在仓库根运行。需要本机 25G342 KDK、系统框架、Xcode 和 Mesa 源码。
MESA_SRC 可指定 Mesa 根目录。Intel 逐字段对照可用 INTEL_MEDIA_SRC 和 INTEL_GMM_SRC
指定 media-driver 8d86c52 与 gmmlib 9bb7b2c，或使用本地预置源码。
verify_c3.sh 需要这两份 Intel 源码。

```sh
bash native-media/scripts/build_stage2_media.sh --offline
bash native-media/scripts/build_stage2_avd.sh
bash native-media/scripts/verify_c3.sh
bash native-media/scripts/verify_pipeline.sh
bash native-media/scripts/verify_vecs.sh
bash native-media/scripts/verify_encode_session.sh
bash native-media/scripts/stage_usb_media.sh
```

AVD 测试显式加载临时 bundle，核对导出、签名、工厂生命周期与并发销毁。
stage_usb_media.sh 仅在 /tmp 下生成审阅包和校验清单，不安装、不写 USB。
