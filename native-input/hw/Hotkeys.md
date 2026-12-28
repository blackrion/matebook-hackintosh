<!-- SPDX-License-Identifier: MIT -->
# FLMH-XX-PCB 键盘热键核验

2026-12-28，Tahoe 26.7.3 / 25G342。只读检查当前启动的 FLMHKeyboard。IORegistry 中的 FLMHUnknownScans 有 18 条，交替出现 E077 和 E0F7 共 9 对。断码高位与 Set-1 一致。缺少逐键标签，**物理键待机主确认**。不合成 Fn、Globe、触控板开关、截图、亮度或背光动作。未知码仍走原有清键保护，可能释放同时按住的其他键。

## 报告与映射

实机 AppleUserHIDEventDriver 已匹配，DeviceUsagePairs 为 01/06 和 0C/01。ID 1 含 Page 07 的 232 位键盘位图。ID 2 是 Page 0C 的单个 16 位小端选择器，Usage 和 Logical 范围均为 0000–022A，释放为 0000。以下 Usage 均在实机 IORegistry 的 Elements 中查到，含 ID 2 上界 022A。元素存在只能证明系统已解析描述符。能否触发系统动作还要逐键观察。

|动作|Set-1 按下 / 松开（十六进制）|HID 页 / Usage（十六进制）|
|---|---|---|
|F1–F10|3B–44 / BB–C4|07 / 3A–43|
|F11、F12|57、58 / D7、D8|07 / 44、45|
|音量加、减、静音|E030 / E0B0，E02E / E0AE，E020 / E0A0|0C / E9、EA、E2|
|上一曲、下一曲|E010 / E090，E019 / E099|0C / B6、B5|
|播放暂停、停止|E022 / E0A2，E024 / E0A4|0C / CD、B7|
|屏幕调亮、调暗|本机未证实对应 E0，只有合成 EC 测试|0C / 6F、70|
|键盘调亮、调暗|本机未证实对应 E0，只有合成 EC 测试|0C / 79、7A|

对照 [Set-1 多媒体表](https://sys-sideshow.cs.tu-dortmund.de/lehre/ws26/bsb/aufgaben/1/ps2keyboardset1.html)、[USB HID Usage Tables §15](https://usb.org/sites/default/files/hut1_2.pdf) 和本机 SDK IOHIDUsageTables.h。所查 Set-1 表未给出 E077 的功能。不能从 Consumer Usage 反推扫描码。[Apple 公开 IOHIDEventService](https://github.com/apple-oss-distributions/IOHIDFamily/blob/main/IOHIDFamily/IOHIDEventService.cpp) 对 AppleVendorTopCase 的 KeyboardFn 有专门判断，不能据此推定 25G342 用户态驱动的 Globe 行为。本描述符未声明厂商页，普通 F 键保持独立。生产 EC 表为空，未接入 EC 通知。

## 固件与背光边界

- 只读反编译历史 DSDT-FLMH-SCOPE.aml（SHA-256 `f3caaf236fdf82e39be410aad8b69a22183b8d2fdce68350454ff4a7953bb13b`，非当前固件转储）。PS2K 为 MSFT0001 / PNP0303，端口 60、64，IRQ 1。[SSDT-PS2VIS](../../matebook14-native/board/flmh-2024/acpi/ssdt/SSDT-PS2VIS.dsl) 只控制可见性。
- DSDT 的 _Q0A / _Q0B 标记 Fn+F1 / F2，分别走 BRTN(87 / 86) 或 GFX0.AINT 调暗 / 调亮。_Q10 / _Q12 / _Q13 标记 Fn+F7 / F9 / F10，分别设置 WMEN 0287 / 0289 / 028A 并 Notify(WMI1,A0)。没有对应 E077 的证据。EC 查询编号、WMI 事件值与 PS/2 码分开处理。
- 历史 [FLMHSmcSensors](../../matebook14-native/drivers/FLMHPlatform/FLMHSmcSensors.cpp) 的背光 Feature 接口经 flmhKeyboard 访问 WMI1.WMAA。当前 [平台驱动](../../native-platform/README.md) 管理 KeyboardBacklightLevel 0/1/2，WMAA 02 06 读回、02 07 写入。实机只读值为 0，BacklightRestoreFailed 为 No。键盘 ID 1 的 LED 输出仅管 Num/Caps/Scroll。未增加 WMAA 写入方，未验证系统自动调光或物理档位变化。

## 逐键取证

从仓库根目录运行 `python3 native-input/scripts/keyboard_snapshot.py`。保存基线，分别单按、松开一个有明确标签的键及其 Fn 组合，等待约一秒再读。记下 Fn 锁状态、未知环增量、系统音量或亮度变化与背光档位，重复比对，排除固件已执行或双发。不要仅凭一次时间重合绑定。当前启动缺少新版属性时仍可检查元素和未知环。

新版 START=1 在 FLMHKeyboard 下发布只读 FLMHKeyboardStats。统计只在串行工作循环计数，无新增按键分配。每 40 次 25 ms 在线定时回调按需发布完整快照，电源转换与定时恢复时也刷新。分配失败保留上一份，下一次再试。与即时未知环可能相差一个周期。

|字段|计数口径|
|---|---|
|keyboard_frames、consumer_frames|handleReport 成功的 ID 1、2 报告，含松键、未知码保护和睡眠清零。不能据此证明发生过非零媒体动作|
|unknown_scans|未知环累计条数，按下和松开分别计数|
|last_e0|最近完整 E0 原码，含断码和假 Shift，初始为 0|
|led_syncs|0xED 与参数均获 ACK 的次数，含启动和恢复|
|irq1|在线中断回调的正 count 之和，含合并中断，不含主动排空|
|recoveries|控制器进入故障恢复次数，含重试失败，不计正常睡醒或普通未知码|
