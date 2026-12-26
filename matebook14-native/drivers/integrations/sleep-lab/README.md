# S0ix 独立 USB 实验

仅供机主授权后的独立介质实验。以下命令从 matebook14-native 运行。工具不安装驱动、不改电源策略。旧 lab-s0ix 模板继承 daily-native 的 EC 补丁状态，不能用来重建 Step 3B。使用已验证的基线和独立的离线 OC 副本。

## 构建与差异检查

默认临时目录为 `/tmp/s0ix-worktree-out`，限当前用户写入。独立构建可传 `--out /tmp/s0ix-fix-out`，叠加器仍使用默认目录。首次运行从锁文件下载两个 Git 仓库，也可传入已有的 `--src` 和 `--sdk`。只导出精确 HEAD 的已提交内容，忽略工作目录改动。上游 Makefile 使用 Xcode clang、MacKernelSDK 和 libkmod。编译时 setupBlockerReport 的 cpuModel 形参遮蔽同名成员，调用点给两者传入同一个 model。

```sh
lab=drivers/integrations/sleep-lab
python3 -B "$lab/build_s0ix.py"
# OC/ACPI 和 OC/Kexts 须预先备好，使用新构建的 S0ixStandby.kext 替换副本里的旧包。
python3 -B "$lab/stage_s0ix_config.py" /path/to/verified-config.plist --oc /tmp/s0ix-worktree-out/OC
```

叠加器只读基线和 OC 副本。它复用已有表项，重新编译并比对四张 AML，用 acpiexec 联合加载副本内的 DSDT-FLMH-SCOPE 和四表，检查命名空间。它逐项检查已启用的 AML、kext plist 和可执行路径，比较 S0ix 签名包的可执行文件及 Info.plist 哈希，核对 FLMHPlatform 版本。通过差异检查、plutil 和 ocvalidate 1.0.8 后才替换临时目录内的 s0ix-config.plist。失败时旧输出仍可能存在，请以本次退出码为准。此检查不覆盖其余固件 SSDT、启动时重命名和实际唤醒。

[配置清单](../../../board/flmh-2024/opencore/profiles/lab-s0ix.json)复用历史 USB 槽的六个参数。LPSS D3、EC 过滤、TPM idle、LTR_IGNORE 位 25、SN740 L1.2 与禁止 Clock PM 变更仅用于这一组实验。不得将 LTR 掩码推广至其他硬件。四张表分别提供 Deep Idle 钩子、LID PRW0、LID _PRW 和 PWRB PRW0。最后一张是电源键唤醒备用方案，使用前核对固件是否已有同名对象及是否确有需要。

## 启动前阻断项

- 按[板级约束](../../../docs/architecture.md)验证 OEM DSDT、APIC、设备路径和身份配置。ocvalidate 只核对结构。内置引导保持原样，事先确认移除实验 USB 可回退。
- 核对 BIOS、NVMe 固件、RP10 00:06.0 → SN740 01:00.0 15b7:5017、L1SS 和 D0 基线。确认备份可恢复且无待写入。另核验当前 IntelXe 睡眠与唤醒能力，历史 XeGfx 结果不能代用。
- 用[锁定版本](../dependencies.lock.json)与[板级补丁](s0ix-mtl-flmh.patch)核验外部 S0ixStandby.kext，须为 com.labrouss.S0ixStandby 0.11.3（上游 `4b3e342`）、x86_64 KEXTBUNDLE、含 _kmod_info。记录构建来源和 SHA-256，核对 s0ixl12noclkpm、s0ixtpmidle、SN740 D0 pre-notify 以及 0.11.3 新增的 PME/SATA/EC 回放/休眠恢复标记。仅凭版本不能识别 D0 变体。确认四张 AML 和 kext 实际可用，仓库不附二进制。

## EDO142 显示与 HWP 的 USB 验证顺序

