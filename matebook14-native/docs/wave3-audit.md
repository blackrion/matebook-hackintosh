# 显示覆盖与 CPU 工具核查

## EDO142

2026-12-23 只读检查 /Library/Displays/Contents/Resources/Overrides/DisplayVendorID-148f/DisplayProductID-142。两份文件的厂商和产品编号均为 5263、322。现场 SHA-256 为 `69929ed19a09c83e70571a55cffe258008f55a44d6c99a788bd2143cb6a04970`。

| 字段 | 现场 | [板级基线](../board/flmh-2024/display/DisplayProductID-142.plist) |
| --- | --- | --- |
| IntelXeHiDPI | true | 无 |
| target-default-ppmm | 10.0699301 | 无 |
| DisplayProductName | Built-In Retina OLED Display | Color LCD |
| scale-resolutions | 5 个尺寸，按编码分 4 组，共 20 项 | 6 个逻辑尺寸，各 3 项，共 18 项 |

将 data 按大端 uint32 解码。现场每组依次为 2560×1706、2880×1920、3072×2048、3360×2240、3456×2304。四组尾部分别为空、(1, 0x00200000)、(1)、(9, 0x00A00000)。基线逻辑尺寸为 1728×1152、1664×1110、1536×1024、1440×960、1280×854、1152×768，每个尺寸包含一条逻辑及两条双倍记录。

IntelXe 的 release/templates/hidpi.sh 第 69–112 行按同样的四组格式写入，ppmm 常量也吻合。但 on() 新建 plist 时没有写产品名。对 2880×1920 面板按 4/5、3/4、2/3、5/8、1/2 向下取偶再翻倍，限幅前依次为 4608×3072、4320×2880、3840×2560、3600×2400、2880×1920。限幅只能删项，无法生成现场列表。因此现场符合 IntelXe 风格的定制文件，排除当前通用脚本直接原样输出。标记不能证明最后写入者，也无法区分定制生成和事后修改。未找到对应写入日志或完全匹配的生成源码。

冻结仓 1f898e5 的 subsystems/display-kms/patches/DisplayProductID-142.plist Git 对象与当前板级文件 SHA-256 均为 `c53361482c7314e4f8faccd202a04e88632bd273dc2e0484d6bb4ab3e0c86fb4`。该历史文件也无法直接解释现场值。保留现有板级基线和哈希门禁。调整前须单独复核 120 Hz 模式、缩放、像素和唤醒，不因现场漂移自动覆盖任一侧。

## 从仓库根目录替换 mtl-cpu

- 默认或 status 改用 `python3 -B matebook14-native/tools/cpu_status.py`。保留五项 sysctl，用当前 IODeviceTree 列出 CPU 与 APIC，检查唯一性和数量。旧 hwloc 在本机报告 cpukinds 错误并长时间未返回。新命令不推断 SMT 或核心类别。
- full 和 one-ui 原来调用外部 mtl-placement，把 CSV 交给固定路径 mtl-scheduler-lab/report.py，按四轮 workers、APIC、SMT 和 UI/BG 命中率汇总。主线 `./hacktion bench scheduler` 用快速 QoS 探针，完整采样用 `python3 -B matebook14-native/tools/perf-suite/scheduler_qos_bench.py --json`。两者用于新评测，无法复现旧 CSV 或单 UI 负载，历史结果应分组保存。
- trace 用 xctrace Time Profiler 录制 3 秒 one-ui。power 用特权 powermetrics 采三次 CPU 和热数据。两项没有同义只读替代。保留外部入口供历史复现，勿将整条命令直接别名到主线。此次未运行采样、录制或特权命令。
