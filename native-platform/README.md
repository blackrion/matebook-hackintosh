# FLMH 整机审计与分档隔离实验

[整机路线图](../docs/native-macos-roadmap.md)规定的平台工作与图形、媒体并行。Tier 表示实验包覆盖范围，D6 和 Stage 3h / 4f / 5d / 6d 是本模块历史编号。核对每次启动的构建和实际绑定后，再比较调度、音频、输入、网络、存储及睡醒表现。16 线程是既有样本，需用固件表、APIC 和 CPUID 核实 125H 的 14 核 18 线程拓扑及 LP-E 状态。

在仓库根运行 `native-platform/acceptance/verify_six_pillars_live.py` 查看六项静默快照，加 `--json` 读取详细观测、采集异常和待验证范围。只读默认 CoreAudio 端点，不启流。CPU 用现有 16 线程 mach_absolute_time 抽样检查当前唤醒窗口。Wi-Fi 速率来自 CoreWLAN。媒体审查仅验证最新临时包，另列注册表公布状态。ok 表示本轮观测符合检查条件，check 包含退化或缺失。退出码表示快照程序是否成功运行，未作白果签收。

将两次静默快照分别保存为 JSON，执行
`python3 -B native-platform/acceptance/compare_six_pillars.py before.json after.json --json`。
退出码 0 表示没有新增告警，1 表示退化、配置漂移、数据丢失或计数器重置，2 表示输入无效。
`pending` 保留当前仍为 check 的标尺。跨启动时变化的累计计数不计算增量。
温度和风扇上升、Wi-Fi 链路降速都按单次变化提示，需要同负载复测。
CoreWLAN 的 PHY 6 表示 802.11ax。CoreAudio 默认输入与输出分别列出采样率、缓冲帧数、安全偏移和设备延迟，缺失值为 null。
`scripts/bench_toolchain.py --summary` 实跑门禁，另列当前工作树最近一次全检报告中的 Clang SA 状态与时间。工作树有改动时门禁会按影响范围构建。

`native-platform/flmh-trim/build.sh --fast` 只验证 START=1、ASan/UBSan、签名和 KDK ABI，不发布审查包。无参构建保留双模式、TSan、leaks 和 SHA-256 校验。

编译默认使用可用的 ccache，设置 `HACKTION_NO_CCACHE=1` 可关闭。并行度默认取活跃逻辑核数，最多 8 项，可用 `HACKTION_JOBS` 调低。

在仓库根执行 `native-platform/scripts/run_platform_audit.sh`。依赖本机 Python 3、Xcode 命令行工具及 FLMH 只读 sysctl。每次打印私有目录 `/tmp/native-platform-audit/run.XXXXXXXX`。先取 counters，再跑遗留资产门禁和离线测试，随后生成 power.json、hardware.json、ledger.json。两次 IORegistry 枚举有时间差，热插拔时重采。原始注册表不落盘。报告含本机设备和阻睡进程名，分享前脱敏。无需提权，不触发睡眠、不启停音频流、不部署。MIT 许可。

[25G342 原生电源与调度实证](docs/NATIVE_POWER_SCHED_25G342.md) 记录 KDK、实机观测、历史基线和未证实项。

## Phase D6 · 重建审查包与核对独立测试盘

在仓库根运行，需 25G342 x86_64、匹配 KDK、Xcode 和 iasl。重启后按需选一条。

```sh
native-platform/scripts/stage_all_tiers.sh --tier 1
native-platform/scripts/stage_all_tiers.sh --tier 2
native-platform/scripts/stage_all_tiers.sh --tier 3
native-platform/scripts/stage_all_tiers.sh --tier all
```

已完成各模块构建时可用 `stage_all_tiers.sh --assemble-only --tier all` 复用现有隔离包，保留签名、ABI、诊断键和 SHA-256 检查。该模式不保证包与当前源码同版。总检逐档比对隔离包清单摘要与实际复制文件的 SHA-256，Tier 3 还核对最新媒体包。旧包不一致会失败。Tier 2/3 配置审计拒绝 Apple NVRAM Add 里残留的 -flmhpm、flmhpmepp、flmhpmeppbat，无法据此判断实际启动参数。

数字仅总装所选档，`all` 共享各模块构建并依次总装三档。Tier 1 重建输入，Tier 2 增加平台，Tier 3 再构建图形及离线媒体，关闭 XE_METAL_LIVE。输入、平台和图形的默认包保持 START=0，START=1 仅进入独立的 `-isolated` 目录。总装输出到 `/tmp/native-tierN-usb-stage/`。命令失败即停止，旧包可能仍在。仅在成功后按对应审查单手动核对测试盘。脚本不提权、不查找或挂载卷、不写 EFI。

手动编辑后显式指定同一测试盘的配置和 OC 目录。下例的路径须换成实际路径。

```sh
oc=/path/to/EFI/OC
python3 -B -Werror native-platform/usb_manifest/audit_oc_config.py \
  --tier 2 --config "$oc/config.plist" --efi-root "$oc" \
  --stage-dir /tmp/native-tier2-usb-stage
```

标准输出为 JSON，标准错误为逐项清单（终端红绿显示）。退出码 0 表示离线检查通过，1 表示拒绝，2 表示参数错误。审计器只读，核对审查包 SHA256SUMS、四表、八张停用表、启用项路径和 BundleID、嵌套冲突、非 Apple 依赖先后顺序，以及原生 Kext 的清单顺序、Info.plist 与可执行文件散列。目标和保留驱动须适用 Darwin 25.6.0 x86_64。

- Tier 1 停用 VoodooI2C、VoodooInput、VoodooPS2 系列，保留 FLMHPlatform、IntelXe、IntelXeFB。
- Tier 2 保留现役双图形，停用旧 FLMHPlatform，按开机验收规则同时排除 VoodooGPIO。
- Tier 3 再排除 IntelXe、IntelXeFB、NMX 和 NVRM 系列。即使通过也会提示未签收。

同目录散列只证明一致性。仍须使用同版 ocvalidate，核实固件重命名、设备所有权、备份和救援盘。审计不验证系统信任、实际加载、显示或睡醒。

## Phase D4 · 三档实测导航