限 FLMH 125H、7D55、Display 14.00 与 EDO142。当前 `SleepDisabled=1`，先保持禁睡。
从可拔除回退的独立 USB 副本起步，保留已验证的
`-intelxe_allow_mtl -intelxefb_allow_mtl intelxefb_10bit=1 intelxefb_hdr=1 intelxefb_bpc10=1 intelxefb_dmc=1 -flmhpm flmhpmepp=48 flmhpmeppbat=128`。
下表每行替换同名参数，去掉重复项，初始不带 `flmhpmmerge=1`。每档人工启动，确认实际 `kern.bootargs` 及驱动版本。

| 阶段 | USB 参数 | 预期读回 |
| --- | --- | --- |
| 回退基线 | `intelxefb_psr=0 intelxefb_dc=0 intelxefb_vrr=0` | 两种 PSR 均关闭，DC 低两位为 0 |
| PSR1 | `intelxefb_psr=1 intelxefb_dc=0 intelxefb_vrr=0` | `active=1 psr2_active=0 dpcd170=07` |
| PSR2 | `intelxefb_psr=2 intelxefb_dc=0 intelxefb_vrr=0` | `psr2_active=1`，`dpcd170=61` 或 `71`，有回退先查 `psr2_reason` |
| DC5 | `intelxefb_psr=2 intelxefb_dc=5 intelxefb_vrr=0` | `loaded=1 dc_allowed=5`，DC 低两位为 1 |
| DC6 | `intelxefb_psr=2 intelxefb_dc=6 intelxefb_vrr=0` | `loaded=1 dc_allowed=6`，DC 低两位为 2 |
| VRR 互斥 | `intelxefb_psr=2 intelxefb_dc=6 intelxefb_vrr=1` | 48–120 Hz 可变模式中 PSR 和 DC 均关闭，切回固定 120 Hz 后重新启用 |

每档记录 `sysctl debug.intelxefb_psr_stats debug.intelxefb_dmc_stats debug.intelxefb_panel_snapshot`，
检查静止、连续滚动、光标、亮度、息屏点亮、10-bit、HDR 与 USB-C 热插拔。
DC 许可只表明允许进入。静止前后比较 `dc5_count`，该值不能证明 DC6 驻留。
出现黑屏、闪烁、`cleanup=1`、超时、AUX 错误、回退或色彩异常就停止升级并回到上一档。

单独对照 HWP 时固定显示参数，仅增加 `flmhpmmerge=1`。核对 `debug.flmhpm.merge=1`，
在相同负载下差分 `debug.flmhpm.percpu` 中的 `merged`、`unchanged`、`rescaled`，
并复核单核睿频、AC/电池 EPP、LPM 和热限频。去掉该参数即恢复原路径。
`python3 -B tools/perf-suite/idle_governor.py measure --seconds 15` 默认做两段只读对照。
可用 `--powermetrics FILE` 导入已有文本或 plist，来源单列。
需要独立验证后台辅助进程时，`measure --clamp-bg --allow /绝对路径/辅助进程 --pid 进程号`
只在 B 窗口降级并自动恢复。单独使用 `--clamp-bg --allow ...` 会持续到 `--restore`，
异常退出后也用同一用户、同一 `--state-dir` 执行 `--restore`。不要在 USB 验收期间同时改变后台策略。

最后回到已通过的固定刷新档，再按下文做 S0ix。叠加器要求以下六项按顺序位于参数末尾且仅出现一次，
显示和 HWP 参数放在它们之前。已有六项时不重复追加。

```text
-s0ixlpssd3 -s0ixecfilter -s0ixtpmidle s0ixltrignore=0x02000000 -s0ixl12 -s0ixl12noclkpm
```

仅在启动前阻断项逐条通过、机主另行授权后进行睡眠验证。不同启动或参数须分开记录矩阵。
醒后核对 `display_power.issues`、DMC 重载、PSR/DC 恢复、背光读回和首帧实况。
现有 `evidence.py --matrix` 判定 S0ix 证据，显示快照只供独立检查，不能替代首帧观察。

