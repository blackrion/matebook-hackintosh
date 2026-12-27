<!-- SPDX-License-Identifier: MIT -->
# MateBook 14 2024 外设接管盘点

2026-12-27，Tahoe 26.7.3 / 25G342，当前运行系统。只读检查 IOService 树、父子关系、Bundle ID 和 HID 用途。没有注入按键、写 EC、打开摄像头或改变照明。绑定状态只代表这一轮启动。

|设备|本机实测|接管判断与最小路径（待验证）|
|---|---|---|
|内建键盘|PS2K → AppleACPIPS2Nub → ApplePS2Controller → ApplePS2KeyboardDevice → ApplePS2Keyboard。控制器和键盘分别来自 `as.acidanthera.voodoo.driver.PS2Controller`、`as.acidanthera.voodoo.driver.PS2Keyboard`。IOHIDKeyboardEventDevice → IOHIDInterface (1/6) → AppleUserHIDEventDriver，类 AppleUserHIDEventService，`com.apple.AppleUserHIDDrivers`。|上层为系统 HID，未见 AppleHIDKeyboard。PS/2 仍依赖第三方。替换范围限于控制器、扫描码和 HID 键盘报告，保留系统事件服务。先对照修饰键、重复、LED、睡醒释放，再切换唯一生产者。|
|Fn、EC、媒体键|HWEC (PNP0C09) → AppleACPIEC。WMI1 (PNP0C14，HWMI) 无子服务。PS2K 的 DeviceUsagePairs 只有 1/6。PWRB → AppleACPIButton 的 12/1 属于电源键，另一个含 12/1 的设备属于 HS04 USB Receiver。|EC 驱动已绑定。静态树无法逐键判定 PS/2 扩展码、EC 通知或固件本地处理。逐键关联按下和释放、EC Notify 与系统消费事件。仅给缺失的事件补标准 Consumer Control 报告，排除双发。|
|键盘背光|IOResources → FLMHSmcSensors (`com.flmh.FLMHPlatform`) → FLMHKeyboardHID → IOHIDInterface、IOHIDLibUserClient。产品 FLMH Keyboard Backlight，ACPI，FF00/0F，最大 Feature 4 B，输入和输出均为 0 B。|平台桥仍在，不能据此推断媒体键通路。保留最小 EC 读写及 Feature 接口，核对系统亮度读回、档位、空闲熄灯和唤醒。AppleBacklightDisplay 属于屏幕。|
|FHD Camera|14500000，USB 3277:00A0，AppleUSBHostCompositeDevice。接口 0、1 分别为 0E/01、0E/02，均见 UVCAssistant，类 AppleUSBHostFrameworkInterfaceClient。|控制和流接口均由系统 UVC 路径打开，树中未见第三方相机驱动或 AppleUSBVideoSupport。无需新增驱动。采集、权限、帧率和恢复待测。|
|环境光|ALSD (ACPI0008) → AppleLMUController，`com.apple.driver.AppleSMCLMU`，HIDServiceSupport=Yes，AmbientLightSensorHID.plugin。ALSD 同时显示 `_STA=0`。系统另有 VirtualSMC → AppleSMC 和 FLMHSmcSensors。|原生类已绑定。未证明有效照度样本，也无法从共存关系判定传感器来源。先核对 ACPI 状态、明暗变化与 lux 时间序列，必要时仅补真实传感器数据源，保留 AppleLMUController。|

## 复查

```sh
sw_vers
ioreg -p IOService -w0
for node in PS2K HWEC WMI1 PWRB FLMHSmcSensors 'FHD Camera' ALSD; do
    ioreg -rn "$node" -lw0
done
```