| 档位 | 仓库根入口 | 验收边界 |
|---|---|---|
| Tier 1 输入 | `python3 -B -Werror native-platform/usb_manifest/stage_tier1_usb.py` | 同四表先验原输入，再替换双输入。保留现役平台与图形。开机后运行下方只读验收，另测手势、松键和睡醒。 |
| Tier 2 平台 | `python3 -B -Werror native-platform/usb_manifest/stage_tier2_usb.py` | Tier 1 通过后独立替换 FLMHPlatform，复测输入、图形与板级读数。 |
| Tier 3 图形与媒体 | `python3 -B -Werror native-platform/usb_manifest/stage_tier3_usb.py` | 仅独立测试盘离线审查。资源移交、真 10-bit 120 Hz、跨进程 IOSurface、Metal 像素、沙盒 VideoToolbox 冷启与长稳均待实机验证。 |

Tier 1 开机进桌面后在仓库根执行下列命令。无需提权，终端报告走 stderr，JSON 走 stdout，可由调用方重定向。脚本不保存原始注册表。

```sh
python3 -B -Werror native-platform/acceptance/verify_tier1_live.py
```

- `PASS` 返回 0，`FAIL` 返回 1，检出旧输入包优先返回 `LEGACY_BOOT_DETECTED` 和 2。双驱也算残留。要求同一链的 FLMHDiag 已 streaming，FLMHStats 有 Feature 协商、打字抑制与超时计数，无解码和投递失败。检查同一 LPSS 链的 1452:641、Apple 接管、11760×6959、Feature 描述符和错误字段。下游属性不能证明每笔总线事务成功。
- 逐个按下、松开 Fn 组合后重跑，附操作顺序回传 FLMHUnknownScans。累计数后是最近 32 项，按时间还原，保留 E0 和断码。已映射键和独立 EC 事件不会入环。未知码本身不判失败。
- 电池、USB、内屏、音频节点只能证明枚举，不能确认加载了哪四张表。图形要求现役双包与服务同时在线。比较至少 2 秒内的故障、复位、看门狗计数与分发掩码，缺失或变化均失败。不能排除采样前的故障或同一掩码位重复触发。
- Tier 2 只读使用 `/tmp/native-platform-usb-stage-isolated/`。缺包时另行运行 `FLMH_STAGE_ALLOW_START=1 native-platform/flmh-trim/build.sh`。总装器复用四表及双输入核验，另查平台签名、匹配表、START=1 指令与 KDK ABI。审阅 `/tmp/native-tier2-usb-stage/` 下的 TIER2_MANIFEST.json、TIER2_OPENCORE_CHANGES.md 和 SHA256SUMS。按审查单核对旧平台停用、BTMP 缺失、双风扇、背光和 EPP。默认 START=0 包保持独立。

## Tier 2 / Tier 3 开机只读验收

在仓库根按本次启动档位选一条。无需 sudo，不调用 counters，不切换背光或供电。沿用 Tier 1 的 JSON、stderr 和退出码，旧驱动残留优先返回 2。

```sh
python3 -B -Werror native-platform/acceptance/verify_tier2_live.py
python3 -B -Werror native-platform/acceptance/verify_tier3_live.py
```

- Tier 2 复查 Tier 1 输入、核心设备与现役图形，禁止旧平台及 VoodooGPIO 并存。隔离版新发布 CPUIDPCores、CPUIDECores、CPUIDThreads、HWPVerified、ExternalConnected。核对 4P+8E/16T、供电提供者、ObservedEPP 和必需的 FLMHPlatformDiag。只读探测全核 HWP，不能区分 E 与 LP-E。PackageThermalDelta 是距 TCC 的温差。四表无 BTMP 时电池温度缺失或 0xffffffff 标为 `expected_absent_without_btmp`。分别在背光 0/1/2、插拔电源、睡醒后重跑，单次快照只检查当前档。
- Tier 3 沿用输入和平台检查，要求旧图形退场。要求服务自身的 XeGraphicsDiag 与 XeFramebufferDiag 处于在线或成功恢复状态，核对双域握手、IRQ、GOP、绑定与 VBL。两个服务都发布 XeCounters，报告中帧缓冲组标为 FbCounters。检查各九项齐全及累计故障为零。只读探针用 clang 在临时目录编译，核对内屏挂接、CoreGraphics 2880×1920、120±0.1 Hz、RGB/BGR 10-bit 编码及默认 Metal 设备 registryID 与 XeGraphics 一致。不提交工作负载。快照不能证明物理链路色深、计数器事件覆盖、Metal 渲染或 VideoToolbox 硬解。
- 在仓库根运行 `python3 -B -Werror -m unittest discover -s native-platform`。总装夹具替代签名、ABI 和编译步骤，只验证组装流程与拒绝条件。

## Tier 3 离线总装

**未签收，严禁用于主系统 EFI。XeGraphics / XeFramebuffer 未实机冷启签收，WebKit GPUProcess 沙盒与 VDBOX DW51 仍待验证。**

只读校验 `/tmp/native-{input,platform,kext}-usb-stage-isolated/` 和 `/tmp/native-media-usb-stage/` 最新的 `review.*`。缺包、散列错误、START 不符、重复 Bundle ID、未闭合或循环依赖均阻断发布。平台默认包用 `native-platform/flmh-trim/build.sh` 刷新，隔离包加 `FLMH_STAGE_ALLOW_START=1`。默认 START=0 总检与独立实验分开。

固定输出 `/tmp/native-tier3-usb-stage/`。核对 TIER3_OPENCORE_CHANGES.md、TIER3_MANIFEST.json 和 SHA256SUMS。ACPI/ 含四表，Kexts/ 含五个 START=1 驱动，Bundles/ 含 XeMTLDriver 和 XeVADriver，仅供离线审阅。不会生成完整 EFI、安装插件或写入启动盘。重新总装失败时既有目录仍为旧包。

## Tier 1 离线总装

在仓库根执行 `python3 -B -Werror native-platform/usb_manifest/stage_tier1_usb.py`。固定输出到 `/tmp/native-tier1-usb-stage/`，不接收目标路径。缺少隔离输入包时先执行 `FLMH_STAGE_ALLOW_START=1 native-input/scripts/stage_usb_input.sh`。既有审查目录在成功复核新包后移入同级私有备份目录。

