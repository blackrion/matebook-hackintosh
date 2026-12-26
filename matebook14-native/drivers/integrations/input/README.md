# INTC1083

VoodooGPIO 基点 fa247b0。将 MeteorLakeP 源放在 VoodooGPIO 的平台子目录，复核头文件路径及 INTC1083 匹配表。GPP_C_9 的 ACPI pin 0x49 映射到硬件 pin 38。分别验证 GPIO 中断、PTP 开关和 LPSS D3 恢复。避免把触屏兼容性假设沿用到其他 BIOS。

## 实机中断实测记录（2026-12-26）

- 静止无触碰：`I2C0@15`（`8086:7E78`，`TPDX`/`GXTP7863`）为 `0 irq/s`，不阻塞空闲 `PC3–PC10`。
- 滑动触控板：`GPI0` 38–79 irq/s 时 `I2C0` 放大至 1220–2374 irq/s（固定 `30:1–32:1`，32 字节 HID 报告几乎逐字节进中断）。待下次随 `VoodooI2C` 上游源码重建时核验 DesignWare I2C FIFO 水位与中断合并，不在无上游源码树时盲写未编译补丁。
