# MateBook 14 Native

面向华为 MateBook 14 2024 FLMH-XX-PCB 的 Tahoe 26 板级源码与评测。当前交付范围是离线构建和无窗口测量。**模板不可直接引导**。本仓不附 OEM 表、标识、固件、EFI、驱动二进制或安装程序。

| 硬件 | 路径和测量 |
| --- | --- |
| Core Ultra 5 125H | 4P/8T + 8E，BSP APIC 32，LP-E 64/66 隔离。FLMHPlatform 1.0.0（0-stale SMC + 硬件 C-state 直读）与 IntelHybridCores 0.5.1（`hcboost=0`） |
| 8086:7D55，EDO142 OLED | 2880×1920 3:2 10-bit 120 Hz，IntelXeFB DPCD 亮度、DMC v2.23、EDID/ICC v4.3 色彩审计与双节拍帧追踪 |
| INTC1083，GXTP7863 | I2C0 + GPP_C_9，GPIO 0x49 |
| ALC256，AX201，SN740 | SimpleHDA layout 95，API83，S0ixStandby 0.11.3 与 NVMe 恢复单独实验 |

## 快速检查

需要 x86_64 macOS、Xcode/CLT、Python 3.9+、iasl、acpiexec、OpenCore 1.0.8 ocvalidate。验证入口也搜索 ~/.local/bin。默认不下载依赖。

```sh
python3 -B tools/verify.py
python3 -B tools/verify.py --live
python3 -B tools/perf-suite/ui_smoothness_6layer.py --quick --json
python3 -B tools/perf-suite/ui_smoothness_6layer.py --mode signoff --evidence run.json
```

默认验证编译 12 份 SSDT、合成测试 DSDT、12 个探针并运行主机测试。额外设置 LILU（源码树内 Lilu 子目录或 DEBUG Lilu.kext）、MKSDK（MacKernelSDK 根目录）、VSMC_SDK（VirtualSMC 源码根目录）后，同一入口会链接、检查 kmod 并临时签名 kext。独立构建可用 `OUT_DIR=$(mktemp -d /tmp/matebook14-native-driver-XXXXXX) bash drivers/FLMHPlatform/build.sh`。SDK 基线见[依赖锁](drivers/integrations/dependencies.lock.json)。

## 评审边界

- [架构](docs/architecture.md)说明 OEM 前置条件、主线与实验隔离。GPU 栈独立维护，板级仓按接口采样。旧版通用 WMI、手动风扇与充电写入口已删除。显示覆盖按 SHA-256 验收。
- [基准协议](docs/benchmarks.md)分别检查图形显示、计算媒体、调度、音频输入、网络存储和电源恢复。缺失值保留为空。离线测试通过不授予实机签收。
- [贡献门禁](CONTRIBUTING.md)要求同机三轮、原生对照与隐私检查。

## 来源与许可

原创部分与继承的板级代码适用 [BSD-2-Clause](LICENSE)。保留 2026 blackrion 署名。ACPI、OpenCore 模板、显示覆盖、HWP/SMC、测试向量与集成补丁源于 blackrion/hackintosh-matebook14-tahoe 本地工作树（基线 1f898e5d0677b4ca595c90a9c96dd26090bc0131，含未提交的传感器鲜活度更新）。这些文件是有来源的派生实现。XCPM 研究归属 JulioNectar。评测与编排独立编写，方法参考 Snapdragon-Hackintosh。

VoodooGPIO 源码和补丁、itlwm 补丁沿用 GPL-2.0，VoodooI2C/HID 补丁沿用 GPL-3.0，S0ixStandby 补丁沿用 BSD-3-Clause。相关版权归各自上游。发行前逐项复核上游许可证和源码分发义务。未附 NMTrust、第三方 SDK 或无线固件。