- 两次独立 iasl 编译比对四表 SHA-256，检查 ACPI 长度、签名和校验和。只读校验隔离输入包完整清单，再复查副本、严格签名、25G342 KDK、START=1 导入和虚表。触控板 383/383、键盘 382/382，各自核对 328 + 266 槽。临时签名与同目录哈希只证明一致性，不能证明来源或系统信任。
- 审阅 TIER1_OPENCORE_CHANGES.md、TIER1_MANIFEST.json 和 SHA256SUMS。只包含 ACPI/ 与 Kexts/ 增量，不生成 EFI 或 config.plist。保留现役 IntelXe、IntelXeFB、FLMHPlatform。要归因于输入组，先取得相同四表下原输入栈基线。停用八张 C 类候选会影响唤醒、温度、时钟等，禁止把同时删表换驱动的结果归因于单项。
- D2 本机离线验证覆盖平台 58 项与仓库 7 项。全栈总检仍只接受默认 START=0 包，独立总装器另验 START=1。没有试启动、写真实 EC、验证触控手势或实际睡醒。

### Tier 2 板级接口与证据

仅 START=1 编入 ACPI 后端。依据仓内 FLMHPlatform.cpp 的 flmhReadBattery、queryFan、flmhKeyboard，键盘协议头和 SSDT-BTMP.dsl。IOACPIPlane 只读确认本机 _SB/PC00/LPCB@1f0000/HWEC/BAT0 (PNP0C0A) 与 _SB/WMI1 (PNP0C14)。未调用本机 WMAA。无寄存器直访，无风扇控制，不链接旧驱动。

- 启动、供电通知与唤醒采样，睡眠和停止清空。IORegistry 的 BatteryDeciKelvin、Fan0RPM、Fan1RPM、KeyboardBacklightLevel 用 0xffffffff 表示无效，静止风扇可为 0。BAT0 仅在 CBIS 返回 0x810000 时读取 CBSS 单元素包，接受 2331–3731，单位仍待物理校验。Tier 1 排除 BTMP，缺方法时温度不可用。双风扇使用 WMI1.WMAA 的 02 08 加索引，只接受有效缓冲响应。
- 管理员通过 setProperties 单字段 KeyboardBacklightLevel 请求 0/1/2。WMAA 02 06 读回 0/50/100%，02 07 写入 0/2/4，先查询、后写入并读回。睡前保存最近一次已确认的有效值，唤醒重新查询，仅差异时尝试恢复一次。BacklightRestoreFailed 指示恢复失败。未验证固件响应、PM 回调耗时、物理亮度与系统 HID 调光。与旧背光或 EPP 写入方无法隔离时停止 Tier 2。
- 主机替身执行 100 轮 ACPI 故障注入，覆盖传输失败、异常状态、读回不符、越界和睡醒恢复。生产 ACPI 解析器接入主机对象替身，覆盖缺方法、错类型、超时及失败响应释放。真实 AML 与管理员权限检查仍待上机。

## Phase D1 · 原生平台与分阶段隔离清单

本节命令从仓库根执行。只生成临时审阅材料。禁止据此引导或撤掉现役 FLMHPlatform。

```sh
native-platform/flmh-trim/build.sh
FLMH_STAGE_ALLOW_START=1 native-platform/flmh-trim/build.sh
python3 -B -Werror native-platform/power/blockers.py
python3 -B -Werror native-platform/usb_manifest/boot_plan.py
python3 -B -Werror -m unittest discover -s native-platform
python3 -B -Werror -m unittest matebook14-native/tests/test_references.py matebook14-native/tests/test_asset_hygiene.py
native-platform/scripts/verify_native_all.sh
```

### 2026-12-28 本机 25G342 离线结果

| FLMH_NATIVE_ALLOW_START | x86_64 MH_KEXT_BUNDLE 导入匹配 | 主类虚表重定位槽 / 纯虚引用 | ASan + UBSan、独立 TSan | leaks |
|---|---:|---:|---|---|
| 0 默认拒绝 | 288/288 | 266 / 0 | 通过 | 0 字节 |
| 1 隔离实验 | 314/314 | 266 / 0 | 通过 | 0 字节 |

每次用 Xcode SDK 内核头及 `-Wall -Wextra -Werror` 构建、临时签名并严格验证两个模式。默认只发布到 `/tmp/native-platform-usb-stage/`。显式指定 `FLMH_STAGE_ALLOW_START=1` 只更新 `/tmp/native-platform-usb-stage-isolated/`。各自含 REVIEW.txt 和 SHA256SUMS，既有目录留存备份。总检只接收默认包，复查拒绝启动桩和无 WRMSR。禁止据此部署。

默认 KDK 为 `/Library/Developer/KDKs/KDK_26.7.3_25G342.kdk`，可用 `FLMH_OFFLINE_KDK` 指向同构副本。内核符号须同时属于 kernel 导出与声明的 KPI 集合，ACPI 符号另查 IOACPIFamily 1.4 导出。逐槽比对 KDK IOService 方法、派生类覆盖和重定位，检查纯虚引用。实验包额外依赖 `com.apple.kpi.unsupported` 的 cpu_number、mp_rendezvous_no_intrs 和 rdmsr_carefully。离线检查不能证明系统信任或运行时 ABI。

- 独立匹配类别绑定 IOPMPowerSource，要求 Manufacturer=HUAWEI、DeviceName=FLMH-BAT。只读采样确认本机这两个字段和 ExternalConnected，原始 CPUID 单核样本签名为 0xA06A4。逐核要求 GenuineIntel、06_AA、125H 品牌、混合核心及 HWP/EPP 特性。用 1AH 核类型与 1FH SMT 层、x2APIC ID 校验 4 对 P 线程和 8 个单线程 E 类核。0x20 本身无法区分 LP-E，仍需实机核对固件拓扑。
- 启动、供电切换、唤醒时逐核检查 0x770、0x771 与 0x774。25G342 的 kernel 含 wrmsr_carefully，但 KPI 和 BootKC 未向此驱动提供该写接口。两个产物都禁止裸 RDMSR/WRMSR，隔离包只用 rdmsr_carefully。HWPVerified 表示拓扑和逐核读取成功。ObservedEPP 为逻辑 CPU 0 的请求字段，256 无效。驱动和模拟后端都不提供 MSR 写接口。
- 供电或设备标识晚到时等待通知重新检查，不阻塞匹配。独立线程合并采样，睡眠与停止使旧结果失效。线程退出时释放服务引用。系统同步 AML 接口没有可取消的超时参数，返回超时后本批停止求值。若固件永不返回，线程及其服务引用仍会保留。背光请求与采样互斥。

### Tier 2 冷启诊断