## 单周期证据

[示例](example.json)是合成数据。每个周期单独保存 JSON 和原始记录。可读取已保存记录或从标准输入检查本机只读快照。不要把示例值当作缺省值。

```sh
python3 -B "$lab/collect_evidence.py" | python3 -B "$lab/evidence.py"
python3 -B "$lab/evidence.py" /path/to/cycle.json
# 多轮矩阵采集（只读追加，不触发睡眠）与离线校验/A-B 对照：
python3 -B "$lab/collect_evidence.py" --append-matrix /tmp/s0ix-matrix.json \
  --label "usb-0.11.3-rtc-3x240s" --wake-mode rtc --expected-cycles 3 --min-duration 60
python3 -B "$lab/evidence.py" --matrix --expected-version 0.11.3 /tmp/s0ix-matrix.json
python3 -B "$lab/evidence.py" --compare /tmp/run-a.json /tmp/run-b.json
```

### 多轮睡眠验证矩阵（吸收上游 0.11.1+ `s0ix-sleeptest.sh` 思路）

本仓工具保持严格只读，不调用 `pmset sleepnow`、不修改电源策略。独立 USB 实机验收时，机主可在授权后按以下两种模式采集多轮证据并交由 `evidence.py --matrix` 统一判定：

- `clamshell` 模式（默认）：人工合盖进入睡眠、开盖唤醒，每轮结束后运行 `collect_evidence.py --append-matrix ... --wake-mode clamshell`，要求每轮 `clamshell_sleep=true`、`lid_open_wake=true`、`darkwakes=0`、SN740 D0 闭环及双 Tile 数学自洽。
- `rtc` 模式（对标上游 `macos/s0ix-sleeptest.sh N SECONDS`）：由机主显式执行多轮固定时长 RTC 唤醒（建议每轮 ≥ 240 s、轮间静置 ≥ 90 s，避开 < 60 s 短睡失真），每轮醒后通过 `--append-matrix ... --wake-mode rtc --expected-cycles N --min-duration 60` 记录快照。矩阵门禁强制检查：周期序号严格递增、墙钟区间无重叠、单轮时长不低于阈值、零休眠恢复（`Last cycle resumed from hibernation` 为 false）、零 DarkWake、零 EC 回放失败/未排空、PME/TPM/SATA 字段格式与结果合法；传入 `--forbid-new-pme` 时还会拦截任何睡眠期间新触发的 Bus-0 PME 唤醒源。`--compare` 输出两轮矩阵的 `boot-args` 差异与各核心指标均值差值。

1. 按同一启动、同一睡眠区间记录起止时间、固件及构建哈希。用区间驻留时间除以区间时长再乘 100，填写 PC10、SLP_S0、SOC-M 和 IOE-P 的 S0i2.1 百分比。计数器重置或无采样时留空或填 null。双 Tile 任一数据缺失时保持未验证，禁止套用历史值。
2. 在完整的睡眠到开盖区间统计实际 DarkWake 事件数，去除同一事件的重复日志。要求零次，单次也需排查。记录 SS02 外接盘和 XHCI 唤醒原因，长测去掉无关外设。缺日志不能填零。
3. cycle 使用该轮睡眠序号。last_sleep 原样摘录 IORegistry 的 PCI-PM L1.2 last sleep 值。按序号逐轮核对 D0 verified、旧格式两个 Action same 或新格式两个 Action 与 preRestore 均 unchanged、EP 两组 CTL1/2 一致，并要求 D0 restored。跳过、重试未完成、上轮残值均不可签收。
4. 合盖实际进入睡眠、开盖无需电源键唤醒才分别填 true。另记显示首帧、音频、输入、PCI 链路、存储超时和数据校验。任一异常停止实验。

退出码 0 只说明这组字段齐全、驻留为正且上述自动检查通过。1 表示缺失或失败，2 表示输入错误。短测不能证明整夜零循环或续航达标，另需整夜事件记录、耗电 mAh/h 和原生对照。


