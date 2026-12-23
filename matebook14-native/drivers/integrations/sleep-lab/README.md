# S0ix 独立 USB 实验

仅供机主授权后的独立介质实验。当前只生成配置和检查离线记录，不安装驱动、不改电源策略。以下命令从 matebook14-native 运行。

```sh
python3 -B board/flmh-2024/opencore/gen_efi_config.py lab-s0ix
```

[配置清单](../../../board/flmh-2024/opencore/profiles/lab-s0ix.json)复用历史 USB 槽的六个参数。LPSS D3、EC 过滤、TPM idle、LTR_IGNORE 位 25、SN740 L1.2 与禁止 Clock PM 变更仅用于这一组实验。不得将 LTR 掩码推广至其他硬件。四张表分别提供 Deep Idle 钩子、LID PRW0、LID _PRW 和 PWRB PRW0。最后一张是电源键唤醒备用方案，使用前核对固件是否已有同名对象及是否确有需要。

## 启动前阻断项

- 按[板级约束](../../../docs/architecture.md)验证 OEM DSDT、APIC、设备路径和身份配置。ocvalidate 只核对结构。内置引导保持原样，事先确认移除实验 USB 可回退。
- 核对 BIOS、NVMe 固件、RP10 00:06.0 → SN740 01:00.0 15b7:5017、L1SS 和 D0 基线。确认备份可恢复且无待写入。另核验当前 IntelXe 睡眠与唤醒能力，历史 XeGfx 结果不能代用。
- 用[锁定版本](../dependencies.lock.json)与[板级补丁](s0ix-mtl-flmh.patch)核验外部 S0ixStandby.kext，须为 com.labrouss.S0ixStandby 0.10.0、x86_64 KEXTBUNDLE、含 _kmod_info。记录构建来源和 SHA-256，核对 s0ixl12noclkpm、s0ixtpmidle、SN740 D0 pre-notify 三个标记。仅凭版本不能识别 D0 变体。确认四张 AML 和 kext 实际可用，仓库不附二进制。

## 单周期证据

[示例](example.json)是合成数据。每个周期单独保存 JSON 和原始记录。命令只读文件，不自动采集。不要把示例值当作缺省值。

```sh
python3 -B drivers/integrations/sleep-lab/evidence.py /path/to/cycle.json
```

1. 按同一启动、同一睡眠区间记录起止时间、固件及构建哈希。用区间驻留时间除以区间时长再乘 100，填写 PC10、SLP_S0、SOC-M 和 IOE-P 的 S0i2.1 百分比。计数器重置或无采样时留空或填 null。生产补丁不含双 PMC 诊断采集，缺失双 tile 数据时保持未验证，禁止套用历史值。
2. 在完整的睡眠到开盖区间统计实际 DarkWake 事件数，去除同一事件的重复日志。要求零次，单次也需排查。记录 SS02 外接盘和 XHCI 唤醒原因，长测去掉无关外设。缺日志不能填零。
3. cycle 使用该轮睡眠序号。last_sleep 原样摘录 IORegistry 的 PCI-PM L1.2 last sleep 值。按序号逐轮核对 D0 verified、两个 Action same 和 D0 restored。跳过、重试未完成、上轮残值均不可签收。
4. 合盖实际进入睡眠、开盖无需电源键唤醒才分别填 true。另记显示首帧、音频、输入、PCI 链路、存储超时和数据校验。任一异常停止实验。

退出码 0 只说明这组字段齐全、驻留为正且上述自动检查通过。1 表示缺失或失败，2 表示输入错误。短测不能证明整夜零循环或续航达标，另需整夜事件记录、耗电 mAh/h 和原生对照。