运行 `ioreg -r -n FLMHPlatformNative -lw0`。在服务存续期间，`FLMHPlatformDiag` 整体替换，内容相同时复用。服务匹配失败或卸载后该节点不可见。供电、睡醒和键盘操作后读取，采样未完成时稍后复核。

- `step` 依次为 1 启动、2 供电通知、3 睡眠、4 唤醒、5 背光、6 停止、7 启动失败。`wake_count` 只计睡到醒。`ac_power` 取 0 电池、1 交流、2 未知。`package_epp_mask` 的位 i 表示 CPU i 委托包控制 EPP。
- `cpuid_model` 为 0xaa，`core_topology` 从高至低按字节打包 P、E、线程数，预期 0x040810。`hwp_enabled` 要求全核 PM_ENABLE 确认。`epp_before/after` 来自逻辑 CPU 0 同一次读取，逐核结论见 HWPVerified。`pkg_temp_c` 取 0x1a2[23:16] 减 0x1b1[22:16]，仅为寄存器估算，EPP 和温度未知为 256。睡眠或供电未知时保留最近探测值。
- `acpi_temp_ok/acpi_fan_ok/acpi_kbd_bl_ok` 分别表示电池温度、双风扇和背光读数有效。`kbd_bl_level` 未知为 0xffffffff。`acpi_error` 按位记录缺设备或方法 1、响应类型或长度错误 2、超时 4、传输失败 8。
- `failure` 低四位为 0 正常、1 身份或拓扑、2 HWP 探测。附加位为 16 供电未知、32 电池温度缺失、64 风扇异常、128 背光异常、256 背光恢复失败、512 启动失败、1024 等待首次采样、2048 包温度无效。`last_failure` 保存最近非等待故障。四表缺 BTMP 可接受单独的 32，错类型和超时仍阻断验收。

### 深睡观察和隔离准入

`PC_BLOCKERS.{json,md}` 和 `NATIVE_USB_BOOT_PLAN.{json,md}` 输出到 `/tmp/native-platform-audit/`。采集子进程使用绝对路径和空搜索目录。默认只读执行 `pmset -g assertions`、`-g batt` 和 `-g custom`，可用 `--history run.NAME` 单独读取历史策略与断言。历史模式的设备和计数器仍为当前窗口。

- A · 22:34 实测 AC，3 个 caffeinate PID 共 7 条断言。powerd、coreaudiod、WindowServer 分列。两种供电配置均为 sleep=0，custom 未报告 SleepDisabled，保留 null。
- B · PSR2 ready=1、active=0，PSR requested=0、DC requested=0、DC5 count=0，未暴露 DC6 计数，FBC=0。
- C · IORegistry 有 3 条活动 USB 驱动断言，不能据此判定具体设备阻止包深度驻留。
- D · 约 5 秒普通负载窗口 PC2/3/6/7/8/9/10 增量均为 0。未移除断言、断开设备或改变系统策略，无法划分各因素贡献。

四表独立编译闭合，排除 8 表，固件接口未验。27 项中 11 项接管后停用、9 项保留必要适配、7 项需独立对照。D1 历史平台单测 46/46，仓库门禁 7/7。

## 可选存储和线程响应基准

在 acceptance 目录执行 `python3 -B -Werror collect_baseline.py --response-bench --workload response > candidate.json`，需要 Clang。白果端用相同选项，按下文 mac 模式比较。旧报告可省略 response_bench，默认不跑负载。

- F_NOCACHE 临时文件在 /tmp 创建后立即解除目录链接，写入 12 × 1 MiB，计入 fsync，再顺序读回，最后串行随机读 128 × 4 KiB。测量包含文件系统开销。用 df 的设备名与 IORegistry 控制器子树核对介质。
- 两档 pthread QoS 分别核对请求值，统计 128 次 nanosleep 超出 1 ms 的时间，再跑 4096 次信号量往返。计时器合并、主线程和系统负载都会影响结果。未测 P/E 核落点。
- 本机 25G342、AC、dualq、12 物理核 / 16 线程，两轮普通桌面样本如下。复测期间有离线检查并发。没有实体白果参照，不能据此给出性能达标结论。

| 指标 | 首轮 | 复测 |
|---|---:|---:|
| SN740 顺序读 / 写 MiB/s | 3012.77 / 2697.58 | 2156.33 / 1415.15 |
| 4 KiB 随机读 p50 / p95 µs | 58.42 / 99.24 | 99.74 / 195.85 |
| User Interactive 超时 p50 / p95 µs | 285 / 514 | 480 / 672 |
| Background 超时 p50 / p95 µs | 62378 / 63967 | 62291 / 69005 |
| User Interactive / Background 往返每秒 | 200170 / 72082 | 75364 / 43373 |

## 静音时钟和 I/O 健康

完整审计在当次私有目录生成以下文件。实时采样依次进行，各报告时间窗独立。

- `audio_bench.json` 来自 [C11 探针](audio/audio_bench.c)。枚举全体 HAL 设备，按输入、输出列出安全偏移、设备延迟及各流延迟，单位均为帧。空流列表表示该方向没有流。缓冲区时长为 buffer_frames / sample_hz 秒，不能据此推导物理端到端延迟。所有设备共享约 3 秒的 overload 监听窗口，注册失败时事件数为 null。只在 running_any 为 1 时每约 100 ms 查询设备时间，按最后连续有效段的样本帧增量与主机时间增量计算相对标称频率的 ppm。时钟读取失败、时间倒退时重建窗口，端点频率变化或样本不足时漂移为 null。clock_status 为末次运行状态下的 OSStatus，1937010544 对应 stop。全程不开流。静默窗口没有 overload 不能证明负载下实时性。基线收集器通过 `--audio-bench` 将该报告作为 schema v1 的可选字段一起校验，旧基线仍可读取。
- `io.json` 可单独用 `python3 -B -Werror native-platform/io/io_probe.py` 生成到标准输出。按 bundle ID 区分 Apple、第三方与未知来源。NVMe 按唯一型号关联控制器，SMART 只记系统暴露的状态。Wi-Fi 按接口关联系统报告，tx_mbps 和驱动 io_link_bps 分列。蓝牙连接指 HCI 传输状态。亮度请求、原始回读与系统滑块分列，不能直接换算尼特。摄像头仅查枚举，环境光仅查已发布属性。缺值保留 null，工具异常见 errors。原始注册表、无线网络名和序列号不写入该报告。

