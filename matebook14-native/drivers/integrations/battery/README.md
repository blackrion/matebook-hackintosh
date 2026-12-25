# SMCBatteryManager 1.3.8 · MateBook 14

基于 [acidanthera/VirtualSMC 1.3.8](https://github.com/acidanthera/VirtualSMC/tree/b15991dd87e36a102bf159ea56490e3126245590) 的源码派生补丁。保留 usrsse2 和上游作者的版权声明，沿用上游 LICENSE.txt。仅离线构建，不安装、不改 ACPI。保留原 bundle ID、版本、IOKit personalities 和模块入口，不可与原版同时加载。

## 构建和回归

在工作区根目录执行以下命令。需要 macOS、Apple Clang、Git、Python 3.9+ 和本地依赖。脚本不联网。

```sh
python3 -B matebook14-native/drivers/integrations/battery/build_battery.py --kexts-dir /path/to/Kexts
python3 -B -m unittest matebook14-native/tests/test_battery_patch.py
```

- 请通过环境变量 `BATTERY_SDK`（或放置于工作区 `.devtools/prebuilt/battery`）提供输入目录，包含 vsmc/VirtualSMC-1.3.8 或 vsmc.tar.gz，以及 lilu/Lilu.kext（带 Headers 的 DEBUG SDK）。可用 LILU 覆盖 SDK 路径。
- --src-dir 接受未修改的归档解包目录或 [dependencies.lock.json](../dependencies.lock.json) 指定的 tar.gz。目录校验包含隐藏文件，不接受额外的 .git 或构建产物。单测通过 BATTERY_SDK 选择输入。
- MKSDK 默认为工作区 intelxe-mtl/external/MacKernelSDK。必须用 `--kexts-dir` 或环境变量 `BATTERY_KEXTS` 指向同时包含 Lilu.kext 1.7.2 与 VirtualSMC.kext 1.3.8 的只读导出参考目录，命令行参数优先。不会写回参考目录。
- --out 默认为 /tmp/vsmc-battery-out，须为 /tmp 的私有直接子目录。两次独立构建和验证成功后替换其中同名的 SMCBatteryManager.kext。签名为 ad hoc。复现范围限同一工具链与 SDK。

源码树按相对路径排序，逐项拼入 UTF-8 路径、NUL 与文件 SHA-256 原始字节后计算整体 SHA-256。零上下文补丁需用 git apply --check --unidiff-zero，必须先验证源码树和补丁。脚本还会验证五个修改后文件的 SHA-256，防止错位应用。验证覆盖 x86_64、KEXTBUNDLE、_kmod_info、动态库、plist、签名、锁定的两组导入与签名后 Mach-O 双构建哈希。未验证全部内核 KPI 或加载兼容性。

## 行为与验收边界

- 在容量差回推电流前记录 _BST 速率有效性。无有效实测速率时，剩余时间和充电中的充满时间用 0xFFFF 表示未知。保留零容量启动保护、低容量判定及有效硬件时间。4840 mAh / 0 mA 不再截断为 28256 分钟。
- ACID 八字节清零，ACIN、ACEN 继续报告实际连接状态。CHBV 每次采样从零开始，只有 CBIS 声明支持且 CBSS 给出有效电压才更新。Big Sur 及以上按 batCount 注册从 BC1V 开始的键，值为零。Tahoe 未找到 BNCB 时按 BC4V 到 BC1V 的键是否存在判断电芯数，缺键会导致 BatteryInstalled=No。四个 SMBus 电芯命令仍以成功状态返回两字节零，零表示无数据。
- Tahoe 25G342 的 AppleSmartBatteryManager 静态依据包括 smcKeysToDictionary（0x5848）、零功率跳过 AdapterWattage（0x8F81–0x8F99）、CHBV（0x12433）和 BC1V（0x133B9）。静态检查无法证明真机不会重试或展示零电压。

单轮高风险只读终审核对模块入口及匹配、锁与空指针、单位换算与哨兵、四个读字命令的状态及长度、AC 接入独立性、补丁和导入锁。经授权部署后再核对 AppleSmartBattery 匹配、插拔电源、电量及充放电状态、零电流、低电量、睡醒恢复和 SMBus 重试日志。尚无白果实机对照。
