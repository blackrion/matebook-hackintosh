# 显示覆盖与 CPU 工具核查

## EDO142 板级来源与验收（2026-12-24）

采用 25G342 现场配置作为本机可复现基线。运行 `python3 -B matebook14-native/board/flmh-2024/display/generate.py` 输出 XML 至标准输出。生成器不读现场。生成结果、入库目标和下述现场文件逐字节相同。verify.py 通过 unittest discover 执行 test_suite.py 的 test_display，检查生成一致性、固定散列、身份、分组和大端记录。drift.py 另比对现场散列。本轮无需同步系统。

- 本机 ioreg 的 IODisplayEDID 共 256 字节，两块的字节和模 256 均为 0。偏移 8 的 14 8f 42 01 指向 EDO 0x142，名称 EDO142，型号 DP401-SV3。基础块 30×20 cm，DisplayID 0x21 块载荷开头 b8 0b d0 07 40 0b 80 07 对应 300×200 mm、2880×1920，约 14.2 英寸。0x22 块首时序 798720000 / (2880+370) / (1920+128) = 120 Hz。
- CGDisplayScreenSize 返回 300.11×200.07 mm，物理密度约 9.60 px/mm。两版均无物理尺寸覆盖。10.0699301 是沿用的缩放目标，不能用来反算屏幕尺寸或证明默认档位。名称沿用现场 OLED 标识，Retina 仅为显示文案。
- CGDisplayCopyDisplayMode 当前 1536×1024 → 3072×2048，120 Hz。CGDisplayCopyAllDisplayModes 加 kCGDisplayShowDuplicateLowResolutionModes 后去重，2× 档有 1440×960、1536×1024、1680×1120、1728×1152，均为 120 Hz。前者正好对应面板原生像素。另有 1× 2880×1920、3072×2048。现场 2560×1706 对应 1280×853，未枚举到，保留原始请求，不计入可用档位。
- 选现场版的依据是已观测的四个 3:2 双倍档位，尤其旧表缺少 1680×1120。旧版另有 1664×1110、1152×768 和高度不同的 1280×854。未部署旧版做 A/B，无法把模式可用性单独归因于某个私有标志或 ppmm。未切换模式、验证像素或休眠唤醒，也无白果对照。后续若有漂移，先备份现场文件及权限并核对面板身份，单独审批后才可替换，注销重新登录后复测，异常则恢复原文件和权限再登录。
- 根仓门禁与锁对齐复核（2026-12-24，Issue #12）：根目录 [`.github/workflows/ci.yml`](../../.github/workflows/ci.yml) 已接入离线 `verify.py`、77 项 ASAN 宿主单测与 5 Kext/用户态矩阵；只读复核本机 `/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-148f/DisplayProductID-142` 与仓内 `DisplayProductID-142.plist` 保持逐字节一致（`69929ed1...`，`drift.py` 报告 `[match]`；系统不存在 `DisplayVendorID-1414` 目录，EDO 实际厂商号为 `0x148f`）；同步将 `dependencies.lock.json` 中 `Lilu`（`1.7.2`）与 `VirtualSMC`（`1.3.8`）对齐至本机及 `battery/lock.json`，消除 `drift.py` 版本漂移。

## EDO142 历史差异（更新前）

2026-12-23 只读检查 /Library/Displays/Contents/Resources/Overrides/DisplayVendorID-148f/DisplayProductID-142。两份文件的厂商和产品编号均为 5263、322。现场 SHA-256 为 `69929ed19a09c83e70571a55cffe258008f55a44d6c99a788bd2143cb6a04970`。

| 字段 | 现场 | 旧板级基线 |
| --- | --- | --- |
| IntelXeHiDPI | true | 无 |
| target-default-ppmm | 10.0699301 | 无 |
| DisplayProductName | Built-In Retina OLED Display | Color LCD |
| scale-resolutions | 5 个尺寸，按编码分 4 组，共 20 项 | 6 个逻辑尺寸，各 3 项，共 18 项 |

将 data 按大端 uint32 解码。现场每组依次为 2560×1706、2880×1920、3072×2048、3360×2240、3456×2304。四组尾部分别为空、(1, 0x00200000)、(1)、(9, 0x00A00000)。基线逻辑尺寸为 1728×1152、1664×1110、1536×1024、1440×960、1280×854、1152×768，每个尺寸包含一条逻辑及两条双倍记录。

IntelXe 的 release/templates/hidpi.sh 第 69–112 行按同样的四组格式写入，ppmm 常量也吻合。但 on() 新建 plist 时没有写产品名。对 2880×1920 面板按 4/5、3/4、2/3、5/8、1/2 向下取偶再翻倍，限幅前依次为 4608×3072、4320×2880、3840×2560、3600×2400、2880×1920。限幅只能删项，无法生成现场列表。因此现场符合 IntelXe 风格的定制文件，排除当前通用脚本直接原样输出。标记不能证明最后写入者，也无法区分定制生成和事后修改。未找到对应写入日志或完全匹配的生成源码。

冻结仓 1f898e5 的 subsystems/display-kms/patches/DisplayProductID-142.plist Git 对象与更新前板级文件 SHA-256 均为 `c53361482c7314e4f8faccd202a04e88632bd273dc2e0484d6bb4ab3e0c86fb4`。该历史文件也无法直接解释现场值。当时保留旧基线和哈希门禁。调整前须单独复核 120 Hz 模式、缩放、像素和唤醒，不因现场漂移自动覆盖任一侧。

## 从仓库根目录替换 mtl-cpu

- 默认或 status 改用 `python3 -B matebook14-native/tools/cpu_status.py`。保留五项 sysctl，用当前 IODeviceTree 列出 CPU 与 APIC，检查唯一性和数量。旧 hwloc 在本机报告 cpukinds 错误并长时间未返回。新命令不推断 SMT 或核心类别。
- full 和 one-ui 原来调用外部 mtl-placement，把 CSV 交给固定路径 mtl-scheduler-lab/report.py，按四轮 workers、APIC、SMT 和 UI/BG 命中率汇总。主线 `./hacktion bench scheduler` 用快速 QoS 探针，完整采样用 `python3 -B matebook14-native/tools/perf-suite/scheduler_qos_bench.py --json`。两者用于新评测，无法复现旧 CSV 或单 UI 负载，历史结果应分组保存。
- trace 用 xctrace Time Profiler 录制 3 秒 one-ui。power 用特权 powermetrics 采三次 CPU 和热数据。两项没有同义只读替代。保留外部入口供历史复现，勿将整条命令直接别名到主线。此次未运行采样、录制或特权命令。