## 五模块离线总检

先用 `python3 -B scripts/gen_native_cdb.py` 生成本工作树的编译数据库。备齐默认包和隔离包后，用 `native-platform/scripts/stage_all_tiers.sh --assemble-only --tier all` 在 /tmp 组装三档审查包，再执行 `native-platform/scripts/verify_native_all.sh`。

总检并行检查五模块源码和许可、默认包、平台单测、四表、总装、蓝图、CDB 新鲜度、严格 AST lint 和 Clang SA。它还按三档清单在临时目录模拟 OpenCore 配置，核对文件摘要和加载顺序。保留的驱动用占位文件模拟，Tier 2E 额外核对 IntelHybridCores、S0ixStandby 保留，CPUFriend、其数据提供者、NVMeFix 和 CpuTscSync 退场。结果原子写入 `/tmp/native-platform-audit/FULL_NATIVE_STATUS.json`。模拟不访问真实 EFI，也不证明启动或时钟稳定性。

提交前可用 `./hacktion native --gate`，加 `--json` 后标准输出只含结构化结果。依次检查 CDB、严格 AST、变更模块的编译和测试，最后对受 C 系列源码或头文件变动影响的模块执行严格静态分析。干净工作树跳过编译与静态分析。数据库过期时门禁直接失败。默认严格分析覆盖内核、ObjC、VDBOX 和调度器。门禁遇到 Metal 源码变更时额外指定 `--module native-metal`，扫描该模块的 C 文件。

- 只有五模块和四包全部通过且完成 KDK 检查才返回 0 并设置 `offline_ready=true`。受限模式 `FLMH_SOURCE_ONLY=1` 仅对照源码 plist，无法通过完整验收。缺包、损坏、超时和安全门禁失败均返回非零。始终记录 `live_boot_verified=false`。
- Stage 3h 本机总检通过。Metal 为源码模块，媒体为用户态包。图形、输入和平台共五个 Kext 均默认拒绝启动。临时签名与同目录 SHA256SUMS 只能证明离线一致性。
- 输入包必须同时包含 FLMHTouchpad 和 FLMHKeyboard，首行两个独立宏都为 0。检查触控板、LPSS 和键盘的拒绝启动桩，并在临时目录复用 native-input 的 25G342 校验器复查实际签名副本的导入、声明接口与虚表。平台复查双模式记录和禁用版二进制，图形复查两个禁用桩。

### Stage 3h 独立 U 盘蓝图

总检包含限时 180 秒的蓝图检查。也可单独运行 `python3 -B -Werror native-platform/usb_manifest/oc_patch_plan.py`。输出为 `/tmp/native-platform-audit/OC_NATIVE_USB_DIFF.json` 与同名 Markdown。只读取仓内清单、预检包和校验所需的系统及 KDK 元数据，不探测 EFI，不生成 config.plist。

四张保留表按提供方优先排序，八张 C 类表列为停用候选。11 个 A 类旧 ID 须待对应功能接管后再停用。保留 B 类 FLMHPlatform 的板级职责。五个 Kext 的声明依赖均来自 Apple，独立项依次为 XeGraphics、XeFramebuffer、FLMHTouchpad、FLMHKeyboard、FLMHPlatformNative。重复 ID、循环、未解析依赖、缺件或散列不符均阻断。XeMTLDriver、XeVADriver 仅供用户态复核。默认包全部禁止启动。两份蓝图均按以下顺序审阅。

1. Tier 1 输入可独立试测。核验四张 SSDT、LPSS 所有权及回退输入后，用隔离 FLMHTouchpad 和 FLMHKeyboard 替换 VoodooI2C 与 VoodooPS2。Stage 4g 已内建 i8042 提供层，Phase A1 已支持 MT2 0x44。验证 HID 绑定、多指、键盘释放与睡醒。
2. Tier 2 平台对照。默认蓝图保留现役平台。独立替代实验须停用 FLMHPlatform 并隔离其他 EPP 与背光写入方。不能隔离时暂停此层。
3. Tier 3 图形与媒体。待验证资源移交、AGDC、120 Hz 真 10-bit、睡醒、跨进程 IOSurface、Metal 像素和沙盒 VideoToolbox 冷启动硬解及长稳。

### Stage 6d 静音对照

`acceptance/collect_baseline.py` 读取默认输入输出的缓冲帧及标称采样率范围，`--audio-bench` 可附带全体设备的同类数据。每段分别保存 minimum 和 maximum，离散点两端相等。只读 HAL 属性，不开流、不改设置。可选扩展沿用 schema v1，旧报告可读，缺失值保留 null。对照工具逐字段报告变化和缺项。

IOService 路径保留 PCI、USB 端口、Type-C、USB4 与 Thunderbolt 服务层级及 UsbConnector 原值。逻辑端口数不能推断物理插口数，未枚举不能证明硬件缺失。电池记录循环、外接供电、充电状态及 AppleRawMaxCapacity / DesignCapacity 百分比，缺原始容量或分母为零时不估算。该比例不代表系统维修诊断。

## 只读窗口与离线总装

完整入口还要求 iasl、25G342 x86_64 KDK 和四个已存在的本地预检包。缺包会阻断总装，脚本不负责生成或部署包。可从仓库根独立执行以下检查。

```sh
python3 -B -Werror native-platform/power/idle_window.py --seconds 5
python3 -B -Werror native-platform/acpi/verify_minimal_set.py
python3 -B -Werror native-platform/usb_manifest/verify_stack_bundle.py
```

