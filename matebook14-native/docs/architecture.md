# 板级边界

INTC1083 GPP_C_9 → VoodooGPIO → I2C0 TPDX → HID/PTP → AppKit 交互线程 → XNU 4P+8E → Metal / NVMTLDriver / ANV → IOSurface → WindowServer → NMXAccel → IntelXeFB Tile4 DPT → EDO142。此链描述设计目标。共享分配、GPU fence 和实际翻页必须分别举证。CPU 访问才需要同步与解块，单个 IOSurface 往返无法证明跨进程直扫。

[驱动](../drivers/FLMHPlatform/FLMHPlatform.cpp)检查真实 CPUID、HWP、EPP 和唯一指令位置。在原核 XCPM 请求返回后按本核 highest 与 turbo 比例映射 45→57，保留未请求的字段，不广播 IPI。AC/Battery EPP 跟随电源通知。C8/C10 与 PL1 默认不主动修改，表布局或状态不匹配时拒绝更改。percpu 记录 SMI 与调用间隔，后者只表示采样空窗。VirtualSMC 用原子快照提供温度、功耗、双风扇与单调时钟 age_ms，过期读数不作证据。调度模型仅供 A/B 分析。

## ACPI 和 OpenCore

```sh
python3 -B board/flmh-2024/acpi/build_acpi.py /tmp/matebook14-native-aml --oem /path/to/APIC.aml
python3 -B board/flmh-2024/opencore/gen_efi_config.py daily-native
```

MADT 校验签名、长度、校验和、x2APIC 记录、NMI 及精确拓扑。输出 48 个 LAPIC 槽位，仅前 16 个启用。测试仅使用合成表。acpiexec -dt -l 在[合成命名空间](../tests/namespace.dsl)加载，关闭 ACPICA 分配追踪，不执行 OEM 方法或模拟真实 EC。

**引导阻断项**。BAT0、AC0、HWEC、PS2K 依赖 OEM DSDT 限定作用域的 XSTA/XBIX/XBST/XPSR/XLID 重命名。仓库未附变换后的固件，使用前须按 BIOS 版本另行验证方法、重复设备与 APIC 删除长度。FTSC1000 可能导致 VoodooI2C 探测挂起，隔离表仅放 compat，未经验证禁止直接加载模板。亮度由 IntelXePanelParameters 经 eDP DPCD 0x340/0x354 发布。

六个配置均在临时目录生成。daily-native 为静态基线，lab-e1-zerocopy 添加 intelxe_surfvram=2，lab-ui-pcore 去掉 -hctput，[lab-s0ix](../drivers/integrations/sleep-lab/README.md) 仅供独立 USB，增加四个实验表、S0ixStandby 和六个启动参数，lab-nmtrust 仅增加禁用的审校条目，lab-no-ec-patch 只关闭 AppleACPIEC 补丁。[审计工具](../drivers/integrations/trust/audit.py)默认 dry-run，只检查临时目录中已有构建的 plist、签名、kmod 与哈希。ocvalidate 只验证配置结构，不确认 EFI 资源齐全或可启动。

### USB 与内置 OC_ESP 实测记录（2026-12-23）

**本机实测（25G342）**。经独立 USB 验证后，内置 OC_ESP 已采用 Step 3B 基线。下列结果限于该机已部署的配置，仓库中的 `daily-native` 仍是离线模板。

- **平台驱动**。`FLMHPlatform 1.0.0`（`A434A59A-DCE3-3054-A19A-7CBA1FABC32A`）已替换 `FLMHHybridPM 0.5.1`。实测 `route=1`、`epp=48/128`，七域 SMC 遥测以原子快照发布，能标识过期读数并按需刷新。
- **原生背光**。`IntelXeFB`（`9123522`，UUID `61017F14-AA88-3444-BA8E-410AC851F8FD`）在无 `PNLF`、无 `AppleIntelPanelA` 的情况下原生匹配 `AppleBacklightDisplay`。`AppleBacklightExpert` 的 `dsyp`、`brightness`、`linear-brightness` 和 `*-probe` 属性齐全。实际拖动亮度滑块调暗时，DPCD AUX 写入成功 286/286，`aux_fail=0`。
- **嵌入式控制器**。禁用 `AppleACPIEC` 二进制补丁后，冷启动并进入桌面，电池和 SMC 读数正常。该次 `log show` 和 `dmesg` 中 `AppleACPIEC`、`HWEC`、`ACPI Error`、`EC timeout` 均为零命中。交流电插拔、开合盖和多轮睡眠唤醒尚未签收，`config.template.plist` 保持不变。
- **AMFI**。移除 `amfi_get_out_of_my_way=0x1` 后，WindowServer、Metal、Vulkan 正常，像素测试 21/21 通过。再移除 `amfi=0x80` 后 USB 启动失败。当前系统进程仍需加载临时签名的 `NVMTLDriver.bundle` 和 `libvulkan_intel.dylib`，救援与日用基线均保留 `amfi=0x80` 和 `AMFIPass`。该次试验未单独移除 `AMFIPass`，无法据此确定失败的具体加载环节。

**离线验证**仅覆盖配置、表结构和宿主测试。**白果对照缺口**为同场 Apple Silicon ProMotion 120 Hz 实机 JSON，以上记录不能证明原生性能对等。

### 原厂表验收

