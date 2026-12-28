# FLMH 2024 · Meteor Lake P · 25G342

## 本机只读快照（2026-12-27）

- `ioreg -p IODeviceTree -rn I2C0 -lw0` 的 assigned-addresses 为 `10a80082 40000000 00002919 00000000 00100000`。按本机小端 32 位单元解码，PCI 配置寄存器 0x10 的 BAR0 为 0x4019290000，长度 0x1000。IODeviceMemory 另列 275300024320 / 4096。地址仅作快照，映射使用 PCI resource。IOService 中 I2C0@15 为 pci8086,7e78，io-apic-0 specifier 首字为 0x20。
- `ioreg -rn I2C0 -lw0` 给出 FS_HCNT=100、FS_LCNT=200、SDA_HOLD=65542。TPDX 的 i2cAddress=93、gpioPin=73、gpioIRQ=8。HID 描述符字段及报告快照见[说明](../README.md)。
- `ioreg -p IODeviceTree -rn GPI0 -lw0` 的 INTC1083 有五段 64 KiB 窗口，首段 3771793408（0xe0d10000），后续逐段加 0x10000。唯一 io-apic-0 specifier 为 `0e00000007000000`。订阅该提供者的 **index 0**，父中断号 14。8 是现役逻辑 IRQ 标签，不能据此设置 APIC。当前 GPI0 已有客户端，隔离驱动遇此条件拒绝接管。
- 仓内 [SSDT-TPDX.dsl](../../matebook14-native/board/flmh-2024/acpi/ssdt/SSDT-TPDX.dsl) 的 _CRS 明列 7 位 0x5d、400000 Hz、GPI0 pin 0x49、Level、ActiveLow、ExclusiveAndWake。未执行 AML 或测量电平。

## 依据公开寄存器定义推导