- 窗口默认 5 秒。独立运行写入私有目录 `/tmp/native-platform-audit/`，完整入口写入当次 run 目录。`idle_window.json` 严格遵循 schema v1，未采集项为 null。`idle_delta.json` 保存两端断言、热限制、风扇、温度、CPU 系统报告频率（非实时核心时钟）及增量。按单调时钟安排端点，采集有开销，短窗口以 elapsed_s 为准。约每秒读取有效 SMC 包功率，记录缓存年龄和算术均值，不能代表整机能耗。对比同启动的 PC2/3/6/7/8/9/10 与 idle_diag 同编号 CPU 的 CC6/7 原始计数，线程可能共享核心，禁止相加。计数倒退或缺失不作零处理。漏帧分母为零或分子超出分母时 ratio_valid 为假，不能据此推算实际 FPS。检查负载、策略与断言后再判断静置条件。
- `minimal.json` 核验 BAT0、EC-USBX、PS2VIS、TPDX 的独立 AML、关键方法及删表后的外部引用。以板级重命名后的固件接口为前提，15 个外部符号逐名逐类型核对。缺编译器、未知声明、依赖退场表或关键方法丢失均阻断。没有加载真实 DSDT，未验证重命名是否生效。四表不提供背光设备。removed 给出八项影响与回退检查，回退以原先已验证的组合为准，不能一次启用全部实验表。
- 总表固定写入 `/tmp/native-platform-audit/NATIVE_USB_READINESS.md`，完整入口另存当次副本。只检查 `/tmp/native-{kext,input,platform}-usb-stage` 和 `/tmp/native-media-usb-stage/review.*` 中修改时间最新的一份，失败不回选旧包。严格文件集合与 SHA256SUMS 全覆盖，逐包检查签名、架构、标识、匹配字典、KDK 版本、动态依赖和符号。Metal 编译器含 Vulkan、IntelXe 文本常量，孤立字符串不作为旧驱动链接证据。同目录清单不提供来源认证。未加载驱动，未验证系统信任、引导或真实硬件功能。

## 可移植对照包

仅复制整个 [acceptance](acceptance/) 目录即可在装有 Python 3.9+ 的 Intel 或 Apple Silicon Mac 运行。仅用标准库和系统自带框架、命令。完整仓库的统一入口另有上文所列依赖。下列示例在 acceptance 目录执行，先在各机分别采样，将文件汇总后再比较。第一份始终是参照。

```sh
umask 077
python3 -B -Werror collect_baseline.py --workload inventory > candidate.json
python3 -B -Werror compare_baselines.py candidate.json candidate.json
python3 -B -Werror compare_baselines.py old.json candidate.json
python3 -B -Werror compare_baselines.py --mode mac physical-mac.json candidate.json
```

- 写出前及读入时按 [schema_v1.json](acceptance/schema_v1.json) 校验版本、必填键、类型和未知字段。完整门禁在每次独立目录中生成 counters.json、ssdt.json、baseline.json、self-diff.json。收集两个同启动端点与原始 counters JSON。仅调用仓库计数器的纯解析函数和非特权 sysctl。独立包无仓库时 Git 和专用计数为 null，仍查启动会话、负载、系统显示报告、默认 HAL 属性、断言摘要和链路。无线报告可能耗时数十秒，命令超时或失败记入 errors。动态刷新率未公布时不猜测。HAL 只读默认端点，额外设备由系统报告列出。Wi-Fi 为当前发送链路速率，接口 media 为系统报告值，不代表吞吐。
- 缺失端点、重启、累计值倒退不计算相应增量。缺项列为 MISSING_REFERENCE 或 MISSING_CANDIDATE，双缺也保留前者。A/B 以窗口内漏帧比例、其他事件增量增加或新增已知旧图形 kext 为回归信号，退出 1。须控制负载和窗口时长，采集本身也产生负载。mac 模式报告差异及新增/移除清单，不据机型字符串推断实体身份。退出 0 不表示完整或对等，先核对 errors、missing、same_build、启动、供电和模式。设备数组按报告顺序比较，热插拔后需核对顺序。
- 记录含启动 UUID、kext UUID、工作树路径和设备名，分享前脱敏。git_sha 与 worktree_status 标识采集时源码，不能证明已加载二进制对应源码。正式实验另附产物哈希、进程映射、亮度、失败轮次与退出/回退记录。尚无实体 Mac 实测或录制负载验收。

## SSDT 与调度

[ssdt_audit.py](acpi/ssdt_audit.py) 从下方总账读取分级，按 ASL 命名空间展开 Scope、Device、Processor、Method、Name、OperationRegion 和 FieldUnit，匹配 External、Scope 及显式路径，保留 _OSI 调用位置。External 仅为声明。outside_set 包含固件、预定义作用域或重命名依赖。分析限本板源码子集，不能解析动态 AML、任意宏、隐式向上搜索或证明实际注入次序。

12 份源表 B=4、C=8。唯一跨表关系为 C 类 BTMP 消费 B 类 BAT0 在 HWEC 下定义的 ECRB 区域与 EPW8 字段。保留 BTMP 时必须先满足 BAT0 依赖，未发现 B 反向依赖 C。LID-PRW0 提供 PRW0，LIDWAKE 提供 _PRW，同一盖设备的不同实验，不能按符号无冲突推定可混用。本机 iasl 直接读取源码，使用临时输出前缀，逐份编译 12/12 成功，PLUG-ALT 有 16 条旧 Processor 语法警告 3168，BAT0、TPDX 分别有 2、3 条备注。原文随报告留存。未安装 iasl 时标 SKIPPED。

[调度退场审计](sched/dualq_audit.md) 区分选核、XCPM 请求和板级功能。当前空闲表已全开，cst=1 不能证明发生写表。先隔离 EPP 再评估比例校正。

## 本机快照与判读（2026-12-27，Tahoe 26.7.3 / 25G342）

首次 counters 为 pc2=2175229524、pc3-10=0、PSR=0、FBC=0、包功耗 37969 mW、100°C。pmset 显示 SleepDisabled=1、sleep=0、standby=0，另有 caffeinate、coreaudiod 阻止空闲睡眠。**系统睡眠受策略限制已证实，包深度驻留为零的唯一原因未定位。** 活跃桌面高负载、显示与 I/O 都是混杂因素。power.json 保留 E2 lim=8 lock=1 的原文和约 2 秒间隔的 PC2/3/6/7/8/9/10 原始计数及差值。完整入口一次实测 2.027 秒，以上七个计数差值均为 0。缺值、倒退记 null。核心 CC6/7 有活动不能证明包进入深态。

| pmset ID | externaldevice 后缀 / 端口 | VID:PID | 设备与实际接口服务 |
|---|---|---|---|
| 501 | 14300000 / HS04 | 046d:c539 | USB Receiver，三个 AppleUserHIDDevice，用户类 AppleUserUSBHostHIDDevice |
| 502 | 14700000 / SS01 | 346d:5678 | HIKSEMI，IOUSBMassStorageInterfaceNub → IOUSBMassStorageDriver |
| 503 | 14100000 / HS01 | 0bda:8156 | USB 2.5G LAN，AppleUSBNCMControl / AppleUSBNCMData |

