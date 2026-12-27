# Stage 1.3a · Tahoe 25G342 x86_64 离线骨架

在仓库根目录运行 `native-kext/scripts/verify_abi_and_build.sh`。需要匹配的系统、
KDK、Xcode 命令行工具和 Python 3。产物位于本目录的 `build/`。严禁部署本阶段产物。

## 内核证据

`abi/25G342/verify.py` 读取 KDK 的 x86_64 Mach-O。用 nm 定位 gMetaClass、
superClass 和虚表，按 otool 外部重定位或本地指针解析继承关系。下表地址指向
MetaClass 构造函数调用 OSMetaClass C2 前的 movl 指令。x86_64 的 ecx 传入
classSize，前三个参数分别为 this、类名和父类元对象。IOAccelerator 取 C2，其余取 C1。

| 类 | movl 地址 | classSize |
|---|---|---|
| IOAccelerator | 0x24c3f | 0x88 |
| IOGraphicsAccelerator2 | 0x3a283 | 0xdd8 |
| IOFramebuffer | 0xbe55 | 0x1d0 |
| AppleGraphicsDeviceControl | 0xe0f | 0x110 |
| IntelAccelerator | 0x1f543 | 0x3740 |
| AppleIntelFramebuffer | 0x211ce | 0x9338 |
| IntelFBClientControl | 0xa59fe | 0x110 |

私有类只声明不透明存储。禁止直接访问成员、增加虚函数或单独链接 clang 的中间结果。
构建脚本保留 clang 发出的本类覆盖项，从 KDK 逐槽生成其余继承符号引用，再链接
MH_KEXT_BUNDLE。检查最终虚表的地址点（表首 + 16）、所有槽和尾零，另查 start、
stop、newUserClient、5/6/8 工厂、显示模式和 AGDC 的参考槽。IOFramebuffer 使用
SDK 完整声明。nm -ju 的导入逐项对照 kernel、IOGraphicsFamily、IOAcceleratorFamily2
和 AppleGraphicsControl 插件 AppleGraphicsDeviceControl 的 nm -gjU 导出集合。

XeGraphics 和 XeFBClientControl 采用抽象元类，不能实例化。前者保留 17 个纯虚槽，
另将无导出且返回类型未确认的 tmpTotalVRAM、totalTextureMemory 两槽标为纯虚。
后者保留 0x850 纯虚槽。所有 start 均返回 false。未提供可加载的模块初始化流程。
导出集合匹配只验证符号存在，未验证启动集合链接、KPI 访问策略或硬件行为。

## 用户态证据

XeMTLDriver.bundle 使用 ad hoc 签名。校验器通过 NSBundle 加载本地产物，检查
主类、DSC 中 Metal 基类链、实例大小、五个方法编码及 IOAccelerator 三个创建函数。
不创建设备，不发命令。队列和 fence 返回 nil。未验证系统自动发现或沙盒加载。
