# FLMH 2024 · Meteor Lake P · 25G342

## 本机只读快照（2026-12-27）

- `ioreg -p IODeviceTree -rn I2C0 -lw0` 的 assigned-addresses 为 `10a80082 40000000 00002919 00000000 00100000`。按本机小端 32 位单元解码，PCI 配置寄存器 0x10 的 BAR0 为 0x4019290000，长度 0x1000。IODeviceMemory 另列 275300024320 / 4096。地址仅作快照，映射使用 PCI resource。IOService 中 I2C0@15 为 pci8086,7e78，io-apic-0 specifier 首字为 0x20。
- `ioreg -rn I2C0 -lw0` 给出 FS_HCNT=100、FS_LCNT=200、SDA_HOLD=65542。TPDX 的 i2cAddress=93、gpioPin=73、gpioIRQ=8。HID 描述符字段及报告快照见[说明](../README.md)。
- `ioreg -p IODeviceTree -rn GPI0 -lw0` 的 INTC1083 有五段 64 KiB 窗口，首段 3771793408（0xe0d10000），后续逐段加 0x10000。唯一 io-apic-0 specifier 为 `0e00000007000000`。订阅该提供者的 **index 0**，父中断号 14。8 是现役逻辑 IRQ 标签，不能据此设置 APIC。当前 GPI0 已有客户端，隔离驱动遇此条件拒绝接管。
- 仓内 [SSDT-TPDX.dsl](../../matebook14-native/board/flmh-2024/acpi/ssdt/SSDT-TPDX.dsl) 的 _CRS 明列 7 位 0x5d、400000 Hz、GPI0 pin 0x49、Level、ActiveLow、ExclusiveAndWake。未执行 AML 或测量电平。

## 依据公开寄存器定义推导

[PCI 设备表](https://codebrowser.dev/linux/linux/drivers/mfd/intel-lpss-pci.c.html#492) 将 7e78 指向 bxt_i2c_info（133 MHz）。[LPSS](https://codebrowser.dev/linux/linux/drivers/mfd/intel-lpss.c.html#44) 的 private 区为 BAR0+0x200，长 0x100。0x204 为 RESETS，0x240/244 为 REMAP_ADDR，**0x800 是 iDMA 起点**。0x2fc CAPS[7:4] 为 0 表示 I2C。上游对 I2C 跳过可编程分频器，未证明 0x208 GENERAL 的机型语义。PIO 不写 0x200 时钟参数、0x208、REMAP 或 iDMA。以 PCI 内存解码、PM 供电及固定输入时钟可用为前提。

[DesignWare](https://codebrowser.dev/linux/linux/drivers/i2c/busses/i2c-designware-core.h.html) 的 COMP_TYPE 在 0xfc，应为 0x44570140。要求上电时已能读取。复位低两位拉低、读回、等 1 µs、释放，保留 DMA 位。禁用并等 ENABLE_STATUS，屏蔽和清除中断，写 CON=0x65、TAR=0x5d、FS 高低计数及 SDA_HOLD，启用并等确认。PIO 用重复起始、最终 STOP、单个在途读及有界等待。400 kHz 是目标配置，未测 SCL 波形。

[MTL-P 表](https://codebrowser.dev/linux/linux/drivers/pinctrl/intel/pinctrl-meteorlake.c.html#343) 的 INTC1083 指向 Community 0，CPU/V/C 分别含 5/24/24 个 pad。GPP_C 的 ACPI 基号为 64，硬件起号 29。因此 73 → 组 2、位 9、pad 38。按 [Intel 公共寄存器算法](https://codebrowser.dev/linux/linux/drivers/pinctrl/intel/pinctrl-intel.c.html#201) 计算，以下均相对 0xe0d10000。

|寄存器|偏移|启动检查或操作|
|---|---|---|
|PAD_OWN|0xb0 + (1+3+1)×4 = 0xc4|前两组分别用 1、3 个字，C9 在第二个字 [7:4]，要求 0|
|PADCFGLOCK / TX|0x120 / 0x124|位 9 均为 0|
|HOSTSW_OWN|0x148|位 9 为 1，禁止强夺 ACPI 所有权|
|GPI_INT_STS / EN|0x208 / 0x218|位 9，状态 W1C，使能读改写，已启用则拒绝|
|PADCFG_DW0|read32(0x0c) + 0x260|要求 REVID[31:16] ≥ 0x94，按 16 B 步长检查窗口边界|

仅使用聚合 GPI0 路径。配置 GPIO 输入、TX 禁用、RXINV=1、RXEVCFG=0，清直接路由。模拟假定 RXSTATE 在反相后置位，退出恢复原 DW0。**未实机读取** REVID、PADBAR、所有权、锁、GPI 路由或 RXSTATE。测试的 PADBAR=0x700 仅为夹具。还需验证其他组中断共存、睡眠唤醒路由、固件恢复及电源时序。没有直接访问物理内存或更改运行中的设备。