[PCI 设备表](https://codebrowser.dev/linux/linux/drivers/mfd/intel-lpss-pci.c.html#492) 将 7e78 指向 bxt_i2c_info（133 MHz）。[LPSS](https://codebrowser.dev/linux/linux/drivers/mfd/intel-lpss.c.html#44) 的 private 区为 BAR0+0x200，长 0x100。0x204 为 RESETS，0x240/244 为 REMAP_ADDR，**0x800 是 iDMA 起点**。0x2fc CAPS[7:4] 为 0 表示 I2C。上游对 I2C 跳过可编程分频器，未证明 0x208 GENERAL 的机型语义。PIO 不写 0x200 时钟参数、0x208、REMAP 或 iDMA。[Linux 初始化](https://codebrowser.dev/linux/linux/drivers/mfd/intel-lpss.c.html#267) 复位后将 BAR 地址写入 REMAP，[恢复](https://codebrowser.dev/linux/linux/drivers/mfd/intel-lpss.c.html#519) 时释放复位并恢复私有上下文。该流程不能证明复位会清空 0x200，也未证明本机 PIO 需要改写 REMAP。0x200 为零不单独判错，固定输入时钟仍需实测。

冷启动、睡醒及重试均从 PCI PM 能力定位 PMCSR。按 [PCI PM 1.2 表 3-7](https://lekensteyn.nl/files/docs/PCI_Power_Management_12.pdf#page=28)，非 D0 时写 PowerState=0，PME_Status 写 0 以保留待处理事件，等待 10 ms 后重新启用 Memory，回读 PCI_COMMAND 和 PMCSR。两者有效且已开启内存解码、进入 D0 才访问 BAR。保留 Bus Master 原值。退出时恢复接管前的 Memory 位并关闭设备，由 PCI 提供者管理后续电源状态。

[DesignWare](https://codebrowser.dev/linux/linux/drivers/i2c/busses/i2c-designware-core.h.html) 的 COMP_TYPE 在 0xfc，应为 0x44570140。先验 BAR 与 CAPS，再保留高位并置位 RESETS[1:0]，刷新写入并等待 10 µs，读回成功后才查 COMP_TYPE。配置和错误恢复阶段另执行一次低两位复位脉冲，保留 DMA 位，释放后等 10 µs。禁用并等 ENABLE_STATUS，屏蔽和清除中断，写 CON=0x65、TAR=0x5d、FS 高低计数及 SDA_HOLD，启用并等确认。PIO 用重复起始、最终 STOP、单个在途读及有界等待。400 kHz 是目标配置，未测 SCL 波形。665 B 数据加 ACK 理论约 15 ms，轮询预算为 100000 次，其他事务 30000 次，每轮等待 1 µs，另有 MMIO 开销。

[MTL-P 表](https://codebrowser.dev/linux/linux/drivers/pinctrl/intel/pinctrl-meteorlake.c.html#343) 的 INTC1083 指向 Community 0，CPU/V/C 分别含 5/24/24 个 pad。GPP_C 的 ACPI 基号为 64，硬件起号 29。因此 73 → 组 2、位 9、pad 38。按 [Intel 公共寄存器算法](https://codebrowser.dev/linux/linux/drivers/pinctrl/intel/pinctrl-intel.c.html#201) 计算，以下均相对 0xe0d10000。

|寄存器|偏移|启动检查或操作|
|---|---|---|
|PAD_OWN|0xb0 + (1+3+1)×4 = 0xc4|前两组分别用 1、3 个字，C9 在第二个字 [7:4]，要求 0|
|PADCFGLOCK / TX|0x120 / 0x124|配置锁置位时只复用兼容 DW0，绝不改锁或 TXSTATE|
|HOSTSW_OWN|0x148|独占且 PAD_OWN 通过后，屏蔽中断，再置位 9 并回读，退出还原|
|GPI_INT_STS / EN|0x208 / 0x218|位 9，状态 W1C，使能读改写，退出恢复原位|
|PADCFG_DW0|read32(0x0c) + 0x260|要求 REVID[31:16] ≥ 0x94，按 16 B 步长检查窗口边界|

仅使用聚合 GPI0 路径。配置 GPIO 输入、TX 禁用、RXINV=1、RXEVCFG=0，清直接路由。分发依据 [Intel pinctrl 的状态与使能交集](https://codebrowser.dev/linux/linux/drivers/pinctrl/intel/pinctrl-intel.c.html#1300)，无须判断 RXSTATE 位于反相前或后。首次使能保留 RESET 期间产生的状态。认领后屏蔽本位，读设备，W1C 本位并重开。锁定时要求输入、反相、触发和路由字段全部匹配，使能须可回读。[Intel 锁说明](https://www.intel.com/content/www/us/en/developer/articles/technical/software-security-guidance/technical-documentation/gpio-configuration-best-practices.html) 未给出本机完整 EDS，锁定时的实际中断投递、固件对 HOSTSW 的使用和 RXSTATE 采样点均待实测。PADBAR=0x700 仅为夹具。

## Boot #2 后的诊断

在服务存续期间用 `ioreg -r -n FLMHLpss -lw0` 读取 `FLMHDiag`。工作循环在 waiting_reset、streaming、retry、fault 发布新字典。保留最后一次快照，计数截至快照时刻，普通输入不刷新，不跨卸载或重启保存。

- `failure`、`retries`、`hid_wake_step` 标记失败位置和退避进度。power_state 从 0 起依次为 off、resetting、streaming、fault，hid_state 为 cold、resetting、streaming、asleep、fault。
- `pci_pmcsr_before` 记录当前尝试开始时的值，`pci_command`、`pci_pmcsr` 记录回读值（Boot #3 对应的预期变化为 11 → 8）。`i2c_*` 记录探测、配置与传输。i2c_abort_src 保留本次唤醒最近一次清除前的中止源。i2c_last_result 从 0 起为 ok、invalid、nack、arbitration、abort、timeout、offline。探测未完成时未读的探测字段为零，不访问不可用的内核寄存器。
- `gpio_*` 记录社区、锁、所有权、使能和状态。dw0_after 为准备阶段的回读，hostsw_before、int_en_before 保留接管前状态。故障清理后当前值可能已恢复。不能安全解析 pad 时省略对应读数。
- `hid_desc_words` 为按小端解出的 15 个十六进制字，未读到完整描述符时全零。hid_desc_ok 表示头部契约通过，reset_done 表示已收到零长度响应。irq_total、irq_claimed、irq_spurious 统计在线回调、实际认领和未认领次数，包含共享中断。
