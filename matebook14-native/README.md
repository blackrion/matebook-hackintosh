# MateBook 14 Native

面向华为 MateBook 14 2024 FLMH-XX-PCB 的 Tahoe 26 板级源码与评测。整机目标与实机验收见[原生化路线图](../docs/native-macos-roadmap.md)。下表记录板级历史配置。LP-E 隔离、16 线程和 IntelXeFB 仅作对照。新驱动见[原生图形](../native-kext/README.md)，完整 14 核 18 线程拓扑、功耗和睡醒由[平台审计](../native-platform/README.md)按实际启动会话核实。**模板不可直接引导**。本仓不附 OEM 表、标识、固件、EFI、驱动二进制或安装程序。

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

## USB 逐档检查与离线暂存

从仓库根目录运行独立入口。先按本机只读磁盘信息核对分区号，每次插拔后重新确认。以下变量分别指向已水合的 CI 目录、外置 USB 的 EFI 分区标识和离线配置副本。

```sh
train=matebook14-native/tools/hacktion_lib/usb_train.py
python3 -B "$train" --bundle "$bundle" --target "$partition" --stage baseline
python3 -B "$train" --check-ladder "$config_copy"
```

默认只读。未挂载时可用 `--config "$config_copy"` 预演。独立的 `--check-ladder` 仅验证七份临时配置的结构和变更范围。它不认证 CI、磁盘或引导资源。工具不挂载分区、不写 EFI、系统目录或 NVRAM，也不重启。`disk0s1` 永远拒绝。`disk0s5` 只在显式传入 `--allow-internal-disk0s5` 后允许查询 OC_ESP 元数据。

按[面板与 HWP 顺序](drivers/integrations/sleep-lab/README.md)人工验收 `baseline → psr1 → psr2 → dc5 → dc6 → vrr → hwpmerge`。HWP 档沿用 VRR 档显示参数，仅增加 `flmhpmmerge=1`。发生异常就停止，回到上一份已验证副本。已有 S0ix 参数须完整，输出放在末尾。日用模板缺少实验前置项，工具不会替它开启这些功能。

显式添加 `--stage-dir /tmp/新目录 --manifest-sha256 "$trusted_digest"` 才会发布离线文件。摘要应来自独立可信记录，覆盖水合后的 `SHA256SUMS.txt`。暂存要求已挂载的外置物理 USB、原配置、前一档参数、完整清单与签名、`plutil`、`ocvalidate 1.0.8` 和启动 KC 的 `kmutil inspect` UUID 核验。启动 KC 匹配不证明候选 kext 已加载。

私有目录中的 `candidate/` 和 `rollback/` 均相对 `EFI/OC`，只含配置和原已启用的 IntelXe、FLMHPlatform。用 `rollback.json` 的分区 UUID 和两组 SHA-256 分辨原件与候选件。配置含机器标识，禁止入库。其余 CI 组件只做校验。实际部署和回滚须另行审校及授权。