采集器只统计本次启动后的完整 Sleep → Wake，按秒估算墙钟时长。只接受带唤醒正文的 Wake，忽略 Wake Requests。原始事件、合盖与开盖事实、DarkWake 计数独立保留。`interval_valid` 要求正时长、睡眠序号一致、DSM 成功且找到 SN740。当前禁睡或状态未知仍拒绝签收，重新禁睡不会清除历史区间。截断的 DarkWake 会令计数为 null。自动采集记录必须同时提供两份 valid 为 true 且 generation 与 cycle 相同的 Tile 诊断，单独的百分比不能签收。自动记录还要核对 SN740 身份、睡醒时间、周期序号、DarkWake、合盖开盖、PC10 和驻留微秒数。两个 Tile 均从 enable、S0i2.1 原始 ticks 和 span_us 重算差值、半微秒数和整数百分比，缺失或矛盾时拒绝签收。旧手填 example.json 仍可使用。显示快照无法证明首帧恢复。

### Meteor Lake 只读诊断

沿用本实验的延迟启动 PCI 扫描、L1.2 锁、板型、PEPD、LPIT 与位 25 掩码校验。只读诊断不新增设备电源、LTR、LPM enable 或 latch 写入。扫描完成前和身份不符时不采样。对照 Linux v6.14 [位表](https://github.com/torvalds/linux/blob/v6.14/drivers/platform/x86/intel/pmc/mtl.c)和 [SSRAM 发现](https://github.com/torvalds/linux/blob/v6.14/drivers/platform/x86/intel/pmc/core_ssram.c)。

- `c_state_percent` 和 `halt_c_state_percent` 分别覆盖平台 Action 与关中断窗口。对照 `pc10_pct`、`halt_pc10_pct` 和 `halt_pc2_pct`。新增数据仅在 SleepAction 和 WakeAction 采样，工作循环延迟发布。
- `soc_m`、`ioe_p` 分别来自 `Last SOC-M diagnostics` 和 `Last IOE-P diagnostics`。检查 generation 与 cycle 一致。sleep / wake 下的 ppfear 按地址递增输出 8 / 10 字节十六进制，ungated 列出为零的已命名位。live / latched 各含 14 个小端 32 位字。未写 latch，锁存值可能来自更早一轮。两个时点的未门控 IP 仅是候选，不能证明整个 halt 期间的阻塞原因。
- 两个子态均保留 32 位原始 ticks、无符号差和半微秒单位时长（每 tick 为 30.5 µs）。S0i2.1 的 valid 和整数百分比使用 CPUID.15H 校准的 TSC 区间。未启用、缺少时钟、跨越完整回绕周期或驻留超过区间时不发布百分比。不要用 Last action span ns 替代墙钟。
- SSRAM 要求 00:14.2 为 8086:7e7f，BAR0 已分配并开启内存解码，主头 ID 和 PWRM 对齐 LPIT，副头仅接受 7ecf。映射限定于本板保守地址区间 [0xfc000000, 4 GiB) 或 [256 GiB, 1 TiB)。地址不在范围、IOE-M 7ebf 或映射失败时保留 SOC-M 并报告 IOE unavailable。未实测 IOE 指针及睡眠驻留。
- `pci_d_states` 给出七个 BDF 的配置空间设备 ID 与睡前 → 醒初 PMCSR。0000 代表未发现。身份、能力或读取异常记 unknown，不推断 D3cold。HDA 仅匹配 00:1f.3 8086:7e28，仍核对实时配置空间。

- `sn740_ctl` 解析原始 last_sleep。skipped_ep_off 代表端点电源通知禁止访问，invalid_config 代表没有有效的 D0 对照。changed / unchanged 比较链路两端，EP 单列写后与恢复前的 CTL1/2 十六进制值。只保留同一轮唤醒后首次有效 D0 恢复前读数。通用 PCI dump 自 0.10.21 默认（`s0ixpcidumpmask=7`）仅在睡眠动作读取 Bus 0，避免唤醒 PCIe 链路；即使传入 `s0ixpcidumpmask=15`（bit 8），对 01:00.0 仍在同一把 `l12Lock` 锁下检查供电状态，断电时省略该行。两端点时刻相同无法证明睡眠全程未变，差异也不能单独归因于固件。
- 0.11.3 新增只读唤醒与外设诊断：`pme_status_at_wake` / `pme_wake_sources` 解析 `PME status at wake`（定位共享 GPE 0x6d 的 Bus-0 实际 PME 源）；`ec_replay_result` / `ec_replay` 解析 0.10.11+ 非 EC 唤醒排空与 `_Qxx` 回放结果（存在失败或 `drain incomplete` 即拒绝签收）；`ish_pci_pm` / `ish_power_state` 兼容 0.10.23+ `00:12.0` 与 `00:13.0` 槽位；`tpm_crb` 兼容 0.10.5+ 无 CRB 提示及 CRB 释放状态；`sata` 采集 `SATA link PM`、`SATA Slumber`、`SATA D3`、`SATA DevSleep exit`（MateBook 14 为纯 NVMe，该项为 null）；`hibernation_resume` 映射 `Last cycle resumed from hibernation`，一旦为 true 即令 `interval_valid` 失效并拒绝签收。
- 上游 kNewer 对 Meteor Lake 排除了 PC3，本实验不增加 MSR 读取。每个 Tile 的 sleep / wake 保留原始 latch_enable，latch_enable_readable 仅检查是否为非全一的 32 位数，零值也可读。latch_freshness 固定为 unverified，不能据此认定本轮已锁存。

## 夜览只读探针

```sh
python3 -B tools/perf-suite/night_shift_probe.py --snapshot
python3 -B tools/perf-suite/night_shift_probe.py --delta
```

第二条命令等待机主手动切换夜览并按回车。只有 enabled 变化、硬件 Gamma 能力开启、加载计数增加且失败计数不变时才返回 0。CoreBrightness 私有接口签名不匹配时对应字段为 null。色温为客户端设定值，计数为驱动记录，无法替代屏幕色度实测。

## 写入与签收约束

- MTL 仅允许完整掩码 0x02000000。2026-12-23 本机 S0ixStandby 0.10.0 从 LPIT 读到 SystemMemory 0xfe00193c、32 位、8197 Hz，旧校验要求 8192 Hz，单此一项就会拒绝。IOACPIPlane 的 PEPD 为 INT33A1，兼容 PNP0D80。未见 00:1f.2，无法据此判断根字段 PWRM 是否可读。新校验在首次 PCI 扫描后要求 LPCB 00:1f.0 为 8086:7e02、子系统为 19e5:3e71，CPU 型号 0xaa、PEPD 的 name 和 compatible 分别精确匹配 INT33A1 和 PNP0D80（含末尾零字节），且 LPIT 地址、位宽、频率与实测完全一致才建立写映射，不再依赖 PWRM。每轮写入仍要求同一轮 RP10/SN740 D0 事务已验证并保持所有权。唤醒最多尝试三次恢复并核对掩码位。未确认恢复时保留原始快照，阻止新覆盖，下一次唤醒继续恢复。IOE_PMC 是 LTR 表第 25 位，未实测新包的写入、恢复及驻留。
- 恢复时只允许 CTL1 的 PCI-PM L1.2 使能位被清零。CTL2 必须与原始、已验证或实际尝试写入的值完全相等。
- 任一来源报告禁睡即拒绝签收。若只见 DarkWake 转全唤醒、缺少对应事件，次数记为 null。实验新增表按清单顺序追加，已有表保留基线顺序，均须位于 DSDT 之后。关键依赖必须覆盖 Darwin 25.0.0 至 25.99.99。
