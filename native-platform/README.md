# FLMH 整机只读审计 · Stage 3b / 4c / 5a

在仓库根执行 `native-platform/scripts/run_platform_audit.sh`。依赖本机 Python 3、Xcode 命令行工具及 FLMH 只读 sysctl。每次打印私有目录 `/tmp/native-platform-audit/run.XXXXXXXX`。先取 counters，再跑遗留资产门禁和离线测试，随后生成 power.json、hardware.json、ledger.json。两次 IORegistry 枚举有时间差，热插拔时重采。原始注册表不落盘。报告含本机设备和阻睡进程名，分享前脱敏。无需提权，不触发睡眠、不启停音频流、不部署。MIT 许可。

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
