# Tier 2F 休眠与唤醒退场审计

**五项全部保留，等待本轮首次真实睡醒基线。** 2026-12-28，FLMH-XX-PCB，Tahoe 25G342。本次未改引导或策略，未触发睡眠。运行 `python3 -B native-platform/acpi/audit_power_tables.py` 可重复采集。退出 0 仅表示声明与当前观测一致。计数增长也不能自动解锁退场。

## 本机证据

- `./hacktion counters` 报 sleep_dis=1，PC3–PC10 未知。kmutil 显示 com.labrouss.S0ixStandby 0.11.3。服务报告 Sleep count=0、Total residency us=0。跨启动旧日志和息屏均不能证明本组合能睡醒。
- 通过 AppleACPIPlatformExpert 的 ACPI Tables 属性只取 DSDT，在临时目录用 iasl 反编译。启动 DSDT SHA-256 为 `f3caaf236fdf82e39be410aad8b69a22183b8d2fdce68350454ff4a7953bb13b`。其中已有 XLID、XPSR，不能认作未改原厂表。仓内 sleep-lab/SSDT-LIDWAKE.dsl 注释记录原厂 LID 缺 _PRW，本次仅独立核对启动 DSDT。未取得原厂完整表集，其他 SSDT 贡献及实际加载文件名未知。
- IOACPIPlane 的 `_SB.PC00.LPCB.HWEC`、LID、PWRB 均为 _STA=15。DSDT 的 HWEC._GPE 为 0x6E。LID._LID 读 LIDV 并更新 GFX0.CLID，HWEC._Q81 读 LIDV、通知图形路径及 Notify(LID,0x80)。XLID 读 EC LDST。仓内 ssdt/SSDT-BAT0.dsl 提供 LIDV，Darwin 在 ECAV 后读 LDS8，之前默认开盖。保持 BAT0 和重命名不变，避免把盖状态与唤醒源混测。
- 两个设备在启动 DSDT 均未发现 _PRW、PRW0、_S0W、_PSW。四张表都没有替换 _LID、_Q81、_S0W、_PSW 或 HWEC._GPE。IORegistry 中 LID 的 acpi-wake-gpe 与 acpi-wake-s0-gpe 均为 110，PWRB 只有 acpi-wake-type=1。S0ixStandby 报 LID 的 _PRW、PRW0 都指向 0x6E，PWRB 的 _PRW 为 none、PRW0 为 0x6E。可读取包不证明系统在入睡时使用了包。

## 单变量实验顺序

沿用 [Tier 2D](TIER2_DEEP_RETIREMENT_PLAN.md) 的先后。源码位于 matebook14-native/board/flmh-2024/acpi/sleep-lab，驱动依据为 drivers/integrations/sleep-lab/s0ix-mtl-flmh.patch 与运行服务属性。每轮只改变下表一项，其余保持已验证基线。未确认加载的表先核对启动清单。失败立即恢复本轮原项，重验基线后再决定是否继续。

|顺序与风险|对象和作用|停止并回滚的条件|
|---|---|---|
|1 极高|S0ixStandby.kext 注册睡醒动作，补丁含 onSleep、onWake 和 ecFilterWake。当前 EC filter 开，仅过滤空事件，EC GPE enabled，独立 EC wake 关。保留四表。|无法进入或维持睡眠、EC 事件丢失、误醒、恢复卡死或黑屏。停用后失去该服务计数，须有独立驻留证据，否则无法签收。|
|2 极高|SSDT-DEEPIDLE 增加 _SB.LPS0 和 _GPE.LXEN，Darwin 返回 One，其他系统返回 Zero。启动 DSDT 无这两个声明，未证实消费者。|Deep Idle 消失、驻留退化、无完整睡醒配对或恢复异常。|
|3 极高|SSDT-LIDWAKE 增加 LID._PRW，Darwin 返回 {0x6E,3}，其他返回 {0x6E,0}。保留两张 PRW0。|开盖漏醒、盖状态异常、唤醒源丢失或合盖反复误醒。|
|4 高|SSDT-LID-PRW0 增加 LID.PRW0={0x6E,3}。与 _PRW 名称不同，两者可共存。|S0 唤醒源变化未解释、开盖失效、输入或显示未恢复。|
|5 极高|SSDT-PWRB-PRW0 增加 PWRB.PRW0={0x6E,3}。当前未见 PWRB._PRW，不能假定有等价备用源。|短按漏醒、重复事件、来源不符或只剩强制关机可恢复。|

首次基线和每轮复验都需独立试验介质与可用回退启动项，先验证备用唤醒途径。在相同供电、外设和系统策略下分别记录合盖睡眠后开盖、系统睡眠后短按电源键，重复验证。保存同启动的睡眠进入、实际驻留、唤醒原因、恢复时间、内屏和输入状态及故障增量。无法独立测量、出现 panic、hang 或任一唤醒失败均暂停。最终组合仍需整机复测。本审计不提供自动停用或删除操作。