按十六进制 locationID 唯一关联，重名不参与，歧义保留原断言。三者设备 PM 均为 CurrentPowerState=2、MaxPowerState=2、PowerOverrideOn=true。设备和接口未见明确 selective suspend 属性，**三者支持性均未知**。远程唤醒、USB 断言和挂起能力不能互相替代。后续由机主在无存储写入、无启动盘或网络依赖时逐个隔离，固定 AC、屏幕亮度、负载和观察时长，比较连接→断开→复接三组断言、PC 增量与包功耗，重复三轮。断言消失但驻留未恢复只能确认设备归属。系统睡眠另需获准的休眠唤醒实验。

### PCI 与外设

power.json 的 pci 数组逐一保留路径、VID:DID、IOPowerManagement、子服务及 ASPM/L1SS/D3 相关字段。20 个 IOPCIDevice 均为 CurrentPowerState=2、MaxPowerState=3。仅 RP10@6 和 PXSX@0 (15b7:5017) 见 pci-aspm-default=2，未见明确 L1SS、D3 属性。IOKit 索引不能解作 PCI D2，默认值也不能证明 ASPM 实际协商或驻留。空 services 表示该快照没有直接子服务。建议后续在相同空闲窗口分别验证 NVMe 链路低功耗与 XHCI 子设备降态，缺链路遥测时不签收。

* GFX0 8086:7d55 仍挂 IntelXe / IntelXeFramebuffer / NMXAccel 等旧服务。屏幕 AppleBacklightDisplay 属 Apple IOGraphicsFamily，不能证明亮度全链原生。I2C0 是第三方 VoodooI2CPCIController，I2C1 无子服务。
* HDEF 为 AppleHDAController，SimpleHDA 同时加载。HAL 内建麦克风和输出均为 44100 Hz、512 帧，各自有效方向 safety offset 45、设备 latency 16 帧。OrayVirtualAudioDevice 为 48000 Hz、512 帧。首次仅内建输出 running_any=1。三者监听注册成功，约 2 秒各 0 次通知。SDK AudioHardware.h 明确 overload 属性值无意义，故只计通知，不能推导历史零迟到。短窗覆盖已有流，未打开麦克风、未播放。字段 - 表示不可读，listener_status 为 OSStatus，方向不适用时 HAL 也可能返回 0。
* ApplePS2Controller、ApplePS2Keyboard 的 bundle 实属第三方 voodoo。FLMHSmcSensors 下有 FLMHKeyboardHID，FLMHSmcSensors.cpp 的 requestKeyboard、samplePkgTempFast 和 flmhReadWmiFans 对应键盘背光、温度及风扇适配。SMCBatteryManager 与 AppleSmartBatteryManager 并存。未验证环境光、按键或调光效果。
* HS09 3277:00a0 为 FHD UVC，接口类 14，AppleUSBHostFrameworkInterfaceClient 未给出 bundle，未开摄像头。HS10 8087:0026 挂第三方 IntelBluetoothFirmware 及 bluetoothd 客户端。CNVW 经 IOPCIEDeviceWrapper 到第三方 AirportItlwm，Wi-Fi 6 链路快照 2401 Mbps、NSS=2、MCS=11、5g36/160，非吞吐测试。
* NVMe 由 Apple IONVMeController 接管，另有 NVMeFix 加载。TXHC 和 XHCI 均为 AppleUSBXHCIPCI。system_profiler 的 Thunderbolt/USB4 为 no_hardware，不能据此确认物理 USB-C 的隧道、PD 或热插拔能力。origin 按服务 CFBundleIdentifier 判定，未发布则 unknown，加载补丁不等于绑定设备。

### CPU 干预与退出顺序（建议，未执行）

kern.sched=dualq，hw.nperflevels=2，Performance 4 核 8 线程，Efficiency 8 核 8 线程。SSDT-PLUG-ALT 描述 CP00..CP15 和 plugin-type，板级 SSDT 未见 _CPC，不能证明固件 CPPC、LP-E 可见性或 QoS 放置正确。先核对每线程 APIC、SMT、能力排序及 CPPC，再以相同前后台负载比较 P/E 命中、音频迟到、帧尾延迟与功耗，优先验证撤掉额外调度干预的可能。

板级 drivers/FLMHPlatform/FLMHPlatform.cpp 的 flmhSetReq（187）先调原函数，安装点（990–1020）在 _xcpm_enable_pstate_ctrs 附近。实测 route=1、on=1、merge=0、rescaled_xcpm 和 rescaled_pkg 均非零，EPP AC/电池 48/128。可选 flmhHwpLocalBridge 未启用。cstSet（260）、updatePl1（313）、idleCheckpointLocked（447）、applyPackageProfile（496）涉及空闲表、功耗限制和观测，实测 cst=1、msr_pl1=45。这里未见线程选核拦截。dualq 可承担线程排队，不能替代 HWP 比例校正。先对照原生 XCPM 请求与各核能力上限，再分开验证取消重写、空闲表干预及 PL1 覆盖。单核频率、温度、深态或唤醒退化即保留对应适配。未验证在运行二进制与仓内源码逐字一致。

## 退场总账

A 为原生替代目标，B 为当前保留的最小功能边界，C 为待证候选。分级是工程建议，不能据此直接删除。下表同时为脚本的精确匹配规则。首轮已加载第三方 27 项（A 11、B 9、C 7），板级源码 12 项（A 0、B 4、C 8）。源码含 compat、sleep-lab，不代表启动时已注入。ledger.json 另报基线缺项，未知项标 ? 并返回失败。

未来 C 类仅在授权的独立实验启动环境中一次隔离一项，先记录当前基线，再重复表内测试。若启动失败、功能丢失、错误增多或指标超出基线波动，恢复原组合并复测，不能复现则保留待查。涉及依赖链时先核实消费者，禁止以放宽安全策略通过。以下均未做卸载试验。