从本模块运行 `python3 -B board/flmh-2024/acpi/check_dsdt.py /path/to/DSDT.aml`。只使用目标 BIOS 的可信原始表。检查器校验签名、表长、校验和，通过 ACPICA load-only 命名空间核对以下六个零参数方法各有一个定义、目标名空闲。只输出输入摘要与作用域结果，不生成 AML 或补丁。

| 父设备 | 原方法 → 回退方法 |
|---|---|
| `\_SB.PC00.LPCB.HWEC.BAT0` | `_STA → XSTA`、`_BIX → XBIX`、`_BST → XBST` |
| `\_SB.AC0` | `_PSR → XPSR` |
| `\_SB.PC00.LPCB.HWEC` | `LIDV → XLID`，保留 LID 设备的 `_LID` |
| `\_SB.PC00.LPCB.PS2K` | `_STA → XSTA` |

[电池表](../board/flmh-2024/acpi/ssdt/SSDT-BAT0.dsl)还依赖 HWEC.ECAV、BAT0.DVOT 整数和 ECW1 区域（基址 0，长度 0x100）。[检查器](../board/flmh-2024/acpi/check_dsdt.py)逐项核对盖子、供电、电池状态及容量字段位偏移和宽度，拒绝 ECRB 等新增对象冲突。另须按实际加载集核对 BTMP 的 B0TM（0x9C）与 CBIS、其他 SSDT 和 OEM 调用点。

旧仓 DSDT-FLMH-SCOPE 已改名，APIC-FLMH-BSP0 也已转换。两者均不能作为原厂输入。命名空间唯一仍不能证明 OpenCore Find 字节唯一。须在原始 DSDT 上核对每条限定路径的声明偏移、Find/Replace、命中一次且调用点未改，重载完整表集后再考虑写入模板。当前 ACPI/Patch 为空，禁止全局替换 _STA。MADT 输入必须匹配模板删除条件 APIC、856 字节、MTL 后补五个零字节，启用的 x2APIC ID 为 [IDS](../board/flmh-2024/acpi/build_acpi.py) 加 64、66，启用 UID 唯一且仅一个 x2APIC NMI。输出仅启用 IDS，须另核实固件 NMI 路由及处理器映射。

### AppleACPIEC 退出条件

旧仓提交 `1f898e5` 的参考配置与当前模板均记录 FLMH HWEC 在等待 SCI 时可超时 1 秒。补丁仅限 Darwin 25.6.0，改为轮询 IBF 清零。历史材料没有中断轨迹，无法判定 SCI 丢失、延迟或驱动时序的具体根因。BAT0 对 ECRD 引用解引用、16 位锁定字段的规避解决的是 AML 访问问题，不能证明 SCI 等待已恢复。

1. 在原厂表和完整资源验证后，仅用独立 USB。固定 BIOS、系统构建、ACPI、驱动和参数，对比 daily-native 与 lab-no-ec-patch，先确认基线补丁实际命中。其他内核版本不能证明差异。
2. 两组分别做接电和电池冷启动、插拔充电、放电，核对电量、电流、剩余时间与充电状态持续更新。记录 EC 超时、停顿和读值时间戳。
3. 核对温度与风扇读数连续且无过期，开合盖状态、睡眠和多轮唤醒后复测电池、热传感器及输入。出现卡死、超时、丢事件或陈旧数据即停止并保留基线。
4. 仅在无补丁组重复通过且相对基线无回归、日志证实等待正常、归档固件与内核版本和对照记录后，才审查永久删除及撤销实验配置。不得扩大版本范围。

### daily-native 参数清退表

以下列出保留意图，第三方参数实际生效情况须在对应构建核实。每次仅变更一项。

| 参数 | 保留意图 | 可移除条件 |
|---|---|---|
| `keepsyms=1` | 保留故障符号 | 有等效离线符号化流程 |
| `revpatch=sbvmm,cpuname` | RestrictEvents 更新兼容和 CPU 名称 | 分别确认系统更新与型号显示正常 |
| `revcpu=1` | CPU 标识选择 | 默认型号识别正确 |
| `itlwm_mtl_internal_aux=1` | API83 内部 AUX，当前补丁已默认开启 | 实装版本默认一致且扫描、重连正常 |
| `itlwm_he=1` | Wi-Fi HE 能力 | 默认协商 802.11ax 稳定 |
| `ibtidle=0` | 蓝牙空闲兼容 | 默认空闲后音频、输入和唤醒重连正常 |
| `-intelxe_allow_mtl` | MTL GPU 加载许可 | 默认识别 7D55 并通过加速验证 |
| `-intelxefb_allow_mtl` | MTL 帧缓冲加载许可 | 默认内屏、亮度、120 Hz 与唤醒正常 |
| `-flmhpm` | 启用板级 HWP 和 SMC | 默认提供等效调频和传感器 |
| `flmhpmepp=48` | 接电响应偏好 | XCPM 默认交互延迟与温控达标 |
| `flmhpmeppbat=128` | 电池能效偏好 | 默认续航、响应和切换达标 |
| `hcpower=4,4` | 大小核调度模式 | 默认前后台分配、温度和能耗达标 |
| `hcboost=8` | 调度提升参数 | 默认前台尾延迟无回退 |
| `-hctput` | 吞吐策略 | lab-ui-pcore 对照交互、后台吞吐和空闲功耗均通过 |

从工作区根运行 `./hacktion drift`。只读报告服务、已加载扩展、AMFI 参数、显示覆盖文件的原始字节摘要和锁定版本差异。版本相同不能证明二进制一致，摘要不同也不能独自证明显示效果改变。
