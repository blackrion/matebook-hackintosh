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

五个配置均在临时目录生成。daily-native 为静态基线，lab-e1-zerocopy 添加 intelxe_surfvram=2，lab-ui-pcore 去掉 -hctput，lab-s0ix 增加四个实验表，lab-nmtrust 仅增加禁用的审校条目。[审计工具](../drivers/integrations/trust/audit.py)默认 dry-run，只检查临时目录中已有构建的 plist、签名、kmod 与哈希。ocvalidate 只验证配置结构，不确认 EFI 资源齐全或可启动。