| 类 | kextstat bundle ID | 最小边界或对照验收 |
|---|---|---|
| B | as.vit9696.Lilu | 仅服务仍依赖的插件，最后一个消费者退出后重审 |
| B | cn.laobamac.SimpleHDA | 限板载 codec 适配，保留 AppleHDA 与 HAL |
| B | as.vit9696.VirtualSMC | SMC 键接口，保留电池、温度和风扇消费者 |
| B | ru.usrsse2.SMCBatteryManager | ACPI 电池到 SMC，核对充放电和电量 |
| C | org.acidanthera.driver.CPUFriend | 对照 XCPM 频率、交互尾延迟和空闲功耗 |
| C | org.lvs1974.driver.CpuTscSync | 冷启及唤醒后核对跨核时钟单调性、音频漂移 |
| C | as.vit9696.RestrictEvents | 对照拓扑、机型报告和系统更新可见性 |
| C | org.acidanthera.NVMeFix | 对照控制器枚举、空闲功耗及唤醒超时 |
| A | com.alexandred.VoodooI2CServices | LPSS 传输接管后核对服务依赖清零 |
| B | com.zxystd.IntelBTPatcher | 限 Intel 蓝牙初始化，保留系统配对栈 |
| B | as.acidanthera.BlueToolFixup | 限蓝牙服务发现，验证冷启和重连 |
| C | com.dhinakg.AMFIPass | 保持安全策略，核对签名组件加载、拒绝日志和桌面启动 |
| B | com.flmh.FLMHPlatform | 保留板级 EC、传感器和键盘，调频分项评估见上 |
| C | io.github.rodgod-rr.IntelHybridCores | 比较拓扑、前后台 P/E 分布和音频迟到 |
| A | org.coolstar.VoodooGPIO | 原生输入保留必要 GPIO 中断，核对丢中断和唤醒 |
| C | com.labrouss.S0ixStandby | 对照实际入睡、待机耗电和开盖恢复 |
| A | as.acidanthera.voodoo.driver.PS2Controller | 内键盘传输接管后验启动输入、修饰键和唤醒 |
| A | com.alexandred.VoodooI2C | 限 LPSS I2C 事务与恢复 |
| A | io.github.yusufklncc.IntelXe | 原生加速内核接管提交和同步 |
| B | com.zxystd.AirportItlwm | Intel 无线硬件适配，核对关联、速率与重连 |
| A | com.alexandred.VoodooI2CHID | PNP0C50 描述符、报告和恢复 |
| A | me.kishorprins.VoodooInput | AppleMultitouch 原生接管，多指与掌压验收 |
| A | as.acidanthera.voodoo.driver.PS2Keyboard | 原生键盘报告接管，验 Fn 和背光 |
| B | com.zxystd.IntelBluetoothFirmware | 仅固件初始化，验冷启动枚举 |
| A | io.github.yusufklncc.IntelXeFB | 原生 framebuffer 接管 120 Hz、10-bit 和恢复 |
| A | com.nullmoth.NMXAGDC | AGDC 归入 framebuffer，验显示策略 |
| A | com.nullmoth.NMXAccel | 标准 IOAccelerator 与 Metal、媒体冷启动 |

| 类 | ACPI 相对路径 | 最小边界或对照验收 |
|---|---|---|
| C | compat/SSDT-FTSC-OFF.dsl | 对照触屏枚举、I2C 错误和触控板稳定性 |
| C | sleep-lab/SSDT-DEEPIDLE.dsl | 核对 S0ix 入口、待机耗电和恢复 |
| C | sleep-lab/SSDT-LID-PRW0.dsl | 单独核对开盖 GPE、漏唤醒和误唤醒 |
| C | sleep-lab/SSDT-LIDWAKE.dsl | 与上一变体分开比较开盖恢复，避免重复 _PRW |
| C | sleep-lab/SSDT-PWRB-PRW0.dsl | 验电源键唤醒与意外唤醒 |
| B | ssdt/SSDT-BAT0.dsl | EC 字节访问、电池、AC、盖状态 |
| C | ssdt/SSDT-BTMP.dsl | 仅在 BAT0 基线上比电池温度可见性及合理性 |
| B | ssdt/SSDT-EC-USBX.dsl | EC 枚举、USB 休眠及唤醒电流声明 |
| C | ssdt/SSDT-PLUG-ALT.dsl | 验 XCPM 挂载、16 线程拓扑和功耗 |
| B | ssdt/SSDT-PS2VIS.dsl | PS2K 可见性，替代输入仍需枚举 |
| C | ssdt/SSDT-RTCAWAC.dsl | 核对 RTC 枚举、冷启动时间及唤醒时钟 |
| B | ssdt/SSDT-TPDX.dsl | GXTP7863 的 I2C0 资源与 GPIO 0x49 |

## Tier 2E 与只读睡醒采样

```sh
python3 -B -Werror native-platform/acceptance/verify_tier2_live.py --stage 2e
python3 -B -Werror native-platform/power/sleep_cycle_bench.py --save /tmp/flmh-before.json
# 待机主手动息屏或休眠并唤醒后，再执行下一行。
python3 -B -Werror native-platform/power/sleep_cycle_bench.py --diff /tmp/flmh-before.json > /tmp/flmh-diff.json
```

2E 继承 2D 的平台、向量、拓扑、ACPI 和存储检查，要求 CpuTscSync 已退场。两种工具均用 16 个并发线程各读取 20,000 次 `mach_absolute_time`，与读取前已发布的最大值比较，并检查本次启动可见的内核 TSC 日志。线程由 XNU 调度，不保证覆盖每个物理核。单次检查仅覆盖当前唤醒窗口，不能证明睡眠期间的时钟连续性。

`--diff` 将 JSON 写到标准输出，摘要写到标准错误。退出码 0 要求同次启动、采样间出现完整 Sleep/Wake 记录、平台 wake_count 增长且各项检查通过。退出码 1 表示检查失败或证据读取异常。退出码 2 表示 `no_system_sleep_observed`，包括仅息屏的情况。快照中的 last_cycle 可能来自历史日志。时长按带时区的 Sleep 和 Wake 时间戳计算。触控板重试、键盘恢复与未知码增量、PSR2、FBC 和 DC5 为观测项，DC5 记录 DMC 允许状态与累计次数。

`sleep_probe.py` 默认输出只读 JSON，可用 `--diff <前次快照>` 比较两次采样。
它与 `sleep_cycle_bench.py` 共用 `power_diff`，分别记录 SleepDisabled、caffeinate、PSR2、FBC、
DC5 和同次启动内的包驻留增量。缺失或回退的计数为 null。断言和显示状态不能单独确定 PC3–PC10 的阻断原因。
睡醒报告中的 `wake` 区分平台唤醒、触控板和键盘可选唤醒计数、背光恢复标志。
设备未发布 wake_count 时标记为 null，不用 retries 或 recoveries 替代。
跨进程时钟比较使用同次启动的 mach_absolute_time 原始刻度，不能据此推算休眠时长。
