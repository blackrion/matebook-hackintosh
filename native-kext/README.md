# XeGraphics、XeFramebuffer 与 XeMTLDriver · 7D55 / Tahoe 25G342

按[整机路线图](../docs/native-macos-roadmap.md)分工，`XeGraphics` 负责 Family2 资源与任务隔离、GuC 提交、硬件完成和恢复，`XeFramebuffer` 负责显示事务与锁存。M2A 通用提交已合入 `44185205`，目前只有离线证据。M2B 在 [XeMTLDriver](XeMTLDriver/) 接入[用户态编译与编码](../native-metal/README.md)，用普通进程验证系统默认设备、队列、GPU 完成回调和像素回读。

[隔离启动记录](docs/TIER3_COLD_BOOT_25G342.md)中，Boot #13 的 M1 探针在首次 DMA 绑定时 panic。Boot #14 记录的是离线候选，尚需实机逐项验证握手、MI、拷贝、计算与渲染。下文的 Boot 编号和旧阶段只记录各自版本的证据。

## XeMTLDriver · 进程级原生 Metal 实验

默认情况下 `XeMTLDevice +allocWithZone:` 返回 `nil`。只有进程变量 `XE_MTL_LIVE` 严格等于 `1`，或 `/Library/Preferences/org.hacktion.xemtl.enable` 可读，才允许分配。全局开关会影响 WindowServer，仍须保持关闭。旧的 `XE_METAL_LIVE` 属于原型测试脚本，不控制此设备。设备初始化前检查 Mach 端口和 `XeGraphics` 服务身份。下文历史阶段的禁用描述仅对应当时的快照。

隔离环境的 [xe_metal_live_probe](tests/xe_metal_live_probe.m) 内嵌构建时生成的 `vec_add` 和 `tri_render`。通过系统插件发现后才可逐项运行 `XE_MTL_LIVE=1 ./xe_metal_live_probe --stage device`，再依次选择 `blit`、`compute`、`render`、`iosurface`。每次都用默认设备的 registry ID 核对 `XeGraphics` 服务和 UMA。`--default-device` 独立检查普通进程冷启动，拒绝环境变量和全局标志。默认发现尚未开放，不能用显式启用模式替代这项验收。计算探针在同一队列连续提交上传、计算、回读三个命令缓冲区，中途没有 CPU 等待。检查 Private 资源、回调次数、错误、10 秒回调超时和尾组未写区域。保存同次运行的日志、IORegistry、返回值及故障计数，失败或超时即停。`all` 只在各项独立通过后运行。脚本不会部署插件或创建全局标志。

### 本机 25G342 x86_64 私有 ABI

- `MTLIOAccelBuffer` 的 `initWithDevice:pointer:length:options:sysMemSize:vidMemSize:args:argsSize:deallocator:` 和 `MTLIOAccelTexture` 的普通、IOSurface 初始化器自行填充 `IOAccelNewResourceArgs`。公共部分大小 `0x68`，以字节偏移列出。`+00/+04` 是两项 u32，`+08` 是四项 u16，`+10/+18` 是显存和系统内存的行跨度（Buffer 是整段字节数，普通 Texture 是每行字节数，分配总长另存 `+50/+58`），`+20` 是四项 u8，`+24` 为 u32，`+28/+30/+38` 为三个 u64（后两项为指定 GPU VA 及长度）。`+40` 是 40 字节联合体。Buffer 存两指针、两长度和尾字段，IOSurface 子资源为 `type=0x82`，从 `+40` 开始依次写 ID、plane、field、零。所有偏移均为十六进制。无需 ICL 厂商尾部。
- `MTLIOAccelResource` 从 `clientSharedRO+0x100` 取得 32 位 ID。`resourceID`、`gpuAddress`、`resourceRef` 分别读 `_res+0x30/+0x48/+0x70`。ICL 向 `unsigned IOAccelResourceListAddResource(list, info, unsigned flags)` 传入 `_res+0x20` 处的内嵌描述符，`info+16` 是 ID。用真实 DSC 的 `IOAccelResourceListInit/AddResource` 离线验证重复登记时合并标志、同桶链表及 88 字节组布局。读用 0，写用 1，可能写入的 A64 绑定保守登记为写。
- 两个初始 shmem 均按 ICL 取 `0x20000`。检查剩余空间，必要时增长，再把当前指针传给 `beginSegment:`，登记资源，写入 24 字节命令并更新指针，调用 `endCurrentSegment`。提交前刷新 CPU 缓存，完成回调在父类发布完成前刷新写集。每次编码独占一块 `0x7000` 字节资源。前 `0x6000` 字节供 `nm_rebase_dispatch` 和 `nm_encode` 使用，跨引擎时由后继批等待前驱 `+0x6000` 的 GPU 写入。绘制前的清屏走 BCS0，Load 保留附件。

### 已覆盖范围与待验收项

[离线回放](tests/metal_replay.m) 加载签名 bundle，用内存分配器和提交接收器代替真实连接。三种编码器生成复制、填充、两次计算、清屏、直接及索引绘制，检查包头、地址、末尾、跨引擎等待及实际 `XeBatchExec`。内核仿真检查 BBS 与完成事件，不解释 ISA 或验证 GPU 像素。实机尚需验证 Family2 分配和回收、命令队列通知、跨队列依赖、缓存可见性、GPU 故障处理与全部探针读回。

构建将 `build/XeMTLDriver.bundle` 与 `build/prototype/XeMTLDriver.bundle` 分开。前者只进入原生回放和隔离审查包。后者编入 `XE_PROTOTYPE_TESTS`，仅用于历史基准和原型对照。正式插件的同步、异步及描述符入口共用同一工厂。PSO 按线程组三维尺寸及尾组掩码缓存变体，提交时重定位独立的 ISA 副本。旧归档不能恢复此类状态，要求严格命中或请求未实现的反射选项时返回错误。

当前能力为单层单采样 2D、线性 IOSurface（含 NV12/P010 分平面布局）、私有纹理 Tile4、每组最多 64 线程、整数视口、三角形与三角带、直接绘制的非零 `vertexStart`、独立的 D32 比较和深度写入、S8 Equal。独立计算线程可使用带网格边界检查的尾组。依赖共享内存、屏障或特定局部线程几何的非整组调度仍受限。未覆盖 MSAA、间接资源 ID 和完整模板状态，不声明 Mac2 能力。`_MTLDevice newLibraryWithSource:options:error:` 经 `compilerTask:` 进入系统编译路径，未确认会回调 `newLibraryWithData:error:`。当前只验收预编译 metallib 的 AIR 路径。禁止凭离线结果启用桌面。

## XeBatchExec v1 · 25G342 通用批提交（离线）

M2B 的用户态编码器应包含 [`Segment.h`](XeMTLDriver/Segment.h)。在第一块 shmem 的 `[begin,end)` 内按 4 字节对齐连续写入 `IOAccelKernelCommand`。`XeBatchExec` 为 6 个小端 `uint32_t`，无指针和填充。

| 字节偏移 | 字段 | 值 |
| --- | --- | --- |
| 0 | opcode | `0x58454201`，低字节为版本 1 |
| 4 | bytes | 24 |
| 8 | engine | 0 RCS0、1 CCS0、2 BCS0 |
| 12 | batchResourceID | 当前 Shared 的 Family2 NewResource ID，必须列入本段 prepared list |
| 16 | batchOffset | 资源内字节偏移，8 字节对齐 |
| 20 | batchBytes | 至少 4 字节，4 的倍数，包含末尾 `0x05000000` |

Queue Submit 使用 Family2 的 8 字节头加 `count` 个 24 字节项，回调 cookie 由父类处理。用户态负责批内指令、依赖同步和提交后不再改写批内存。内核验证范围和末尾，刷新缓存并发出 PPGTT BBS。它不会冻结用户批或逐条验证 GPU 指令。旧 `XeInlineMI` 探针继续使用私有快照和原有校验。

每个客户端按需扩展至 4096 个资源，每个描述符最多 512 MiB。32 个 GuC 槽中第 0 槽保留给显示。每槽最多 32 个 Family2 在途任务。GPU 在各槽分别写入 token 和事件戳，IRQ 只向 Family2 发布有序完成的前缀。VM 有任务在途时暂缓回收映射。未收到注销确认的上下文保留到 GT 停止。单槽超时撤销该槽全部待处理任务。

只读核对了 KDK Family2 的 `0x6fbb0`、`0x77cb0`、`0x7c770`，以及 Metal 的设备初始化、资源、缓冲、纹理和批量提交入口。Device 11 `Caps` 是 ICL 扩展，转交父类并保留其错误码。`MetalPluginName=XeMTLDriver` 和 `MetalPluginClassName=XeMTLDevice` 不变。真实插件发现、资源映射、GPU 权限隔离、跨进程同步、错误回调及桌面运行仍需隔离实机验收。

## XeTier3 Boot #8 显示事务队列

WindowServer 的 12/12 个主线程样本均在等 Family2 四槽队列。Boot #9 候选将提交与
执行分开，无 GPU fence 的显示更新在真实 Pipe A VBlank 退休。内部线性扫描只开放
已准备的全屏 BGRA8 主面。双端须配套使用 XeConnectDisplayV4。
[反汇编、离线回放与实机待验项](docs/TIER3_COLD_BOOT_25G342.md)。
Boot #9（`34f2dde9`）已进入桌面，双 GT GuC 上线且显示事务正常退休。用户 GPU 命令完成、像素正确性和持续 120 Hz 刷新仍需分别验证。

## XeTier3 Boot #7 首次打开显示服务

修正 Family2 模式回调的布尔返回值，分离帧缓冲和显示管线的 VBL 注册，
补齐内部扫描面映射与 WindowServer 显示客户端入口。离线验证可以重现旧 ABI 缺陷。
现场缺少停机栈，尚未验证冷启恢复。详见[逐地址证据与复测条件](docs/TIER3_COLD_BOOT_25G342.md)。

## XeTier3 Boot #6 冷启计时与首轮 IRQ 之后的诊断

首轮黑匣子在 GGTT 预留标记后仍记录了 2.682 秒内核消息，照片显示两端随后上线且首轮 IRQ 返回。
现已合并 ADS 清零、批量缓存 DMA 地址、补齐 7D55 电源与中断处理，并增加独立 t3s 快照。
[25G342 证据、寄存器差异和复测方法](docs/TIER3_COLD_BOOT_25G342.md)。
仅离线验证，尚无新启动耗时或冻结根因的实机结论。

## XeTier3 Boot #5 上线后停滞

交接照片记录两端 Online，两个 GuC 状态均为 `0x8002f034`。本次修复 Family2 设备名称空指针，
拆分中断应答与显示通知，增加启动首轮采集。双 Kext 同步改为 `XeConnectDisplayV3`，需配套审查。
[25G342 调用点和复测边界](docs/TIER3_COLD_BOOT_25G342.md) 与
[黑匣子模板](scripts/tier3_blackbox/README.md) 记录了可验证的下一步。未部署，尚无修复后启动证据。

## XeTier3 Boot #4 冷启阻塞排查

Boot #3 的 XeFramebuffer 已亮屏，XeGraphics 停在 GGTT。Boot #4 启动约四秒后停止写盘，
没有最后一个驱动步骤或栈。隔离版增加 XeFB / XeGFX 单行检查点，限制 GSM 扫描和固件忙等，
按页映射扫描面，延后加速器匹配与 MSI 使能。详见
[实机证据、冷启接管规则和逐项复测表](docs/TIER3_COLD_BOOT_25G342.md)。
新接管路径仅完成离线验证。硬件 VBlank、GuC、亮度、Family2 和系统 Metal 需分别验收。

## Phase B13 · 反射批、只读程序页与动态 DPT（离线）

完整门禁在离线设备上拦截 XeMTLDriver 的 generic 传输，调用同一 bundle 的
`nm_encode`。六个反射用例包括两个系统库，另有 Gen4 八路混合顶点、四 MRT 与 PCF。
另用同版编译器编码 SLM、4× MSAA、16/32 位索引和三种拷贝。连同 B12 三路并发基线，
17 份批在仿真 GuC 环逐字比对并退休，RCS 9、CCS 4、BCS 4。1,829 次拒绝按输入计，
不重复累计不同 sanitizer 的运行结果。没有执行 EU 指令或验证像素。

- MI 仍限 128 DWORD。结构化批最多 384 DWORD，其中 Gen4 实测 318 DWORD。
  校验按包消费状态设置、可选采样器、深度、变长顶点流、索引及直接绘制或 walker。
  BCS 校验 1–256 行的 Linear / Tile4 布局、跨度及 PPGTT 完成写。
- 反射路径采用 XeBase 固定布局，保守要求从 +0x6000 至 +0x1e0000 的完整数据区驻留。
  +0x1000、+0x2000 为带阶段类型的只读 ISA，+0x3000、+0x5000 为只读状态，
  +0x4000 是可写同步页。执行权限由校验器按映射类型判定。逐页检查 PTE，
  拒绝本地址空间内同一设备页的可写别名。跨地址空间别名隔离和间接状态内容仍需可信提供者保证。
  只支持编码器发出的关闭 GS 状态。用户 MMIO、间接调度及任意用户 ISA 均未开放。
- 25G342 的 IOSurfaceRoot::lookupSurface 在 0x1666a 调用 tryRetain。
  共享客户端以打开任务查询并比较缓存对象身份，释放查找引用。仅当显示上下文实际等待
  同一表面及描述符的生产者时，才可交接全屏 RGB10A2 Tile4。静态资源排空且 GOP
  交还成功后独占三个 DPT 槽，独立 DMA 引用保留至下一帧锁存或确认交还 GOP。
- 仿真覆盖未授权任务、ID 复用、失败回滚、两次提供者直翻和原有 1,200 帧循环。
  内核 Family2 的真实任务权限、静态资源排空、DMA 一致性、可信程序来源及硬件首启均未签收。
  `boot_ready=false`。所有检查均在 `XE_METAL_LIVE=0` 下执行。

完整脚本检查临时双包。保留审查副本时，在本目录执行以下命令。

```sh
for mode in 0 1; do
    XE_REVIEW_DIR="$PWD/build" XE_STAGE_ALLOW_START=$mode bash scripts/stage_usb_package.sh || exit 1
done
python3 -B scripts/preflight_tier3_volume.py > build/preflight-b13.json
```

## Phase B12 · Xe-LPG 限定批提交与动态 Tile4 交接（历史基线）

完整验证脚本用本次编译的 tri_render 和 vec_add 调用 XeMTLDriver 的实际打包函数。
在插入可选 MMIO 计时指令前取出三种批。三角形、向量加法和 Linear → Tile4
分别为 246、69、28 DWORD。三路并发进入独立 PPGTT 和 GuC 环，逐字比较后逆序退休。
仿真只验证提交、等待和完成协议，未执行 EU 指令或验证渲染像素。

- 保留 MI 的 128 DWORD 上限。新批最多 256 DWORD，按 gen125 包逐条匹配长度、顺序与字段。
  RCS0 接受三角形或 vec_add，CCS0 只接受 vec_add，BCS0 只接受 XY_BLOCK_COPY_BLT
  及配套 MI_FLUSH_DW。保留原有 MI 子集。未开放 XY_FAST_COPY_BLT、用户 MMIO、间接调度。
- 渲染的绑定表和指令基址固定。计算的三个指针、拷贝源和目标允许重定位。
  扫描器核对整个区间的驻留、访问类型和每页 PTE。程序和间接状态必须由可信提供者
  以匹配的类型独立导入并置为 GPU 只读，提供者须排除可写别名。用户不能从提交列表声明可信程序。
- 启动表面交还 GOP 并排空静态用户后，可独占复用原有三个 64 KiB DPT 槽。
  按实际页地址构造 BGRA8、RGB10A2、NV12、P010 的 Tile4 映射，最大 2880×1920。
  直接锁存只接受全屏 RGB10A2。其他格式由合成器读取，不能按 RGB10A2 解释。
- SurfaceExchange 以 IOSurfaceID、正在写入的生产者戳及任务已授权描述符匹配同一发布。
  读者建立独立 PPGTT 映射。提交翻页还要核对显示上下文等待的生产者和读者戳。
  客户端可提前释放。待显示和正在扫描的槽各自持有底层页，下一帧锁存或确认交还 GOP 后回收。
- tests/bringup.cpp 覆盖 698 个畸形输入、200 个表面循环 1,200 帧、第三方 CCS 超时、
  睡醒重注册、槽耗尽及整池清零。测试用的 ID 和物理地址由虚拟板提供。

真实 Family2 提供者仍使用启动表面，尚未接入可信程序页来源、系统 IOSurfaceID 授权解析和
动态槽接管。普通用户不能直接提交任意着色器。真机缓存一致性、显示时序和首启均未签收。
`boot_ready=false`。全部验证保持 `XE_METAL_LIVE=0`。

## Phase B11 · 受限 MI 批与共享表面交接（历史基线）

`xeEncodeInline` 使用既有两页提交结构。Xe 队列回调只接收当前连接准备的 1–32 个资源。
每个 PPGTT 同时最多一个在途批次。切换 RCS0、CCS0、BCS0 前必须成功注销空闲槽。
命令页可被用户改写，内核只读一次，校验快照后向私有 ring 写入指令。上限 128 DWORD，
只接受 NOOP、PPGTT DWORD STORE/COPY 和唯一末尾的 BATCH_BUFFER_END。拒绝寄存器访问、
GGTT、嵌套批和未列出的指令。尚未开放 3D 绘制、COMPUTE_WALKER 或任意着色器提交。

跨连接以已授权的完整内存描述符匹配主表面。合成器等待内核生成的 GGTT 完成戳，
直到读者退休才允许复用生产者戳。每个映射独立持有 DMA 和 IOSurface 引用。
BGRA8、RGB10A2、NV12、P010 检查平面尺寸、行距、区间和页边界。Tile4 按 128 字节 × 32 行计。
直翻仍限定在提供者预先固定的三块 DPT 表面。任意外部 IOSurface 无法据格式自行获得直翻权限。

`tests/Batch.inc` 在虚拟板上检查两个独立地址空间对同一页的写入与读取、GPU 等待、
1,200 次锁存、第三个计算上下文超时、一次睡醒及提前释放。模拟器只解释受测命令和标记像素。
真实 Family2 对 Xe 扩展命令的传递、跨进程 IOSurface 导入、GPU 可见性和面板帧节奏均未签收。
`boot_ready=false`。

## Phase B10 · 每客户端 GuC 上下文与 Pipe A 颜色恢复（历史基线）

Family2 共享连接各有独立 PPGTT 和一个在途批次。GT0 共用 CT 和物理通知寄存器。
保留 ID 1–3 供启动引擎使用，4 为合成器高优先级，5–9 为普通槽。
各槽独立维护 LRCA、16 KiB ring、完成戳和通知计数。硬件适配器支持 RCS0/CCS0，
B10 的 Family2 仅从可信资源提交 RCS0 时间戳，未接通通用渲染或计算命令。
超时只对故障 ID 请求立即抢占、禁用和注销，缺确认时隔离槽位并禁止复用。
正常休眠等待在途工作完成，唤醒时先恢复合成器，再按 ID 重建有效槽，不重放旧批次。

Pipe A 暗屏时暂存 3×3 Q16.16 CTM 和每通道 1024 项的 10/16 位 Gamma。
写入后核对矩阵、模式和全部 Gamma 项，失败则尝试恢复旧图像并保持暗屏。
PSR2 退出超时拒绝翻页，下一次活动重新确认空闲。只在重新验证 IdleWindow 后恢复。
RGB10 禁止接管活动 FBC。真实链路所有者、PSR2 驻留、像素结果与物理帧节奏仍待验证。
预检的 contexts 是已加载服务的只读快照，不能证明待审包已启动。

## Phase B9 · 合成器故障隔离与只读预检（历史基线）

每个新共享连接先按普通客户端处理。仅在 Family2 返回同一 type 6 对象、且
任务签名权限 `com.apple.private.iomfb.set-block-client-profile` 为 `windowserver`
时提升优先级。此值来自 25G342 的 WindowServer 签名，尚未验证真机连接匹配。
普通连接超时后禁止该连接继续提交。合成器丢弃故障批次，等待停止、复位和
重绑定确认，连续第三次故障重建逻辑上下文。成功退休会清零连续故障次数。
`XeGraphicsDiag` 发布 `compositor_faults`、`compositor_recoveries` 和
`compositor_rebuilds`，后者是恢复次数的子集。

联合测试在第一段 120 Hz 三缓冲翻页中注入 RCS0/CCS0 拥塞与超时。
B9 的单地址空间和全 GT 超时恢复现仅供启动路径测试。仿真不能证明物理屏幕零丢帧。
Metal 取消与隔离为队列所有者内部接口，分别映射到 NotPermitted 和 AccessRevoked。
事件超时返回 Timeout。仅返回布尔值的传输失败保持 Internal。

在 `native-kext` 下运行以下命令。打包只生成离线副本，最后一条预检仅读取主机和审查包。

```sh
for mode in 0 1; do
    XE_REVIEW_DIR="$PWD/build" XE_STAGE_ALLOW_START="$mode" bash scripts/stage_usb_package.sh || exit 1
done
python3 -B scripts/preflight_tier3_volume.py --stage build/review-1 --min-gib 80
```

80 GiB 是规划阈值。退出码 0 仅表示离线核验通过。JSON 列出根容器空间、签名、
SHA-256、重新解析的 KC 导入、待核对的 AuxKC UUID 和 VA 状态。签名为临时签名。
`boot_ready` 保持 false。安装与一分钟回滚清单只供审查，未执行也未计时。

## 离线构建

在仓库根目录运行 `native-kext/scripts/verify_abi_and_build.sh`。默认执行完整离线门禁，
包括两种 START、三种消毒器、leaks、Metal API Validation 和两个临时 USB 审查包的签名、
KC 与 SHA-256 核验。临时包退出时清理，保留审查包仍用下方独立打包命令。

`--fast` 仅供离线迭代。保留双 START ABI、核心 ASan/UBSan、生产 bundle、缓存、归档与
Metal 离线生命周期检查。跳过扩展主机矩阵、TSan、leaks、Gen4 和打包，拒绝与
`XE_METAL_LIVE=1` 合用。默认并行度为逻辑核数与 8 的较小值，可用 `JOBS=4` 降低。
自动检测 ccache，设置 `HACKTION_NO_CCACHE=1` 可直接调用 Xcode 编译器。

验证进程使用 `MTL_DEBUG_LAYER=1 MTL_DEBUG_LAYER_ERROR_MODE=nslog`，
日志在 `native-kext/build/validation-*.{out,err}`。离线队列直接创建原型对象，
因此额外用 `XE_CHECK_COMMAND_ORDER=1` 检查未结束编码、重复提交和提交前等待。
故意违规的拒绝测试单独运行。离线检查不证明系统设备的实机提交成功。

### 命令缓冲追踪与抓帧探针

在 Instruments 的 os_signpost 中把 `org.hacktion.XeMTLDriver` 加入 Dynamic Subsystems。
每个 `Created` 事件和对应的 `CommandBuffer` 区间共用一个进程内递增 ID。区间从首次
提交持续到状态更新，包含排队和依赖等待，结束时的 `ok` 标明结果。未提交的缓冲只有创建事件。
默认关闭时不分配序号。使用 xctrace 的 Logging 模板时可单独为被测进程启用记录。
构建后在 `native-kext/` 下运行

```sh
xcrun xctrace record --template Logging --instrument os_signpost \
  --env XE_TRACE_COMMANDS=1 --output "$PWD/build/commands-$$.trace" \
  --launch -- "$PWD/build/verify_metal_live" "$PWD/build/XeMTLDriver.bundle" offline
```

独立运行 `scripts/check_capture.sh` 检查程序化抓帧。脚本启用 `MTL_CAPTURE_ENABLED=1`，
以 `XeMTLDevice` 工厂返回的离线对象为目标，检查退出状态、leaks 和非空的临时
`.gputrace`，退出时删除临时目录。25G342 上捕获层拒绝 `XePrototypeDevice`
（`MTLCaptureErrorInvalidDescriptor`），探针会失败。系统枚举仅初始化捕获层，
不向其他 GPU 提交命令。离线构建通过不代表已抓到可回放的帧。

## Phase B8 Tier 3 · 25G342 AuxKC 与反射编码

[AuxKC 离线预检与回滚](docs/TIER3_AUXKC_PLAN_25G342.md) 记录了临时卷 KDK 布局和独立 APFS 卷组检查表。
协调者在 0:0 临时副本上显式指定两个 Bundle ID，生成 816 KB AuxKC，UUID 匹配 2/2。
这次链接不代替新包逐次验收，当前审查包禁止引导。
联合仿真完成 50 × 120 帧、GuC 超时重放和背光回滚后的唤醒首帧。实屏尚未验证。

编译、磁盘缓存与归档均使用 [native-metal 的 NM_ISA_ABI](../native-metal/compiler/isa_cache.h)。
基线 e06b27e5 已升至 10，早期 ABI 8 归档不可复用。运行 `bash scripts/verify_abi_and_build.sh`
时，[离线测试](tests/gen4.m) 用每轮随机前缀编译 generic_v4.metal，加载真实 bundle 并在队列末端
捕获提交。按 AIR 反射和 Metal 描述符检查八路 Float2、UChar4Normalized、Half2、Half4、Int4、
UInt4、Float3、Float4，四个 BGRA8 目标独立混合，Repeat、MirrorRepeat、ClampToBorderColor、
Depth32Float 线性比较采样。核对 nm_encode 的命令长度、结束指令、顶点格式、边框颜色、
比较和混合 DWORD，并拒绝缺失采样器。每个目标的 RGB 和 alpha 必须使用相同因子与操作。
该用例不打开 GPU，尚待具有 dispatch_faults 的环境补做逐像素验收。

**尚不可冷启签收。** 两个新模块都直接引用 SystemKC 符号，不能按仅有 BootKC 的条件预链接。
去掉 `OSBundleRequired=Root` 只纠正启动声明，不能把图形族移到 BootKC，也不能证明
OpenCore 能注入这两个模块。下面是本机 x86_64 的静态解析结果，未加载新模块。

| 模块 | BootKC | SystemKC | kmutil 未列出 | nm 导入总数 | OSBundleRequired |
| --- | ---: | ---: | ---: | ---: | --- |
| IntelXe 0.1.8 | 462 | 0 | 2 | 464 | Root |
| IntelXeFB 0.1.8 | 369 | 86 | 5 | 460 | 无 |
| XeGraphics START=0 | 344 | 377 | 0 | 721 | 无 |
| XeGraphics START=1 | 358 | 386 | 0 | 744 | 无 |
| XeFramebuffer START=0 | 304 | 92 | 0 | 396 | 无 |
| XeFramebuffer START=1 | 313 | 94 | 0 | 407 | 无 |

2026-12-28 实测，备份 Kernel/Add 只启用这对中的 IntelXe。用
`kmutil inspect -A /Library/KernelCollections/AuxiliaryKernelExtensions.kc --show-kext-uuids`
确认 IntelXeFB 来自 /Library/Extensions，AuxKC 和运行实例的 UUID 都是
`01ABBC6F-BCF4-39A4-A9D5-D73676B754F1`。其 86 个 SystemKC 导入全部属于
IOGraphicsFamily。加载序号为 IntelXe 81、IOGraphicsFamily 124、AGDC 134、
IntelXeFB 140、IOAcceleratorFamily2 157。序号仅描述本次启动。

备份和临时替换为 XeFramebuffer、XeGraphics 的配置均通过 ocvalidate 1.0.8。
此检查只验证配置语法，未鉴定正在运行的引导器版本。旧 FB 匹配 IntelXeReady，
新 FB 直接匹配同一 7D55 PCI 节点的 IOFramebuffer 类别，发布 XeFramebufferReady
后才匹配 IOAccelerator 类别。两者都须先有相应 KC 符号。该顺序不能证明
Kernel/Add 在预链接时可解析 SystemKC。VA 发现依据
[Discovery.md](../native-media/abi/25G342/Discovery.md)，仅在 XeAppleGVAProbe
记录 IODVDBundleName 和 IOVARendererID 的类型，包检查拒绝在顶层发布占位值。

只有隔离构建显式指定 XE_ENABLE_VA=1、XE_VA_BUNDLE 及单独审核的
XE_VA_APPROVED_SHA256（可执行文件摘要）才会尝试 VA 验证。脚本检查签名、架构、
元数据和两个导出，再以无回放标记、无真实服务句柄的工厂输入检查返回的名称、
能力指针与候选 renderer 0x01080001。通过后才编入 XeVADriver 字符串和 32 位 ID。
现有回放插件不满足条件。成功样本仅为临时测试夹具，不能证明系统接受该 ID 或自动发现。
两个默认审查包均未启用 VA，未声明 IOGVACodec。

可在 native-kext 目录执行只读对照，输出每个符号的归属。

```sh
python3 -B scripts/check_reference_kc.py \
  ~/efi-backup-usb-disk4s1-20261228-pre-tier1/Kexts/IntelXe.kext \
  /Library/Extensions/IntelXeFB.kext
```

- 现役两者声明 IOPCIFamily 1.1 与 bsd、iokit、libkern、mach KPI 10.0.0。
  IntelXe 另声明 unsupported 10.0.0，IntelXeFB 另声明 IOGraphicsFamily 1.0.0。
  两者均有 IOService 保留槽 0、1 未在 kmutil 报告出现，后者还缺 IOFramebuffer
  保留槽 1、2 和 `_kauth_cred_issuser`。不推断这些符号的归属，不给新模块同类豁免。
- 新模块共用 BootKC 的 IOPCIFamily 2.9 和 iokit、mach、libkern KPI 25.6.0，
  共用 SystemKC 的 IOGraphicsFamily 600。两个构建均无 bsd 导入，已删除声明。
  XeGraphics 另用 BootKC 的 IOSurface 393.5.11 和 SystemKC 的 IOAcceleratorFamily2
  487.4.4，后者提供 377 / 385 个符号。START=1 还直接引用 IOGraphicsFamily 的
  `IOFramebuffer::metaClass`。XeFramebuffer 由 IOGraphicsFamily 提供 77 / 78 个符号，
  由 SystemKC 的 AppleGraphicsDeviceControl 8.1.12 提供 15 / 16 个符号。
- 审查包内两份 `*.imports.tsv` 按符号列出集合、提供者与版本，纳入 SHA-256。
  [打包门禁](scripts/check_package.py) 核对 nm 与 kmutil，拒绝漏项、重复归属、
  错误集合、未声明的提供者和版本漂移。临时签名与 KDK 虚表验证不覆盖启动策略或服务匹配顺序。

### EDO142 内屏

本机 IntelXeFramebuffer 的 AppleBacklightDisplay 子节点提供 256 字节 EDID。
DisplayID Type VII 给出 798720 kHz，水平 2880+370，垂直 1920+128，同步偏移和宽度
分别为 156/32、24/6。IOFBCurrentPixelClock 为 798718757 Hz，像素总数 6656000，
IOFBConfig 模式 1 为 119.9998 Hz、最大深度索引 1。IOFBTimingRange 报告 24–120 Hz，
IOFBDependentID 为 4770781160257224705。它们是现役快照，不复制到新驱动。
现役 AGDC 服务独立发布 AppleGraphicsDeviceControlClient 与 FBValidateData。
KDK 的 AppleIntelFramebuffer 覆盖 enableController、时序、属性和 Gamma，
启动模式及连接数沿用 IOFramebuffer。新实现显式给出单连接和首选深度。

[模式表](XeFramebuffer/core/Modes.hpp) 使用 EDID 标称时钟。模式 1 为 120 Hz，
模式 2 将垂直总行数增至 4096 得到 60 Hz，后者是推导候选，EDID 未单独给出该时序。
深度 0 为 BGRA8，深度 1 为低位红的 RGB10A2。XeFramebufferDiag 的 mode_id、
depth_index、refresh_hz、pixel_format（BGRA 或 RG10 数字标签）与 bpc 描述扫描面，
link_bpc 单独描述启动链路。只接管 120 Hz 线性 GOP。8-bpc 四通道 SST 限定
BGRA8、120 Hz 和 Family2 的自有表面，保留固件固定刷新 TG，不改链路色深。
10-bpc SST 可使用 BGRA8 或 RGB10A2，跨进程 Tile4 翻页仍要求 RGB10A2。

[主动切换](XeFramebuffer/hw/Modeset.hpp) 支持线性 GOP 和由当前事务锁存的 Tile4，要求 GOP 的 GGTT 仍在、
SURF 与 LIVE 一致、无在途提交，拒绝 VRR、PSR、FBC、异步翻页及 FIFO underrun。
setDetailedTimings 只接受与两项静态时序完全相同的 V2 数据。setDisplayMode 在新帧
前半段依次写 VBLANK、VSYNC、VTOTAL 和 STRIDE、CTL、SURF，再跨帧回读。
每次等候最多 40 次 1 ms 睡眠。尚未以实机证明时序与平面同时锁存、无撕裂或色彩正确。
Tile4 的 CTL[12:10] 为 5，STRIDE 为 90 个 128 字节单位，SURF 对齐 4096。
120/60 Hz 切换保持同一 RGB10 表面，两档均可翻页。切换 BGRA8 前切回独立线性
GOP（180 个 64 字节单位），恢复启动 COLOR，需生产者重绘，不承诺跨格式像素转换。
锁存前超时不写，锁存后回读异常则按启动时序恢复 GOP，恢复失败阻断后续提交。

XeFramebufferDiag 的 mode_switch_count 只计成功变更，mode_switch_ns 计最近一次尝试。
mode_error 为 0 成功、2 前提不符、3 写前超时、4 迟到后恢复 GOP、5 回读失败后恢复
GOP、6 无法证明回滚成功。最后一种清空模式并阻断提交。背光使用 SDK 连接属性
`'bklt'`（0–1024），读出 Intel HDR 或 VESA 能力和亮度寄存器后发布 IODisplayHasBacklight。
KDK AppleBacklight 在 0x1409 / 0x1d64 以连接 0 调 IOFramebuffer 槽 0xa60 / 0xa58。
本机 AppleBacklightDisplay 的 IODisplayParameters.brightness 快照为 min 0、max 1024、
value 780，未见独立 commit 字段。新 FB 发布亮度字典，每次 bklt 同步提交，
最多五步渐变，逐步回读 Intel HDR 0x354 或 VESA 0x722，失败尝试恢复模式和原始值。
未启用 AUX 时只读探测按面板参考值返回满量程，首次显式设置才切换亮度模式。
滑块零对应物理最小非零步，熄屏由电源路径管理。brightness_1024 为 0xffffffff 表示未知。
睡醒依赖 XePanelStep7D55V1 完成链路训练和新帧交接，恢复亮度后才能进入 Light。
此回调的真实所有者、AppleBacklightDisplay 滑块和 WindowServer 冷启均未签收。

[故障仿真](tests/ActiveModes.hpp) 覆盖四种组合、时序和平面写丢失、帧停滞、
回滚失败、唤醒时 AUX 超时与重试、AGDC 端口和链路快照。
[联合测试](tests/Modes.hpp) 使用 SDK 时序结构及模拟寄存器，覆盖四种组合、错误格式、
重复中断、120 次回调、Gamma 与唤醒后帧号重置。ASan/UBSan、TSan 和 leaks 分开执行。
本次现役 waitlat_stats 未提供 mtl_dispatch faults，真机脚本在握手前拒绝缺失的计数器。
未执行 38 段 GPU 提交，不能沿用历史回归结果。

## Phase B3 · AIR 反射、批提交与连续换面

[库加载器](XeMTLDriver/XeMTLDevice.m) 为直接 AIR64 切片建立索引，在调用
`newFunctionWithName:` 时解码选中函数。函数名用于查找与缓存身份，管线按 AIR 参数、
阶段、附件和顶点描述符选择。已有专用布局仍承担归档、MSAA、视频等功能。
其余支持的布局经 `nm_link` 反射，[编码器](XeMTLDriver/ReflectedBindings.inc)
按阶段保存资源，在等待事件后复制只读输入，按命令 BO 与 USERPTR 实际范围建立
Gen2 的 `nm_va`，再调用 `nm_encode`。输出 IOSurface 直接导入。当前通用路径限制为
32×1×1 计算组、单写目标或 256×256 的至多两个颜色附件，不能据此推断任意 Metal 程序可用。

[反射测试](tests/Reflected.inc) 每轮随机改名六个 MSL 入口，并从系统直接读取
SkyLight 和 QuartzCore 原版库。测试用标准 Metal API 建立管线和提交，使用
IOSurface、缓冲区及测试专用的私有 D32 回读校验。门禁要求实际经过两次 CCS0、
四次 RCS0 通用编码，每次 fence 上限 2 秒。

[联合仿真](tests/Continuous.hpp) 在同一地址空间映射三块 5400 页扫描面和 13 个离散缓冲，
每次校验 16 个资源句柄，拒绝重复、未知或截断的列表。三块 DPT 轮换 120 帧后睡醒再锁存一帧。
RCS0、CCS0、BCS0 的硬件令牌与三路 Family2 事件戳分开，测试主动模拟事件写入。
第 30 帧注入 CCS0 超时，验证隔离、过期完成拒绝、无辜任务重放与其他引擎进度。
这只覆盖虚拟硬件上的核心逻辑，尚未在真实 Family2 验证事件生成、跨引擎屏障和恢复。

### 2026-12-28 真机回归

现役 IntelXe 8086:7D55 上 37 个已有阶段与新增 reflected 阶段全部通过。
随机前缀 `xe_26440_8345_`。三缓冲加常量计算 4096/4096，最大误差 0，尾部哨兵未变。
双纹理融合、双顶点流加双 UBO 和双纹理混合裁剪各 65536/65536。
双 MRT 的 BGRA8、Tile4 RGB10A2、D32 各 65536/65536。
SkyLight SimpleColor 和 QuartzCore read_surf 各 65536/65536。
反射阶段 leaks 为 0，bundle 禁用动态依赖为 0。38 个阶段结束时均与提交前相同，
`stall:0/2 hang:0/1 missed_irq=0 dispatch_faults=0x20`。粘滞位不能排除同位重触发。
双 Kext 仅在仿真中通过 ASan + UBSan、TSan 和 leaks，未加载或引导。

## 7D55 双 Kext 接管与中断

**两个预检包都禁止引导。** 默认 START=0 的两个 start 仍直接返回 false。
START=1 的 [Provider](XeGraphics/hw/Provider.cpp) 在仓内建立启动和电源资源，
不再向 IOPCIDevice 请求外部 Boot / Power Lease。当前证据覆盖 KDK 静态检查、
主机仿真和现役驱动上的 Metal 回归。新 Kext 未加载。

### 冷启顺序与诊断

XeTier3 首轮取证和 25G342 静态核对见[冷启审计](docs/TIER3_COLD_BOOT_25G342.md)。
该次启动没有加载新双 Kext。现有离线门禁不能签收 WindowServer 或系统 Metal 设备。

隔离版用 PCI 节点上的 `XeFramebufferReady` 作为 XeGraphics 的 `IOPropertyMatch` 条件。
XeFramebuffer 在 D0 和 Memory Space 回读、BAR 校验、GOP 与逐页 GGTT 检查、
IOFramebuffer 和 AGDC 启动完成后注册 IOSurfaceRoot 匹配通知。该服务可用时才发布条件并异步重匹配，
停止时先移除通知再撤销属性。
XeGraphics 仍需独占打开同一 PCI 设备并当场复核快照，之后才允许启用 Bus Master。
从非 D0 返回时，PMCSR 写入值的第 15 位固定为零，等待 10 ms 再回读。
Forcewake 首次超时仅在请求撤销并确认 ACK 清零后重试一次。
注册 MSI-X / MSI 前关闭 tile 总开关并屏蔽自有源，按身份、叶状态、主状态顺序清理。
遇到未知身份、读回异常或无法清空的挂起位时放弃启动。

[诊断字典](XeGraphics/hw/Diag.hpp) 仅在生命周期节点生成。服务和 PCI 节点各保留最新快照，
服务启动失败后可在 PCI 节点查看。没有跨重启持久化，也不在 IRQ 或逐帧路径分配。
`step` 依次为 1 启动、2 PCI、3 GOP、4 GGTT、5 Forcewake、6 GuC、7 IRQ、
8 系统服务启动、9 在线、10 挂起、11 恢复、12 停止。`failure` 为失败阶段，零表示未报告失败。

- `XeGraphicsDiag` 的 PMCSR 与命令位是采样值，0xffff 表示未取得有效值。
  `fw_gt0_ok`、`fw_gt1_ok` 记录本次启动域握手。`guc_stage` 的 0–4 依次表示未开始、
  GT0 复位准备、GT0 上传准备、GT1 上传准备、双域激活。`irq_mode` 的 0/1/2 对应未建立、MSI、MSI-X。
  `wake_count` 只计完成的恢复。另记录 `gmd_id` 和 `ggtt_ok`。
  `ggtt_base`、`ggtt_valid_present`、`ggtt_invalid_high` 保留清零前的窗口统计。
  双 GT 的 `wopcm_size`、`wopcm_offset`、`guc_status` 是寄存器原值，GT1 带 `media_` 前缀。
  `irq_reg`、`irq_value` 是中断路由准备或使能期间的末次读回，回滚不会覆盖。
- `XeFramebufferDiag` 的 `gop_base_hi/lo` 是 32 位 GGTT 偏移的高低字，高字为零。
  首次双采样即保留第一组 12 个寄存器和首项 PTE 解出的候选偏移 `gop_dpa`。
  `gop_stride_raw` 为寄存器原值，`gop_stride` 为线性行距字节数。阶段 3 或 4
  失败时仍可查看这些值。候选偏移不能证明整个映射有效。
  `gop_reject_reason` 记录 GOP 接管失败的首个检查点，0 表示未报告拒绝。
  1 为双采样不稳定或寄存器无效，2 为线性布局、时序或链路不符，3 为固定刷新检查失败，
  4 为页表属性、连续性或 BAR2 可用范围不符，5 为验页后 SURF 或 LIVE 变化。
- 审查包通过 `kmutil libraries --boot-path` 分别报告 BootKC 和 SystemKC 解析量。
  仿真覆盖两种服务到达顺序，不能证明真实 IOKit 匹配、固件状态或首次引导显示正常。

### XeTier3 Boot #2 寄存器核查

[离线夹具](tests/Board.hpp) 回放 `85539A73` 的 12 个原始寄存器。按
[平面寄存器定义](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/i915/display/skl_universal_plane_regs.h)，
`PLANE_STRIDE=0x3a7400b4` 的低 12 位为 180，线性步幅为 11520 字节。采样、双驱动比对、
Tile4 读回和交还只使用该字段，拒绝全一读数和零步幅。SIZE、POS、OFFSET 各含两个 16 位值。
旧驱动接管时屏蔽 SURF/LIVE 低 12 位。原生路径仍要求页对齐且二者一致，
避免忽略 SURF 的异步更新或解密控制位。启动颜色寄存器为 `0x701cc`，保留固件值以便交还。

[固定刷新字段](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/i915/display/intel_vrr_regs.h)
按 VMIN 16 位、VMAX 和 FLIPLINE 各 20 位核对。CTL[31] 开启时三者必须为 2047，
同时拒绝 TRANS_PUSH（`0x60a70`）全一读数。TRANS_VRR_STATUS 位于 `0x6042c`。
Boot #2 未提供这些寄存器以及 GGC、WOPCM、PSMI 或整段 PTE 的读数。
夹具使用模拟固定刷新和 5400 个连续 PTE，覆盖显示就绪发布、加速器启动、翻页和交还。
IOKit 家族启动、硬件接管和 WindowServer 仍待实机验证。

### 接管范围

1. [PCIBinding](XeGraphics/hw/Binding.hpp) 独占打开 8086:7D55，映射 BAR0 和 BAR2。
   已附着的 XeFramebuffer 通过 XeConnectDisplayV4 校验同一设备的 Pipe A 快照。
   [Takeover](XeGraphics/hw/Takeover.hpp) 只接受匹配 EDO142 时序的 2880×1920
   BGRA8 或 RGB10 线性 GOP。GGTT 区间为 [SURF, SURF + 11520 × 1920)。
   逐页验证 5400 个 PTE 的 Present、DM、连续性和属性，排除 GSM、WOPCM 和 GSC PSMI。
   CPU 通过 BAR2 + DPA 访问。GuC 窗口上限 0xfee00000 只约束新增分配。
   BAR0 + 0x800000 的 8 MiB GSM 中，启动区只读。候选窗口内任一合法 Present PTE 都会否决接管。
   只接受统一的非 GOP scratch、全零，或保留高位非零项严格过半的未初始化内容。
   从 0xf6c00000 向下按 64 MiB 间隔检查互不重叠的候选，采样预算为三个完整窗口。
   预算不足时拒绝接管。预留前重验整窗，停机只清除自身写入的 PTE。
   PCI open 是软件独占前提，不能证明固件、其他服务和 IOMMU 均已交接。
2. CSS 经仓库清单 SHA-256 校验，仅隔离版嵌入 GuC 70.53.0 原始 320320 字节。
   [GuCBoot](XeGraphics/hw/GuCBoot.cpp) 保留片上 WOPCM 锁，建立两组 ADS 和 CT、
   RCS0 / CCS0 LRC、DPT、stamp 与两块 8 KiB SLPC 页。
   [Domains](XeGraphics/hw/Domains.cpp) 以 50 ms 为每次 Forcewake ACK 上限，
   从频率能力寄存器读取范围，GT1 使用 0x380000 GSI 偏移和独立邮箱。
   冷启在进入 Family2 前同步核验 SLPC 回复和 fence。RC6 / MC6 观察驻留增量。
   媒体 GT 仅用于电源管理，未注册视频引擎。未实测 WOPCM、认证和功耗。
3. [Routes](XeGraphics/hw/Routes.hpp) 保存并恢复所改的中断位。MSI-X / MSI 工作循环
   处理 0x190010、两个 GT 的 GuC 身份和 RCS 用户中断。GT0 处理调度 ACK，
   GT1 检查同步 CT 是否已排空，未识别的媒体消息不能当成成功回复。
   [VBlank](XeFramebuffer/hw/VBlank.cpp) 从 A 的帧号驱动系统 VBL 回调与锁存，
   B 单独计数，DE HPD 触发连接重探。未主动配置物理端口和 PCH 热插拔。
   仅为已绑定的扫描面描述符提交 Tile4 DPT，SURF 最后写入。
   回交时恢复线性 GOP 并等待 LIVE，失败保留映射。尚未签收无闪屏或连续换面。
4. Family2 继续负责 Type 5 / 6 / 8 分派与共享内存。依据 25G342 的 Resource2::map
   和 SysMemory::withMemoryDescriptor，核对本驱动创建的完整描述符，逐页用
   IODMACommand 的设备地址建立 PPGTT。单客户端、最多 32 个资源、单条时间戳命令经
   SubmitArgs 校验、Scheduler 普通优先级、GuC CT、RCS stamp 和 IRQ 退休。
   超时依靠一次性工作循环定时器及 Recovery 隔离，复位未确认时禁止提前释放。
   仍需核实真实任务 VA、Family2 独立事件戳、跨队列关联、扫描面生产者和复位重放。
   该路径不能执行任意 Metal 渲染批次。面板睡醒仍需要 XePanelStep7D55V1，
   开机电源档位暂取 2，服务逆序启动和面板链路未签收。

### 25G342 验证

| START | XeGraphics 导入 | XeFramebuffer 导入 | 虚表槽 | 纯虚引用 |
|---|---:|---:|---:|---:|
| 0 | 735/735 | 397/397 | 2868/2868 | 0 |
| 1 | 764/764 | 408/408 | 2868/2868 | 0 |

两版均为 x86_64 MH_KEXT_BUNDLE。[Board](tests/Board.hpp) 使用完整大小的虚拟 GSM、
真实 CSS 和模拟寄存器、DMA、CT、IRQ，验证 5400 页、双 GT、30 次睡醒、
30 项启动或停机故障、IRQ 超时、回收后已接管窗口清零且窗口外 GSM 不变。[联合测试](tests/joint.cpp)
覆盖 120 帧、HPD、CCS 故障与重放、AUX 恢复。主机测试共享硬件核心代码，
未执行内核 IOKit 匹配、Family2 私有方法或真实固件。PCI / DMA / MSI 接口另有
[替身测试](tests/binding.cpp)。ASan + UBSan、TSan 和系统 leaks 分开运行。

历史 Phase B2 现役 IntelXe 上 XeMTLDriver 37 段回归中，首次 stress 触发时间戳越界。
[XeTransport](XeMTLDriver/XeTransport.c) 在预测结束时间越界时，使用 Fence 后的
独立时钟样本反算起止，保留原始 CPU 区间与 GPU tick 差值。复测 37 段通过，
当时开机 stall、hang、missed_irq、dispatch_faults 增量均为 0。仓库单测 7/7。
旧驱动的这些结果不能签收新驱动或整机 120 Hz。

从仓库根目录运行以下命令。构建默认查找当前或主工作树的本地固件，
可显式设置 XE_GUC_CSS。固件与生成的数组均不入库。最后两步仅刷新 /tmp 预检包。

```sh
./hacktion counters
# 仅当本次开机已核实 dispatch_faults 为 0x20 时使用以下基线
NM_EXPECT_DISPATCH_FAULTS=0x20 XE_METAL_LIVE=1 bash native-kext/scripts/verify_abi_and_build.sh
bash native-kext/scripts/stage_usb_package.sh
XE_STAGE_ALLOW_START=1 bash native-kext/scripts/stage_usb_package.sh
```

## 构建依赖与历史验收


在仓库根目录运行 `native-kext/scripts/verify_abi_and_build.sh`。需要匹配的系统、
KDK、Xcode 命令行工具和 Python 3。产物位于本目录的 `build/`。严禁部署本阶段产物。

还需要 Xcode Metal 工具链、同一工作区只读的 `../native-metal` Gen2。
优先读取完整的 `/tmp/mesa-brw-{src,build}`，其次读取 `/tmp/native-metal-proto` 下按
Mesa 提交与补丁摘要匹配的 release 或 validate 产物。缺失时在本工作树的
`build/` 内独立提取 Mesa f01e9b0、应用仓库补丁并用 Meson 和 Ninja 构建。
可用 MESA_REPO 指向本地 Git 对象库，以 JOBS 限制并行度。构建读取 Meson 配置和
NIR 的编译宏，检查 LLVM、SPIR-V Tools 已关闭，Vulkan 和 Gallium 驱动列表为空。
只链接独立静态库。门禁对 bundle 动态库使用白名单，并检查已链接的编译入口和禁用符号。
默认离线，构建只读使用 IntelXe 的 xe_drm.h 原型 UAPI，不需要管理员权限或已加载的 Xe 服务。

## 1.3t · Wave 21 · 双平面视频、LU 列缩放与 GPU 时间戳

2026-12-27，25G342、8086:7D55。通过本地 bundle 的原型设备调用标准 Metal 方法。
[真机测试](tests/Wave21.inc)使用现役 IntelXe type 0 提交，每次用户栅栏最多等 2 秒。
既有 34 段和新增 nv12、p010、column 共 37 段通过。每段相对启动基线
stall=0、hang=1、missed_irq=0、dispatch_faults=0x22 的增量均为零。新增三段各自通过 leaks。

| 引擎与路径 | 实测结果 | 清除 P010 有效码低两位后仍在 1 LSB 内 |
|---|---|---|
| RCS0 · NV12 → BGRA8 | 65536/65536，最大 1 LSB | 不适用 |
| RCS0 · NV12 → RGB10A2 Tile4 | 65536/65536，最大 1 LSB | 不适用 |
| RCS0 · P010 → BGRA8 | 65536/65536，最大 1 LSB | 44358/65536，最大误差 3 |
| RCS0 · P010 → RGB10A2 Tile4 | 65536/65536，最大 1 LSB | 11480/65536，最大误差 10 |
| CCS0 · MPSMatrixLUColumnScale | 4096/4096 逐位相同，最大误差 0 | 不适用 |

- [视图](XeMTLDriver/Commands.inc)限定 256×256 视频范围 420v 和 x420，两个共享只读平面。
  亮度为 R8/R16Unorm，色度为 128×128 RG8/RG16Unorm。分配须整页，偏移与行距须按 64 字节对齐。
  [渲染编码](XeMTLDriver/Draw.inc)只导入一次源分配，按真实偏移和行距建立两个线性纹理状态。
  测试在创建视图后才写入，首平面从 4096 开始，两平面间隔 8192 字节，两种目标使用不同填充。
  仅接受由同次构建的 yuv.metal 编译出的两份 metallib，按 SHA-256 区分 BT.709 和 BT.2020。
- LU 读取系统 MPSMatrix.framework 的 default.metallib，校验整库 SHA-256 后只开放原版列缩放入口。
  固定 64×64 线程、步长 8 字节、2031 行测试。内核使用已验证并快照的参数，逐项检查主元、
  2030 个缩放值及 2065 个保护值。完整 LU 分解及 MPS 框架自动选路未验证。
- [计时](XeMTLDriver/Timing.inc)用 CLOCK_UPTIME_RAW 记录 EXEC 调用边界，用两条
  MI_STORE_REGISTER_MEM 读取引擎 RING_TIMESTAMP。按 GT reference_clock 与 ENGINE_CYCLES
  的 CPU 时间中点换算，处理低 32 位回绕。完成时发布首尾时间，多批次覆盖首批开始至末批结束。
  新增 7 次成功提交均满足提交开始 < 提交返回 ≤ GPU 开始 < GPU 结束 ≤ 等待返回。
  LU 样本中 EXEC 耗时 15.599 µs、GPU 5.000 µs，命令缓冲总计 7832.238 µs，包含建 VM、映射、
  排队与清理。无效管线、越界步长和错误平面绑定进入 Error，回调一次，时间戳为零。
- [联合仿真](tests/joint.cpp)经 XeReserve/XeAcquire 和真实 70.53.0 CSS 输入模拟启动。
  两个进程会话模型共享同一表面，核对客户端 PPGTT 与显示 DPT 的 5400 页。高优先级任务抢占
  后台时间片。第 30 帧注入 CCS0 作业超时，保留共享 CT，隔离一个客户端并重放无辜任务。
  Pipe A 120/120 帧完成，Pipe B 热插拔后拒绝旧回调。第 90 帧前模拟息屏、深睡、GuC 重建、
  AUX 链路训练与背光恢复，拒绝旧帧。核对两组各九个计数及停机资源。ASan+UBSan、TSan
  与独立 leaks 检查通过。帧时钟、进程身份、抢占、复位确认及面板均为仿真，未实机加载双 Kext。
- START=0 / 1 各通过 2868/2868 虚表槽，零纯虚引用。XeGraphics / XeFramebuffer 分别匹配
  714 / 398 和 731 / 410 项 KDK 导入。默认 USB 预检仍为 START=0。真机复测沿用下文命令，
  先核实历史粘滞位，提供 XE_GUC_CSS 时检查固件哈希，否则联合仿真使用合成 CSS 头。

## 1.3s · Wave 20 · 可见函数、双 Pass 渲染、异步编译和队列检查

在 25G342、8086:7D55 运行 [Metal 用例](tests/Wave20.inc)。复测沿用下节构建命令，
仅在已核实历史粘滞位后启用真机门禁。现役 IntelXe type 0 提供原型提交，每次 GPU
用户栅栏等待上限 2 秒。默认门禁与 USB 离线包保持 START=0。

2026-12-27 本机复测通过既有 31 段及新增 3 段。每段相对基线 stall=0、hang=1、
missed_irq=0、dispatch_faults=0x22 的四项增量均为零。新增三段各自通过 leaks 检查，
异步段 9 次回调来自 9 个工作线程。双模式 KDK 每种通过 2868/2868 槽，零纯虚引用。
XeGraphics / XeFramebuffer 分别解析 START=0 的 714 / 398 和 START=1 的 731 / 410 项导入。

| 真机段 | 路径 | 验收 |
|---|---|---|
| visible | CCS0，两个可见函数，交换两个槽位 | 每种顺序 4096/4096 |
| graph | RCS0，BGRA8 → RGB10A2 Tile4 IOSurface | 正反绕序下两遍各 65536/65536 |
| async | 并发创建计算和渲染管线并从回调提交 | 4 × 4096/4096、4 × 65536/65536，另测一次错误回调 |

- [可见函数表](XeMTLDriver/Visible.inc) 限 dispatch_visible 的两槽签名。使用 SDK 的
  newVisibleFunctionTableWithDescriptor:，另提供无 new 的入口。创建管线时链接默认顺序，
  编码时快照槽位，换序单独链接。编译器将目标内联，GPU 逐线程按索引选择，不支持任意间接调用。
- [渲染图](XeMTLDriver/Graph.inc) 限同一命令缓冲区的两次三角形绘制，片元阶段更新和等待
  同一个设备的 fence。单个 RCS0 batch 内用 PIPE_CONTROL 刷新 RT 和 Tile Cache，再失效纹理和
  状态缓存，复用首遍的 IOSurface 页。仅最终提交等待 CPU 可见的完成信号。第二遍
  [着色器](tests/graph.metal) 显式舍入到 10-bit，CPU 独立按整数公式验算，包含背景。
- [异步接口](XeMTLDriver/Async.inc) 复制渲染描述符，使用并发队列回调。原型传输仍串行持有连接。
- [三级调度](XeGraphics/core/Scheduler.cpp) 由调用方在设备锁下串行操作，每级 16 项，优先级与
  工作量来自可信调用方。High、Normal、Background 在时间片边界重新仲裁，同级 FIFO。
  [并发仿真](tests/scheduler.cpp) 用 1 ms 虚拟时间片和 120 Hz 释放周期，后台满载时
  1200/1200 帧在下一时间片执行，最坏模拟完成延迟 1,666,667 ns。ASan+UBSan、TSan 分开运行，
  系统分配器另跑 leaks。4000 个异常输入全部拒绝，额外拒绝一次队列超额。
  Resource 与 AddressSpace 检查命令长度、句柄、页边界与在途提交。START=1 的 XeQueueCounters
  发布 oversized、bounds、malformed、excess、preemptions，保留原 XeCounters 契约。
- 未接入 GuC 实机抢占、WindowServer 身份授权或系统自动发现。仿真不证明桌面 120 Hz，
  也不证明独立 XeGraphics 能加载、启动或接管显示。不得引导此包。

## 1.3r · Wave 19 · 二进制归档、CoreImage 串联与共享资源回收

2026-12-27 在 25G342、8086:7D55 上分段运行构建和测试。真机使用 XeMTLDriver 原型工厂、
标准 Metal 描述符和现役 IntelXe type 0。每次提交的 fence 超时为 2 秒。复测命令如下。

```sh
# 仅适用于本次已核实的历史粘滞位。不要自动采纳未知故障位。
XE_METAL_LIVE=1 NM_EXPECT_DISPATCH_FAULTS=0x22 native-kext/scripts/verify_abi_and_build.sh
native-kext/scripts/stage_usb_package.sh
native-platform/scripts/verify_native_all.sh
```

[归档测试](tests/Wave19.inc) 用新缓存冷编译，序列化后在另一进程用空缓存和
`MTLPipelineOptionFailOnBinaryArchiveMiss` 创建管线。检查格式错配、特化缺项、损坏文件、
普通缓存无写入和编译日志。下表是单次 add 与首次直载调用耗时，均不含创建描述符、
序列化、归档打开（另计 0.328 ms）和 GPU 执行。非稳态基准。

| 管线 | 冷编译 ms | 直载 ms | 真机逐位匹配 |
|---|---:|---:|---:|
| vec_add | 3.502 | 0.246 | 4096/4096 |
| tri_vs + tri_fs，BGRA8 | 2.542 | 0.453 | 65536/65536 |
| specialize 0 | 2.003 | 0.291 | 65536/65536 |
| specialize 1 | 1.850 | 0.484 | 65536/65536 |

[归档格式](XeMTLDriver/Archive.inc) 限本驱动、7D55、25G342 和当前 ISA ABI。仅使用可信的
本用户私有文件。SHA-256 检查损坏，不认证来源。计算支持上表入口，渲染限已有单采样路径。
不支持任意 Metal 库、系统归档互换、反射或多采样 resolve 归档。

[CoreImage](tests/Wave14.inc) 校验系统 default.metallib 的完整散列。两个 CCS0 提交依次运行
`convert_rgb8_to_rgba8_buffer` 与 `convert_rgb8_to_rgba8_texture`，第二次直接读取同一个
MTLBuffer，按 1024 字节行距将 RGBA 字节流分成 RGB 三元组。独立 CPU 参考包含跨像素的
alpha。BGRA8 IOSurface 65536/65536，位差 0。未覆盖 CIContext 全图执行。

[共享资源仿真](XeGraphics/core/SurfaceSessions.hpp) 每连接导入一个已授权的 IOSurface ID。
三客户端并发导入和读写竞争，共享读、互斥写。任一端点先关闭立即撤销该连接，保留在途引用到
fence 退休。ASan + UBSan、TSan 各 1000 轮无报告，leaks 独立 1000 轮为 0 字节。
只覆盖离线 Session 模型，尚未签收真实跨进程授权、崩溃后的 DMA 停止或独立 Kext 运行。

两模式均为 MH_KEXT_BUNDLE，2868/2868 槽，零纯虚引用。XeGraphics / XeFramebuffer 的
KDK 导入分别为 714 / 398 和 731 / 410。31 段真机回归通过，动态依赖白名单通过。
stall / hang / missed_irq / dispatch_faults 保持 0 / 1 / 0 / 0x22，逐段增量全零。
粘滞位不排除同位重触发。仓库单测 7/7。

默认包 `/tmp/native-kext-usb-stage/` 的 REVIEW 首行标记 START=0，两个 start 均为
`xorl %eax, %eax` 和 `retq`。仅显式 `XE_STAGE_ALLOW_START=1` 才从 build/isolated
打包到 `/tmp/native-kext-usb-stage-isolated/`，不会覆盖默认包。两者均禁止引导。
跨模块复核图形、平台、媒体包 verified，输入包因 FLMHKeyboard.kext 清单失败，总检未通过。

## 1.3q · Wave 18 · 体积纹理、立方体、A64 与解析 SDF

[标准 API 测试](tests/Wave18.inc) 通过原型设备工厂和现役 IntelXe type 0 提交到 8086:7D55。
每次 user fence 超时为 2 秒。仅覆盖下列固定形状、着色器与资源布局。

| 真机路径 | 精确回读 |
|---|---|
| 64×64×8 BGRA8 3D，CCS0 写、RCS0 sample/read | 256² 输出 65536/65536，层掩码 0xff |
| 64×64×6 BGRA8 Cube，CCS0 写、RCS0 sample/read | 256² 输出 65536/65536，面掩码 0x3f |
| CCS0 arg_scale，64×64 线程 | FP32 4096/4096，max_err=0 |
| [QuartzCore 原版 glass_background_sdf_lph](tests/Wave16.inc)，FS 64912 B | RCS0 三次各 65536/65536，重复差异 0，换底图变化 65536 |

[Argument Encoder](XeMTLDriver/Arguments.inc) 仅支持 buffer(0) 的一个 24 B AIR64 记录，
对齐 8 B。指针、count、scale 偏移为 0/8/16/20。用 useResource 声明一读一写，
提交时核对对象身份、范围和地址高位，在私有 VM 中映射到 0x102000000 与 0x203000000，
并快照参数。测试含非零偏移及篡改高位拒绝。地址仅在该次提交中有效。
SDF 使用系统库摘要校验、48 B 解析参数和 224 B GlassBackgroundUniforms，
覆盖整屏内部模式，未覆盖复杂边缘或 WindowServer 合成。热命中测量同一 PSO 的九次查询，
本轮真机首次 17.624 µs、中位 2.546 µs、最大 17.624 µs，不含 GPU 执行时间。

完整回归 29/29，跨进程恢复 17 个渲染管线和 14 个计算内核。各段对照同一启动基线，
stall/hang/missed_irq/dispatch_faults 保持 0/1/0/0x22，四项 Δ 均为 0。粘滞位无法排除
同位重复触发。依赖白名单与进程映像检查通过。双模式各 2868/2868 个虚表槽，零纯虚引用，
START=0 和 START=1 的 XeGraphics/XeFramebuffer 导入分别为 714/398、731/410。
仓库单测 7/7。复验命令见下方 Wave 17，运行前须重新确认本次启动的粘滞位。

### 双管线与面板策略（仅离线）

[DualDisplay](XeFramebuffer/core/DualDisplay.cpp) 将 Pipe A 和 Pipe B 事件分开串行化。
Pipe B 模拟 DP/HDMI，采用 50 ms 去抖假设，检查数字 EDID 1.3/1.4 长度、各块校验和及
首个逐行基础 DTD。扩展块不参与选模。断连使旧代完成失效，拒绝坏 EDID 和链路失败。
[并发测试](tests/dual.cpp) 每轮在连接与断开阶段各翻 30 帧，100 轮合计 6000/6000。
内屏按 798718757 Hz 像素时钟推导周期 8333346 ns，注入 ±100 ns 间隔偏差，
峰值 100 ns，正常段零 miss。另注入一次迟到，late_prod、late_flip、vbl_miss 各增 1。
FbCounters 追加 late_flip、intervals、jitter_ns 三项，后两者为样本数与绝对偏差总和。
ASan+UBSan、TSan 分开运行，系统分配器 leaks 为零。

按 [i915 intel_fbc.c](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/i915/display/intel_fbc.c)
的格式检查与 BSpec 50422 互斥规则，Display 14 保持 RGB10A2 时禁用 FBC。
仅不透明 BGRA8 且其他条件满足时可列为候选。选择更新期间排除 FBC，接收端就绪才选择 PSR2，
切换先经过 Off。没有降低内屏位深，也没有写寄存器。HPD、链路训练、FBC、PSR2 和实机
120 Hz 锁存仍待独立验证。默认 START=0，USB 目录仅用于离线预检。

## 1.3p · Wave 17 · 特化、数组、间接执行与共享堆

[标准 API 测试](tests/Wave17.inc) 在本机 25G342 加载构建目录的 XeMTLDriver.bundle。
设备仍由原型工厂创建，使用现役 IntelXe type 0 在 8086:7D55 上提交，每个 user fence
限时 2 秒。未安装 bundle 或 Kext，未签收系统自动发现、独立 XeGraphics 启动或白果对照。

| 本机提交 | 精确回读 |
|---|---|
| CCS0 specialize，false、2.0、无 bias、mask 341 | FP32 65536/65536，ISA SHA-256 `ffca9c5a67d3adffdc53721e0981c5f4470e3a19a0bf596046f27e2a5908bfef` |
| CCS0 specialize，true、0.5、bias −7、mask 341 | FP32 65536/65536，ISA SHA-256 `7fb7ec0d685f11247914dcf556c12c13470bd5dcaec25450e1445dc7a9498c01` |
| 4 × 128² BGRA8，CCS0 写入，RCS0 采样至 256² | 直接执行和间接执行均逐层 65536/65536、输出 65536/65536 |
| 1 MiB MTLHeap 子分配 | 两组缓冲区特化和间接数组写入、采样、渲染目标各 65536/65536，释放后设备计费回到基线 |

* [常量](XeMTLDriver/Constants.inc) 使用 25G342 Metal 私有读取选择器，按索引排序并立即复制
  Bool、UInt、Int、Float 原始位。暂不支持按名传值和向量。计算交给当前 ISA ABI 的
  nm_isa_get_specialized，链接管线也散列特化值。两组均验证进程内热命中及跨进程磁盘恢复。
* [传输](XeMTLDriver/XeTransport.c) 在两个 VM 中导入同一组共享数组页。间接参数在编码完成后填入，
  提交时从非零偏移快照到批缓冲区，校验后由 GPU 加载寄存器。仅接收 4×128×4 组、
  每组 32×1×1 和 TriangleStrip 的 (4,1,0,0)，未覆盖任意网格、零拷贝参数或 GPU 生成参数链。
* [分配器](XeMTLDriver/Suballocate.inc) 只支持 Shared、Automatic、非跟踪堆，4 KiB 页，
  堆上限 256 MiB，单缓冲区上限 16 MiB。纹理限定上述数组和 BGRA8 渲染目标。
  [Mach 可清除对象](XeMTLDriver/Heap.inc) 覆盖整堆、独立共享缓冲区与上述独立纹理。
  子资源单独切换时只保留逻辑状态，不能独立清除同一 VM 对象的部分页。
  currentAllocatedSize 统计设备拥有的资源分配，堆只收一次，外部 IOSurface、NoCopy、
  瞬时提交 BO 和编译器缓存不计入。未实测系统内存压力回收。

### GuC 故障隔离与 AppleGVA 边界

[恢复模型](XeGraphics/core/Recovery.hpp) 由调用方串行化。仅匹配当前调度 token 的超时
可以封禁队首客户。移除其待发任务，活动引用等到停止确认才回收。复位失败保留暂停状态，
重建上下文后按原顺序重放无辜任务，拒绝旧代完成通知。未受影响的引擎继续运行。
[CT 测试](tests/sync.cpp) 注入真实模型的超时、重新注册 LRC、启用和完成回复。
[并发测试](tests/counters.cpp) 在 ASan/UBSan 和 TSan 下各注入 2000 次故障，验证
hang、reset、banned_clients 均为 2000。XeGraphics 的 XeCounters 扩为九项，
XeFramebuffer 保留六项。未接入运行内核的故障中断，未对桌面或 WindowServer 注入故障。

[静态元数据](XeGraphics/Info.plist) 中 XeAppleGVAProbe 仅记录 0x01080001 的 KE1 4/2
候选分类。25G342 KDK 的 AppleIntelICLGraphics 使用字符串 IOGVACodec=Gen11，
仅作为嵌套参考，未向顶层发布 ICL 身份。Stage 2a–2d 的静态过滤结果不能证明
Meteor Lake 的编解码能力、VT 冷启动或 AppleGVA 自动发现。

### 复验

从仓库根目录先运行 `python3 -B native-kext/scripts/gpu_counters.py`。该脚本只读 sysctl
和诊断报告，沿用仓库解析器，无需 sudo。仅在已确认历史粘滞位为 0x22 的本次启动中执行以下命令。

```sh
XE_METAL_LIVE=1 NM_EXPECT_DISPATCH_FAULTS=0x22 native-kext/scripts/verify_abi_and_build.sh
native-kext/scripts/stage_usb_package.sh
```

START=0 为默认模式。START=1 只生成隔离产物。两模式各 2868/2868 槽，零纯虚引用，
XeGraphics 和 XeFramebuffer 的 KDK 导入分别为 714/398 与 731/410。
离线跨进程恢复 14 个渲染管线、11 个计算内核。仓库单测 7/7。25 段真机回归中，
stall、hang、missed_irq、dispatch_faults 保持 0、1、0、0x22。前两项来自本次开机
诊断报告，粘滞位不变无法排除同位重触发。constants、heap、relay、stress 进程的
leaks 均为 0。USB 预检目录仅供离线审查，签名及摘要不代表可引导。

## 1.3o · Wave 16 · 4x Resolve、simdgroup、Liquid Glass 与诊断计数器

### 25G342 本机 Metal 验证

[Wave16](tests/Wave16.inc) 从构建目录加载 bundle，通过原型设备工厂取得 MTLDevice，
用标准 Metal 描述符、管线和编码器提交。现役 IntelXe type 0 提供 8086:7D55 的 VM、
队列与栅栏。未安装插件或 Kext，未验证系统自动发现、独立 XeGraphics 接管或白果对照。

| 测试 | 本机结果 |
|---|---|
| RCS0 4x MSAA → BGRA8 IOSurface | 65536/65536 精确，0%、25%、50%、75%、100% 覆盖各 54192、48、64、48、11184 像素 |
| CCS0 simd_sum 与 simd_shuffle_xor | SIMD16 和 SIMD32 各 4096/4096，max_err=0 |
| QuartzCore glass_background_no_bleed_lph | FS 30400 B，三轮各 65536/65536 精确，重复输入变化 0，红通道从 64 改为 192 后变化 65536，全量真机回归中管线内存命中 9.416 µs |

[渲染路径](XeMTLDriver/Render.inc) 限定 256²。4x 私有 BGRA8 附件支持黑色不透明清屏、
edge_vs / edge_fs 与 MultisampleResolve。ISL 校验 Tile64 ARRAY、1024 字节行距与
1 MiB 存储。第一遍栅栏和 postsync 完成后保留全部样本，用构建时嵌入的
resolve_vs / resolve_fs 在第二遍读取四个样本并平均。CPU 仅初始化清屏值和核验覆盖率。
SIMD 宽度用独立进程的 INTEL_SIMD_DEBUG=cs16 或 cs32 选择，缓存按宽度分目录。

Glass 使用整库 SHA-256 固定的系统 QuartzCore default.metallib 与本地 glass_vs。
按 AIR 语义检查两个插值槽，纹理 3、4 分别绑定 RGBA8 底图、RGBA16Float 距离场，
缓冲 1、6 传入 224 字节参数和 half。平坦距离场与单位色彩矩阵用于精确参考，
结果只覆盖此参数组合。热命中计时包含第二次创建同一 PSO 的 API 调用，门槛为 50 µs。

### 双 Kext 诊断（离线）

START=1 在每个服务注册一个 XeCounters 属性。读取时由 OSSerializer 各生成六项
64 位字典。[CounterBank](XeGraphics/core/CounterBank.hpp) 使用无锁饱和累加和两次
相同的顺序一致读取。每组快照各自一致，两个服务间没有共同时间戳。IRQ 写入不分配内存。
每个模块仅有一组计数器，生命周期与该单机型 Kext 一致。START=0 不注册属性。

* XeGraphics 的 dispatch_faults 统计通过参数验证后调度失败的次数。rc6_transitions、
  mc6_transitions 记录空闲后观察到驻留计数增长的次数。missed_irq、fallback_wakeups、
  tlb_rt_us 提供累加接口。当前原生路径缺少这三项的可靠事件源，零值不能证明硬件无故障。
* XeFramebuffer 的 vbl_miss、late_prod 按待翻页事务首次错过或生产迟到计数。
  steady_miss 限定已有成功锁存且帧号连续。psr2_entries 按每次请求后首次确认进入计数。
  fbc_active、bpc10_active 分别累计 FBC 活跃读数和 10-bit 成功锁存次数，均非瞬时开关。
* [并发测试](tests/counters.cpp) 核对字段、四个写线程每项各 20000 次累加、快照顺序与饱和，
  分别用 ASan/UBSan 和 TSan。另以功耗、翻页和 PSR2 仿真验证事件来源。未在运行内核读取新字典。

沿用下方复验命令。两版各 2868/2868 槽，零纯虚引用。XeGraphics / XeFramebuffer 的
START=0 导入为 714 / 398，START=1 为 731 / 410，均通过 25G342 导出表检查。
跨进程恢复 12 个渲染管线与 8 个计算内核。仓库单测 7/7，21 段真机回归的
stall、hang、missed_irq、dispatch_faults 分别保持 0、1、0、0x22，全部增量为零。
同一粘滞位再次置位无法区分。末次 vbl_miss 为 49.82%，120 Hz 帧节奏仍未达标。
USB 离线包通过签名、ABI、依赖、计数器字段和 SHA256SUMS 检查，未写入启动设备。

## 1.3n · Wave 15 · Blit、S8、MPS 与电源回调

### 25G342 本机实测

[接力测试](tests/Wave15.inc) 通过 NSBundle 加载本地 XeMTLDriver，使用原型设备工厂和
Metal 编码器。所有引擎经现役 IntelXe type 0 提交，逐次核对 8086:7D55、user fence 和
postsync。没有安装 Kext 或插件，未验证系统自动发现、独立 XeGraphics 或白果对照。

| 项目 | 结果 |
|---|---|
| GT0 BCS0 XY_BLOCK_COPY_BLT，Linear BGRA8 IOSurface → Tile4 → Linear | 两个方向各 65536/65536，另验 16384 字节缓冲区复制 |
| RCS0 Tile4 Stencil8，ALWAYS + REPLACE，再 EQUAL + KEEP | S8 原始平面和 BGRA8 输出各 65536/65536，引用值 0x39 |
| CCS0 MPSNeuralNetwork batchNormSimpleBufferCopy、batchNormSimpleBufferFillFloat | 各 4096/4096 位精确，max_err=0 |
| 同进程三队列 | BCS0 → RCS0 → CCS0，MTLSharedEvent 依次到 2、3、4、5，leaks 为 0 字节 |
| 四线程各 20 次提交 | 80/80，1 次冷编译、79 次内存命中，leaks 为 0 字节 |

先独立验证两个方向，再清空目标，按 Compute、Render、Blit 顺序提交等待者和生产者。
RCS0 保留遮罩外的原图。CCS0 通过 newBufferWithBytesNoCopy 别名读取同一 IOSurface
内同时含绘制区和未绘制区的 16 行。原型事件由队列工作线程在硬件完成后通知，等待上限 5 秒。
连接锁串行保护提交。测试未观察到竞态，不能证明所有调度下无竞态或引擎并行。
CPU 仅在测试中按 Tile4 索引核对结果，复制路径未做 CPU swizzle。S8 原始平面另读私有快照核验。

[Blit 编码器](XeMTLDriver/Blit.inc) 限定 256²、单层整面、无别名。像素格式字段为 0、
usage 为 Unknown 的不透明 IOSurface 承载 BGRA8 Tile4。线性缓冲区以 1024 字节为行，
偏移按 4096 字节对齐，最多 256 行。Stencil 限定清零、前后面相同、全掩码写入和只读比较，
用 mask_vs / mask_fs 两次四顶点三角带。MPS 仅放行 SHA-256 匹配的系统
MPSNeuralNetwork default.metallib 中上述两个入口。SkyLight、QuartzCore、CoreImage、
MPS 均有原版着色器经 bundle 运行的证据，范围不包括四个框架的完整 API。

### 双 GT 电源与显示联动（离线）

[XeGraphics](XeGraphics/XeGraphics.cpp) 覆盖 25G342 的 setPowerState 槽 0x7e8。
[Lifecycle](XeGraphics/core/Lifecycle.cpp) 与 IRQ 共用设备锁。B2 已在仓内实现双 GT 资源分配与电源回调。
未测真实 S3/S0ix、驻留时间、功耗、面板移交或系统电源回调顺序。默认 START=0。

低于开机档位时停止接收提交，退 boost，核对 RC6/MC6 驻留计数增量后执行软复位。
保留频率策略，唤醒重新准备 GGTT、LRC、GuC、CT，等待启用确认后重新下发 SLPC，
不回写旧固件页。资源 ID 和提交戳跨代递增。重建前须由显示端移交扫描面，
未移交或复位失败保留映射。[联合仿真](tests/Sleep.inc) 在有未完成提交时进行
30 轮息屏或深睡与恢复，拒绝旧句柄、旧戳、旧帧，另测 MC6 计数冻结。
[板级仿真](tests/bringup.cpp) 另做 30 轮 GuC 重建，核验双队列 ACK、戳清零、
新提交和 Tile4 DPT 翻页，覆盖 23 个故障点。

复验命令沿用下节。两版各 2868/2868 槽、零纯虚引用，XeGraphics / XeFramebuffer
导入为 714 / 398 与 728 / 407，全部匹配 KDK。跨进程恢复 10 个渲染管线和 7 个计算内核。
17 段真机检查的 stall、hang、missed_irq、dispatch_faults 基线为 0、1、0、0x22，
各段增量均为 0。同一粘滞位再次置位无法区分。未以此判定 120 Hz 帧节奏达标。
USB 预检仅在本地生成审查包，禁止引导。

## 1.3m · Wave 14 · 双 GT 功耗仿真与原版系统着色器

### 7D55 本机结果

[验收程序](tests/Wave14.inc) 通过 NSBundle 加载构建目录中的 XeMTLDriver，
由原型工厂取得设备。库、管线、资源、编码和提交使用 Metal API。
底层走现役 IntelXe type 0，校验 PCI ID、用户栅栏和 GPU postsync。
单独的 IOAccelerator 5/6/8 握手返回 NVIDIAAccelerator，opened=3、queried=2、kr=0。
没有安装新 Kext，没有验证系统自动发现、WindowServer 接管或物理白果对照。

| 25G342，8086:7D55 | 实测结果 |
|---|---|
| RGBA16Float，64² 和 32² 两层，双线性采样、半纹素偏移、LOD 0/1/0.5 | RGhA IOSurface 四通道逐位 65536/65536 |
| CCS0 atomic_hist，64 组 × 64 线程，buffer 0 和 2 | 16/16 桶，最大值、总和及末尾哨兵正确 |
| QuartzCore read_surf_vert + read_surf_frag，mip 0 | BGRA8 IOSurface 65536/65536 |
| CoreImage convert_rgb8_to_rgba8_texture，RGB8 行距 768 | BGRA8 IOSurface 65536/65536，全部是有效像素 |
| 四个 pthread 各建一条队列，每线程 20 轮独立建库、建管线、提交及回读 | 80/80，冷编译 1 次、内存命中 79 次，leaks 报告 0 字节 |

两份原版 default.metallib 取自系统框架 Resources。整库 SHA-256 匹配后，
[加载器](XeMTLDriver/XeMTLDevice.m) 从直接 AIR 切片选取表列入口。仅执行这些着色器，
未运行完整 CoreImage 或 QuartzCore 框架。支持的 HDR 采样组合为共享二维纹理、
整层上传、线性 min/mag/mip 和 clamp-to-edge。[Quad.c](XeMTLDriver/Quad.c)
按 ISL 返回的偏移和行距写入每层。两种四边形使用四顶点三角带，目标均为 256²。
并发测试使用不同输入和独立队列，ISA 缓存同步首次编译，原型传输锁仍串行保护共享连接，
不能据此推断多条硬件队列并行执行。

### XeGraphics 离线功耗控制

[PowerMgmt](XeGraphics/hw/PowerMgmt.cpp) 每个 GT 一份，由所有者串行驱动。
对照仓内 [pcStart、slpcParams、slpcMinSet](../intelxe-mtl/kernel/IntelXe/xe_core.cpp)
和 [mediaPcStart、gpuSuspend](../intelxe-mtl/kernel/IntelXe/IntelXe.cpp)。
GT0 和 GT1 分别读取 0x138000、0x138020 的 RPn/RP0，越界策略直接拒绝。
在独立的 8 KiB GGTT 页上通过 CT 发送 SLPC RESET，最多等 1000 次 1 ms 进入 RUNNING。
0x3003 的 PARAMETER_SET 使用 0x602，参数 7 和 6 管理上下限，GT0 在改下限前按 RPe 设置参数 28。
仿真采用显式双 GT 下限策略，现役媒体 GT 默认可将下限留给 GuC。

0x3004 选择固件管理 RC。空闲释放 forcewake，由所有者每毫秒检查 GT0 RC6
和 GT1 MC6 累计寄存器 0x138108、0x138048，最多 1000 次。增量证明曾进入低功耗。
提交先等 forcewake ACK，首个交互请求提升下限，最后一个交互请求退休后恢复下限。
挂起要求队列已排空，通过 MMIO 发送 CLIENT_SOFT_RESET 0x5507。
所有者重建 GuC 与 CT 后重新启动策略。[仿真](tests/power.cpp) 覆盖两种 GT、
嵌套前后台请求、计数回绕、上下限、两类超时、逐次传输失败与挂起恢复。
两版 Kext 均链接并检查该模块，尚未绑定真实电源回调，未写物理寄存器或测量节电效果。

### 复验

先核对本次启动的故障基线。以下命令采用本机已有的粘滞掩码。

```sh
./hacktion counters
XE_METAL_LIVE=1 NM_EXPECT_DISPATCH_FAULTS=0x22 native-kext/scripts/verify_abi_and_build.sh
native-kext/scripts/stage_usb_package.sh
```

默认 START=0，隔离目录 START=1。两版各 2868/2868 槽、零纯虚引用，
XeGraphics 与 XeFramebuffer 的导入分别为 714/398 和 728/407，全部匹配 25G342。
ASan/UBSan 主机套件、仓库 7 项单测、跨进程恢复 8 个渲染管线和 5 个计算内核通过。
16 段真机检查的 stall、hang、missed_irq、dispatch_faults 基线为 0、1、0、0x22，
各段增量为零，无法排除同一粘滞位重复触发。该检查不评价 120 Hz 丢帧。
USB 预检只生成本地审查目录，禁止引导。

## 1.3l · Wave 13 · eDP AUX 与 7D55 Metal 真机测试

在 25G342 上沿用下节的双模式构建、实机回归和离线 USB 预检命令。
默认 `XE_ALLOW_LIVE_HW_START=0`。只有隔离目录使用 1。
`XE_METAL_LIVE=1` 仅允许测试程序通过当前已加载的服务提交，不改变 Kext 的启动开关。

### DDI A 与面板边界

[AuxBacklight](XeFramebuffer/hw/AuxBacklight.cpp) 采用 Display Ver 14 地址
`0x64010` 和五个大端数据寄存器 `0x64014…0x64024`。
依据为仓内 7D55 [端口表](../intelxe-mtl/kernel/IntelXeFB/IntelXeDisplayPlan.h)、
[AUX 与 I²C 帧](../intelxe-mtl/kernel/IntelXeFB/IntelXeFB.cpp)、
[背光能力位](../intelxe-mtl/kernel/IntelXeFB/IntelXeBacklight.h)和
[链路训练](../intelxe-mtl/kernel/IntelXeFB/IntelXeLink.cpp)。实现范围如下。

- 原生 DPCD 每次 1–16 字节，最多 8 次尝试，DEFER 间隔 400 µs，
  单次忙等待上限 10 ms。忙超时后不重发，不强制切断通道电源。
  EDID 块 0 和 1 各用一次偏移写、八次 MOT 读、一次地址形式 STOP。
- 按 `0x700…0x702`、`0x724` 探测亮度位宽。保留 `0x720` 和 `0x721` 无关位，
  仅选择 DPCD 模式并写 `0x722…0x723`。百分比钳位到 0–100，每毫秒插值一步，
  最多 1000 步，另计总线耗时。唤醒重新探测，用最后成功的百分比恢复。
- 调用者串行持有显示电源域，预先配置相同速率和通道数，并通过 Source 回调执行
  PHY 变更。CR 用 TPS1，EQ 按能力选择 TPS2/3/4，每阶段最多 5 次，
  读取各通道电平请求，退出训练后复查符号锁定和对齐。
  当前没有绑定真实面板所有者，未写物理 AUX、调光或执行睡醒。

[ASan/UBSan 仿真](tests/aux.cpp) 覆盖超时、忙、短回复、两类 DEFER/NACK、亮度边界、
五步渐变、恢复、训练成功与失败清理。提供 `XE_PANEL_EDID` 时还会将采集的 256 字节
EDO142 数据送入寄存器模拟器，逐字节读回并交给 PanelEDID 解析。本机样本为 798720 kHz。

### 标准 Metal 选择器与实际传输

[验收程序](tests/Advanced.inc) 用 NSBundle 加载本次插件，经原型工厂取得设备。
计算与绘制均走标准 Metal 选择器，底层仍使用当前 IntelXe type 0 提交。
5/6/8 握手单独测试现役 IOAccelerator，返回 `NVIDIAAccelerator`、opened=3、
queried=2、kr=0。没有安装新驱动，也没有验证系统自动发现、WindowServer 接管或白果对照。

| 8086:7D55 工作负载 | 本机结果 |
|---|---|
| UINT16 近面后画 UINT32 远面，两实例、D32 LESS、双 BGRA8 IOSurface | RT0、RT1 各 65536/65536 |
| 改为一条 UINT16 远面绘制、单实例，右半保留原值 | RT0、RT1 各 65536/65536 |
| CCS0 静态 256 B SLM 和线程组屏障，64 组 × 64 线程 | 64/64，max_err=0 |
| CCS0 write_2d，texture(0)，32 × 1 线程 | 65536/65536 |
| 原版 SkyLight SimpleVertex + SimpleTextureFragment | 65536/65536，覆盖 4096 点 |
| 同上，裁剪到 (80,110) 起的 36 × 27 区域 | 65536/65536，覆盖 828 点 |

[绘制](XeMTLDriver/Render.inc) 限定为 256 × 256、单采样、颜色 Load/Store、
D32 清为 1、LESS 写入。一个 pass 可提交最多两条同状态索引绘制，每条最多 4096 字节索引。
深度效果由重叠区域的两张输出验证。顶点、索引和采样纹理复制到提交缓冲，颜色目标直接映射。
[计算](XeMTLDriver/Commands.inc) 限定为已验证的三个内核。线程组额外空间按 16 字节对齐，
静态与额外空间共用 1 KiB 硬件分配。归约着色器使用静态数组，未验证任意动态指针参数。

使用 `newLibraryWithData:error:` 直接读取 25G342 系统 SkyLightShaders.air64.metallib。
仅对匹配整库 SHA-256 的系统文件接受 AIR 后的附加区，继续验证全部 31 个切片，
仅解码本次用到的两个函数。测试检查进程内 PSO 对象复用和跨进程磁盘 ISA 恢复。
每队列串行异步提交，硬件 user fence 与 PostSync 都成功才更新事件，完成回调恰好一次。
[事件](XeMTLDriver/Events.inc) 仅实现进程内计数和限时等待，不提供跨进程句柄。
成功时计数从 3 到 9，离线错误路径保持 3。四项开机计数增量均为零，
基线 stall=0、hang=1、missed_irq=0、dispatch_faults=0x22。相同粘滞位无法排除同位重触发。

### 2026-12-27 验收记录

两种模式各 2868/2868 槽、零纯虚引用、零编译警告。XeGraphics / XeFramebuffer
在默认模式解析 714 / 398 个导入，隔离模式解析 728 / 407 个，全部匹配 25G342。
ASan/UBSan、三个零泄漏检查、仓库 7/7 和 11 组真机计数器检查通过。
SkyLight 两次进程内热命中样本为 21591 ns 和 4178 ns。离线 USB 预检包
`/tmp/native-kext-usb-stage` 通过签名、KDK 依赖、ABI 与 10 项 SHA-256 校验，
其中 bundle 可执行文件与实测产物逐字节相同。未写入 U 盘或引导分区。

## 1.3k · Wave 12 · 7D55 预约、显示与 Metal（历史记录）

**禁止引导。** 默认 START=0 的 start 直接失败。隔离产物只在 build/isolated 和离线预检目录。
[ReservationOwner](XeGraphics/hw/Reserve.cpp) 和 [PCI 适配器](XeGraphics/hw/Provider.cpp)
在内核中仅编入 START=1。B2 已将 CSS、GGTT 窗口和 Family2 回调收归 PCI 提供者。
XeReserveMTL7D55V1 映射 BAR0、核对 BAR2、预检整个窗口并复制 CSS，
XeAcquireMTL7D55V1 通过支持分段 DMA 的 IOBufferMemoryDescriptor
分配 ADS、RCS/CCS 上下文和环、DPT 与 stamp，HardwareOwner 接续 CSS、页表和 CTB。
先停 DMA、交还扫描面，再逆序撤销映射。复位失败或扫描面仍被引用时保留整组资源，
仿真可在重新取得独占权后重试，内核不会强制释放。

[色彩编码与暗屏恢复](XeFramebuffer/core/ColorPipeline.cpp) 对照本仓 IntelXeFB.cpp
的 stageCtm、loadGammaLocked、planeNoarm 和 IntelXeHdr.hpp 的 writeDegammaRegs，
系数格式参考 [i915 ilk_csc_convert_ctm](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/i915/display/intel_color.c)。
Pipe A 使用 1024 项 RGB10、131 项 U3.24、3×3 Q16.16 输入和 6 个 CSC 系数寄存器。
恒等 LUT 每个原生节点精确，P3 变换按硬件精度量化。没有宣称任意色域转换无损。

[EDID 与电源](XeFramebuffer/core/EdidAndPower.cpp) 对照
[DRM 详细时序](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/drm_edid.c)、
[DisplayID 校验](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/drm_displayid.c)
及本仓 IntelXeFB.cpp 的 powerApply 和 resume。EDID 1.4 基础 DTD 的时钟上限为
655.35 MHz，目标时序取 DisplayID Type I/VII。只接受 EDO142 的 10-bit、3250×2048 总周期。
DDC 只读提供方的 IODisplayEDID。已打开时 IOFramebuffer 调度电源工作，setAttribute
执行状态迁移。未完成翻页时拒绝下电。保存模式和色彩、退出 PSR2、停翻页、暗屏、断链，
唤醒时先训练，再恢复 LUT/CTM，新帧代次递增且锁存后才允许亮屏。
XePanelStep7D55V1 需由受信任的面板所有者同步提供保存、暗屏、下电、训练、新帧锁存和亮屏操作。
1.3k 尚未提供 AUX 训练和背光控制，缺少这些操作时拒绝对应迁移。未测试物理睡醒。

[Metal](XeMTLDriver/Commands.inc) 通过原型设备的标准 Metal 选择器提交。范围限定为
128×128 RGBA8、归一化 nearest/clamp、源 Alpha 与 1−源 Alpha 同时作用于 RGB 和 Alpha，
256×256 BGRA8 IOSurface。tex_blend 没有 UBO。另用 compositor 测试 VS buffer(0)
的 32 字节仿射与染色参数和 FS buffer(1) 的 16 字节裁剪矩形。
[缓存](XeMTLDriver/Cache.inc) 对计算调用 nm_isa_get，渲染另存链接后的 VS/FS 和批命令所需
标量，按 AIR 摘要、入口、ABI 和描述符区分，禁止序列化指针。更改批命令布局需更新缓存版本。
门禁使用独立私有目录，验证冷编译、跨进程磁盘命中和二次创建的内存命中。
离线运行不打开设备。实机回归使用当前 IntelXe 提交服务，不安装或加载新 Kext。

### 1.3k 验证记录

在 25G342 上运行以下命令。XE_PANEL_EDID 指向只读采集的 256 字节二进制，XE_GUC_CSS
指向与仓库 probe-guc.sha256 匹配的文件。省略两项可使用合成数据。固件和面板数据不入库。

```sh
./hacktion counters
XE_GUC_CSS=/path/to/mtl_guc_70.bin XE_PANEL_EDID=/path/to/edo142.bin \
  XE_METAL_LIVE=1 NM_EXPECT_DISPATCH_FAULTS=0x22 native-kext/scripts/verify_abi_and_build.sh
native-kext/scripts/stage_usb_package.sh
```

实读 EDO142 为 798720 kHz，10-bit，2880×1920 @ 120 Hz。GuC 70.53.0 共 320320 字节，
模拟 DMA 319936 字节。23 个故障覆盖 2 个 BAR、CSS 版本、GGTT 占用、9 个分配、
8 个启动故障及 2 个停机故障，最终 0 存活块。50 轮息屏、深睡与唤醒，每轮先拒绝一帧旧内容。
ASan/UBSan 和系统 leaks 分开运行。新双 Kext 未启动，没有实体白果对照。

2026-12-27 最终门禁通过。两种模式各 2868/2868 槽，零纯虚引用、零编译警告。
XeGraphics / XeFramebuffer 导入默认 714 / 398，隔离 728 / 407，全部匹配 KDK。
connections、bringup、display 均为 0 泄漏，仓库单测 7/7。USB 离线预检副本签名、
8 / 7 项 KDK 依赖、10 项 SHA-256 及隔离 ABI 全通过，未写入物理 U 盘。

本机 8086:7D55 原型提交实测如下。时间为一次进程内创建的样本，首列时间包含磁盘读取。
另在全新目录冷编译后以第二进程重读，计算及三对渲染阶段的 7 个 SHA-256 全部一致。
每次二次创建还直接比较 ISA 字节并要求小于 100 微秒。

| 路径 | 首次创建 µs | 内存命中 µs | 结果 |
|---|---:|---:|---|
| vec_add CCS0 | 387.113 | 9.859 | 4096/4096 |
| tri_render BGRA8 | 477.838 | 4.775 | 65536/65536 |
| tri_render RGB10A2 Tile4 | 451.201 | 4.598 | 65536/65536 |
| tex_blend RCS0 | 479.732 | 6.426 | 65536/65536，覆盖 4096 |
| compositor UBO RCS0 | 423.957 | 5.594 | 65536/65536，裁剪后覆盖 3468 |

跨进程 BGRA8 和 RGB10A2 Tile4 也分别为 65536/65536。现役 NVIDIAAccelerator 的
5/6/8 握手 opened=3、queried=2、kr=0。七段 stall、hang、missed_irq、dispatch_faults
从 0、1、0、0x22 起增量均为 0，不能排除粘滞位同位重触发。桌面 vbl_miss 从 826051 增至
826058，未归因，未签收 120 Hz。

## 1.3j · Wave 11 · 7D55 启动与显示（历史记录）

**禁止引导。** 默认 `XE_ALLOW_LIVE_HW_START=0`。[PCI 提供者](XeGraphics/hw/Provider.cpp)
仅编入隔离版。ABI 门禁检查两份二进制的 `XeAcquireMTL7D55V1` 符号是否按此隔离。
Wave 11 的外部启动资源要求已由 B2 接管流程替代，当前边界见文首。

### 7D55 真值与范围

- [GGTT 和 DPT](XeGraphics/hw/MTL.cpp) 对照
  [Linux Xe 的 xelpg_ggtt_pte_flags](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/xe/xe_ggtt.c)、
  本仓 IntelXe/xe_probe.cpp 的 GSM 初始化与 IntelXeFB/IntelXeUma.h 的 fillDptTiled。
  通过 BAR0 + 8 MiB 写 GSM，另校验 BAR2 映射。每项 8 字节，4 KiB 页，地址上限 48 位，
  PAT 在 53:52，位 0 为有效位。GT0 使用 PAT3，GT1 共享页使用 PAT2，像素受 46 位 DMA 限制并使用 PAT2。
  60 行各取 90 个有效 Tile4 页，DPT 每行填至 128 项，PLANE_STRIDE 仍为 90。
  Pipe A 0x7026c 位 19 禁用 DPT 时拒绝提交。窗口偏移是本项目布局，按租约基址重定位。
- [启动状态机](XeGraphics/hw/GuCBoot.cpp) 依据 IntelXe/IntelXe.cpp 的 do_gt_reset、
  xe_probe.cpp 阶段 3、xe_regs.h、guc_abi.h。先取得 GT 和 Render Forcewake，
  再写 GDRST 0x941c，检查 MIA 复位位，发布 GGTT。WOPCM 0xc050 和 0xc340
  保留 8 MiB 内的固件锁，未锁时按 4 MiB 布局写后校验。锁定不可逆，回滚不尝试解锁。
  ADS 头 4572 字节，策略 96 字节，系统信息 640 字节，私有区从 0x6000 开始。
  MMIO 保存列表与 golden context 按最小探针清零，不支持故障重放。
  DMA 和 READY 轮询沿用 [Hardware.cpp](XeGraphics/hw/Hardware.cpp)。
- [寄存器表](XeGraphics/hw/MTLOffsets.inc) 取自 MIT 的 IntelXe/xe_probe_lrc.inc，
  RCS0 使用 mtl_rcs，CCS0 使用 dg2_xcs。按 lrc.h 写 PML4，16 KiB 环后跟
  PPHWSP 和 13 页上下文。描述符沿用本仓 GuCTransport 的 0x119 标志。
  CCS0 使能确认后再注册 RCS0。现有提交只接受经过验证的 opcode 2，按 xe_core.cpp
  jobPost 写 RCS token 和用户中断。stamp 页第 0 行留给 Family2，第 1 行记录 token。
  此仿真没有执行 Metal 着色器，也未测试 CCS0 工作负载。
- [主机仿真](tests/bringup.cpp) 校验 PCI 状态、GGTT 冲突、两类 LRC、CT 报文、
  资源提交和显示锁存。8 个分配失败、8 个启动故障、2 个停机故障。
  复位失败或 SURF/LIVE 仍指向 DPT 时保留映射，仿真恢复控制后显式重试。
  内核路径不自动重试。可用 `XE_GUC_CSS=/path/to/mtl_guc_70.bin` 提供本机文件。
  未提供时使用合成 CSS。两者均由模型回应 DMA、认证状态、CT 和 VBlank。

### AGDC 单内屏查询与流配置

本机 25G342 KDK，AppleIntelICLLPGraphicsFramebuffer 的 IntelFBClientControl::doAttribute。
[查询实现](XeFramebuffer/core/Callbacks.hpp) 和 [边界测试](tests/callbacks.cpp)
只接收内屏端口 1。下表长度为本实现覆盖的最小输出，未推断完整私有结构长度。

| 选择器 | KDK 分派及字段依据 | 返回 |
|---|---|---|
| 0x925 | 0xa5e50、0xa6c20[5]、0xa681e、0x810c1–0x810eb | 12 字节，+8 为状态，随 HPD 后回读、供电与回滚状态刷新 |
| 0x941 | 0xa625e、0xa6c44[1]、0xa6b20、0x822d6、0x8234a | 16 字节，+8 为 0x0101001a，+12 为 13，未声明可选能力 |

0x921 在 0xa67c6 调用 GetLinkConfig。0x805d4 起读取详细时序 +12，
0x8066a 起写输出 +16，0x806f5 写 +0xac。只提供 FB 0 的 0xb0 字节只读快照，
含已记录时序、端口 1、流 0、RGB444 SDR 与启动链路色深。标志位 0x9 是候选值。
[流配置](XeFramebuffer/core/Stream.hpp) 对应 0xa6c58 跳转表第 8、9 项。
0x988 按零基块号取校验过的 EDID，12 字节头后写入 128 字节，数据来自 AUX 或 PCI 提供者。
0x989 输入 36 字节，无输出为设置，有输出为读取。端口 1、流 0，按 0x80ebe、
0x80ed0 检查 +10/+19，保存 28 字节不透明负载，切模式、HPD 和离线时失效。
这条路径只保存协商状态，未将未知字段写入硬件，不支持扩展电源接口。
XeFramebufferDiag 导出 tile4_base、edid_blocks、agdc_port、agdc_selector、
agdc_result、agdc_stream_configured、link_bpc 和 rgb444。选择器与结果只记录流请求。
未采集 WindowServer 调用频次，也未验证 ICL 基础能力位在 7D55 上的实际表现。

### 2026-12-27 验证记录

两种模式均通过 2868/2868 槽、零纯虚引用和全部导入检查。XeGraphics / XeFramebuffer
默认导入数 714 / 401，隔离版 728 / 408。ASan/UBSan 通过，connections 和 bringup
分别经系统 leaks 检查为 0 字节，仓库测试 7/7。实读本机 70.53.0 CSS 共 320320 字节，
模拟 DMA 319936 字节，18 个故障场景通过。USB 暂存副本签名、依赖和 10 项 SHA-256 均通过。

现役 NVIDIAAccelerator 的 5/6/8 只读握手 opened=3、queried=2、kr=0。
Compute 4096/4096，单进程与跨进程 BGRA8 和 RGB10A2 Tile4 四次各 65536/65536。
五段的 stall、hang、missed_irq、dispatch_faults 基线为 0、1、0、0x22，增量均为 0。
同窗桌面 vbl_miss 从 811673 增至 811857（+184）。未归因，未签收 120 Hz。
新 Kext 未安装或加载，没有白果对照。

在仓库根目录依次运行

```sh
native-kext/scripts/verify_abi_and_build.sh
native-kext/scripts/stage_usb_package.sh
```

第二条只在 `/tmp` 暂存。默认读取 `build` 的两份禁用启动的 Kext 与插件。
检查副本的 Bundle ID、KDK 各声明提供者的精确 CFBundleVersion、签名、启动分支、
导入、全部虚表、禁用符号和动态依赖。输出 `/tmp/native-kext-usb-stage/` 下的三个包、
`SHA256SUMS` 和 `REVIEW.txt`。重复运行会保留旧包。Kext 为 ad hoc 签名。
nm 导出匹配不证明 KPI 可用，签名通过不证明系统会允许加载。

## 1.3i · Wave 10 历史基线

### 启动、事件和显示

- XeGraphics 先匹配 8086:7D55。平台成功返回时必须已经持有复位、ADS、WOPCM、
  LRC、两个地址分配器、已固定的 stamp 页、GuC CSS 和相应的解除函数。失败由提供者
  自行撤销。调用方绑定同一 PCI 提供者的 XeFramebuffer，调用 prepareBoot，检查
  GuC 70.53.0，再映射 BAR0、固定固件和 CT、启动 GuC、接入 MSI-X 工作循环。
  失败先断开 IRQ、停 DMA，再释放固定页、映射和平台引用。平台端的故障回滚仍待实测。
- [事件机](XeGraphics/Events.inc) 沿用 Fast2。Family2 的 0x880 在 0x3e83b 调
  0x888 分配，0x3e873 调 0x118 初始化。0x138 对应每通道 64 字节间距，0x2a0
  写入偏移与 stamp。只允许单 RCS 通道，0x2a8/0x2b0/0x2b8 不支持跨引擎屏障。
  RCS token 精确退休后读取独立的 Family2 stamp 页，按 32 位回绕去重，再调用
  0x228 对应的 signalStamp。平台必须保证 GPU 在退休前写入这两种状态。
  0x998 和 0x9d0 创建 XeTask，按 ICL 0x4c52–0x4c71 传入两个分配器。
- Family2 的 IOAccelDisplayMachine::start(IOPCIDevice*) 通过 0x8d8 发现 framebuffer，
  0xe04f 调 0x908，0x3f26b 调 0xa48，0x3f290 调管线 0x850 初始化。
  [显示连接](XeGraphics/hw/DisplayLink.hpp) 由同一 PCI 下的两个服务同步建立，
  传递真实生产完成和 Pipe A IRQ。SDK 0x9f8 只接受当前 2880×1920 标称 120 Hz、
  深度索引 0 的 RGB10A2 模式。0xad0/0xad8/0xae0 注册、注销和开关 VBlank，
  拒绝过期句柄。AGDC 只支持只读 1 和 0x980，长度 0x2c 和 0xdc，依据 ICL FB
  0xa6207、0xa6731、0xa6c58 和 0xa6015。报告本驱动身份，外接端口掩码及指针清零。
  其余链路训练、显示能力扩展和配置写操作仍不支持。

### 1.3i 证据范围

两种模式各检查 13 类、2868 槽和尾零。XeEventMachine 为 0xd40 字节、95 槽，
XeTask 为 0x258 字节、51 槽。默认两个 Kext 分别匹配 713 和 398 个导入，
隔离模式分别为 725 和 405。新增 [主机测试](tests/callbacks.cpp) 覆盖序号回绕、
重复通知、过期句柄、停机与 AGDC 越界。故障注入只覆盖主机可执行路径。
现役驱动回归通过 `XE_METAL_LIVE=1 NM_EXPECT_DISPATCH_FAULTS=0x22` 显式开启，
该值仅适用于当前已经观测到该故障掩码的会话。未执行新 Kext 的内核构造和硬件启动。

2026-12-27 最终运行通过 ASan/UBSan、连接测试的系统 leaks 检查（0 字节）、
仓库测试 7/7 和三份副本签名验证。预检负例分别拒绝错误依赖字典和混入的默认构建。
现役 NVIDIAAccelerator 的 5/6/8 握手 opened=3、queried=2、kr=0。Compute
4096/4096，单进程与跨进程 BGRA8、RGB10A2 Tile4 四次各 65536/65536。
五段检查的 stall、hang、missed_irq、dispatch_faults 基线 0、1、0、0x22，增量均为零。
桌面 vbl_miss 从 803255 增至 803260。没有白果对照，未签收 120 Hz 零迟到。

## 1.3h 历史连接与验收范围

开关仍默认为 0。隔离构建只写入 `build/isolated/`，两种产物均禁止安装。
本轮只运行主机仿真、产物检查和现役驱动回归。未启动新 Kext。

- [GuCPhysCT](XeGraphics/hw/GuCPhysCT.cpp) 使用单块 0x22000 字节可见于 GGTT 的
  WB 一致性内存。对照 [Linux CTB ABI](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/xe/abi/guc_communication_ctb_abi.h)
  及本仓 7D55 的 IntelXe.cpp `ctSetup`、`ctSend`。两个 64 字节描述符在 0/0x800，
  环在 0x1000/0x2000，容量采用本机 1024/32768 dword。六个 KLV 经 GT0
  VF_SW_FLAG0 注册，再发送 CONTROL_CTB。原子读写索引，发布 tail 后写
  0x1901f0。MSI 仅消费已实现的 MODE_DONE，RCS0 stamp 独立退休。
  满环不覆盖、不敲门铃。坏包或超时使通道失效，重用前由平台停止 DMA 并重新注册。
- [资源与队列](XeGraphics/XeGraphics.cpp) 共用设备的单个 48 位 PPGTT。
  `newSysMemory`、`newMemoryMap`、`newResource` 均有对应子类。Family2
  0x3eb3c 调用资源 init，0x2c0a7 初始化，0x33c30–0x33c50 遍历已解析的内核资源。
  Shared +0x100 只用于核对 IOAccelShared2 身份。按页导入已验证的描述符或 IOSurface，
  无连续物理页要求。MemoryMap 提交核对资源 +0x40 与 GPU VA。队列 0xa00 在父类
  prepare/complete 之间接收单资源时间戳命令。仅允许一个共享客户端、一个绑定、一个在途
  token。资源引用可跨越 complete，直到硬件 stamp 退休。客户端 stop 在未退休时先
  调用同步 quiesce，再撤销页表、complete 并释放描述符。关闭后需要重建会话。
- [显示对象](XeGraphics/Display.inc) 核对 Family2 0x3f26b 工厂和 0x3f290 init。
  IOAccelDisplayPipe 为 0x318 字节，XeDisplayPipe 为 0x3d8。0x858 返回显存对象，
  0x8b8 提交，0x8a8 处理延迟执行，0x8b0 查询完成。事件位置取自 0x4cba2 和
  0x4d43d 的 transaction +0xa0。Tile4 须核验生产者 fence，换面还须核验
  Pipe A VBlank 和 SURFLIVE。Family2 成功或失败均可调 0x8e0，不能据此判断锁存。
- [Panel](XeFramebuffer/hw/Panel.cpp) 依据 [Stage 3a](../docs/native-bringup/stage3-power-display-input-audit.md)
  区分 PSR2 能力、请求和硬件状态。空闲窗口要求链路及 sink 已配置、固定刷新、
  无脏区、fence 和 AUX 排空且有唤醒预算。只在 PSR2 状态为 3、7 或 8，DMC 已加载、
  水位及 power well 满足时放行 DC5/6。DC_STATE_EN 低两位取 1 或 2，不能据此声称
  已驻留。翻页和光标更新先撤销 DC、PSR2，退出未确认则拒绝写平面。十位模式保留
  FBC 禁用门控。尚无十位 FBC 并行能力或实际压缩证据。
- [故障与时序测试](tests/connections.cpp) 覆盖双向跨环、背压、损坏包、超时、
  CT 分配和固定的 5 个失败点、32 个离散 PAT3 页和 33 个导入失败点、嵌套准备、
  在途退出、无 DMC、DC6 光标退出与 DC5 翻页退出。模拟 120 Hz 目标锁存 1，
  missed 0，lateFence 0。ASan/UBSan 与系统 leaks 分开执行。

### 25G342 最终门禁记录

2026-12-27，`XE_METAL_LIVE=1 NM_EXPECT_DISPATCH_FAULTS=0x22`。两种模式各验证
11 类、2722/2722 槽，含 XeDisplayMachine 284、XeDisplayPipe 306、XeSysMemory 66、
XeMemoryMap 57。两个 XeGraphics 各有 25 个名称包含 XeDisplayPipe 的已定义外部符号。
默认 XeGraphics/XeFramebuffer 分别解析 634/398 个导入，隔离模式 644/400，
无纯虚引用、未匹配导入或编译警告。主机 ASan/UBSan 通过，系统 leaks 检出 0 字节泄漏，
仓库测试 7/7 通过。针对 041ae22 的三角形批次显式关闭 quad/integer，
compositor 片元 ISA 实测为 1328 字节，仍校验 SIMD16 与 SHA-256。

现役 NVIDIAAccelerator 执行 5/6/8 只读握手，opened=3、queried=2、kr=0。
Compute 4096/4096，单进程和跨进程 BGRA8、RGB10A2 Tile4 四次均 65536/65536。
各阶段 stall、hang、missed_irq、dispatch_faults 增量均为 0，基线为 0、1、0、0x22。
桌面 vbl_miss 从 776710 增至 776730，不能签收真机零迟到。

**未签收的真机边界**。隔离构建的 prepareBoot 尚无平台调用方。
[Family](XeGraphics/hw/Family.hpp) 需要任务所有者提供 range、安装根页表并刷新 TLB、
写入 LRC 和 stamp，显示所有者提供显存对象、事务解码、事件通知、IRQ 和模式切换。
平台还须保证复位、ADS、WOPCM、GGTT、DMA 静默和回调生命周期。事件机和 GPU task
工厂仍为空，不能据此启动完整 Family2 服务。仿真执行与内核共用的核心，未执行
KDK 基类构造或真实 GuC、PSR2、DC 寄存器操作。现役服务回归只覆盖用户态路径。

## 1.3g 历史联合验证

默认输出在 `build/`。六个类的 `start` 均由
[编译期开关](abi/25G342/Gate.hpp) 保护，默认值为 0。验证器检查默认二进制
在返回 false 前不调用函数。开关为 1 的独立编译结果仅写入 `build/isolated/`。
每种模式都检查 2009 槽、类大小、纯虚引用和 KDK 导出。两个目录均禁止安装。

- [XeGraphics](XeGraphics/XeGraphics.cpp) 限定 PCI 8086:7D55，持有 BAR0、
  Forcewake 和 GuC 启动状态。启动需要内核所有者先提供复位后的固定 GGTT、
  ADS、WOPCM、70.53.0 CSS 和 CT 交换回调。缺少这些条件时隔离构建也拒绝启动。
  5/6/8 使用 Family2 的工厂、生命周期及 externalMethod。共享客户端为 48 位
  PPGTT 单独分配连续内存。仅开放 Device 0/1、Shared 0/1/7/8、Queue 0/1，
  先检查参数个数、结构大小和异步端口，再由父类解析私有参数。
- [XeFramebuffer](XeFramebuffer/XeFramebuffer.cpp) 配对 XeFBClientControl，
  只描述内屏 10 bpc 模式。[事务](XeFramebuffer/core/Transaction.cpp) 由显示所有者
  串行提交、通知生产完成并传入 VBlank。硬件帧号推进且 PLANE_SURFLIVE 命中后才
  回调完成。超时恢复旧平面，失败帧不报成功。不能将 Tile4 当作线性 CPU aperture。
- [主机集成](tests/lifecycle.cpp) 在 ASan/UBSan 下走合成 CSS、模拟 MMIO、
  H2G 注册与使能、G2H MODE_DONE、5/6/8、共享内存、异步通知端口、提交、
  外部 fence 退休与翻页。2880×1920×4 共 5400 个 PAT3 叶项，337 组 PS64 加
  8 个普通尾页。PLANE_CTL 为 0x82101408，PLANE_SURF 为 0x02000000。
  测试覆盖迟到、旧平面恢复、在途断连、过期 token 和停机释放 Forcewake。
  G2H 确认上下文使能，命令完成由独立 fence 驱动，不虚构 GuC 退休消息。
- [分段编码](XeMTLDriver/Segment.h) 依据 Family2 0x33a68、0x33b44、0x33b68
  和 0x45b1a、0x45847。仅支持 24 字节头、单个 88 字节组、一个资源 ID 和
  16 字节时间戳命令。连续拼接只作为内部快照，线上布局拆为两块共享内存。
  资源创建回包仍为仿真输入。Shared 7 的 16 字节回包按 0x2cde2 和 0x2a23e 解码。
- 真机模式额外启动独立 Producer 和 Consumer。每轮使用唯一 bootstrap 名称，
  Mach 消息仅携带 IOSurface 发送权和 ID。Producer 用 bundle 的 Metal 绘制，
  Consumer 不加载插件，核对 ID、格式、尺寸、行距后只读锁定，按线性或 Tile4
  地址逐像素校验。BGRA8 和 RGB10A2 Tile4 均实测 65536/65536，三角形内 4096。
  监测 stall、hang、missed_irq、dispatch_faults 的增量。桌面 vbl_miss 单独观察。

### 本机验收记录

两种模式均通过 2009/2009 槽，含 XeAccelResource 的 79 槽。默认模式 XeGraphics
和 XeFramebuffer 各解析 519、400 个导入，隔离模式各 528、402 个，纯虚引用均为零。
ASan/UBSan 主机套件和仓库引用与资产检查 7/7 通过。现役服务 NVIDIAAccelerator
打开 3 个连接，查询 2 次，返回 0。Compute 4096/4096，单进程与跨进程的 BGRA8、
RGB10A2 Tile4 均为 65536/65536。两轮 stall、hang、missed_irq、dispatch_faults
增量均为零，既有 hang=1、dispatch_faults=0x22。首轮桌面 vbl_miss 增加 1，
最终轮 727789 → 727789。以上结果不覆盖新驱动上机。

### 25G342 提交结构与中断证据

- DSC 的 `IOAccelCommandQueueSubmitCommandBuffers` 从 +4 读取计数，
  按 8 + 24 × count 计算长度并选择方法 1。Family2 0x44210、0x44292 校验长度与计数，
  0x451a5–0x451bb 取两个 u32 和两个 u64。0x46fb1、0x46fc3 对两个 ID 分别调用
  `lookupDeviceShmem`。仅实现单项，头部首字与末两个 u64 保持零，未假设其语义。
- [编码器](XeMTLDriver/IOAccel.c) 把时间戳命令放在第一块，第二块的 16 字节头在
  +8 写段数 1，+12 写 0（0x47165、0x472dd 单块路径）。0x45fe2、0x45ffd、
  0x460c9–0x4610d 对应段头 +8/+12 的命令起止、+16/+20 的资源数与组数。
  端口关闭顺序为队列、资源、两块共享内存逆序、Shared、Device。
- [启动所有者](XeGraphics/hw/Owner.cpp) 按 BAR0、CSS 连续页、地址空间连续页、
  GGTT 固定顺序获取，逆序释放。主机注入 10 种失败，含短物理段、未对齐地址、
  空 CPU 映射与固定失败。平台仍须提供 GGTT 固定及解除、复位、ADS、WOPCM 和 LRC。
- 资源基类 C2 0x2108f 给出 0x180 字节，`allocMemory`、`initialize`、`prepare`
  继承槽为 0x120、0x140、0x170。7 个纯虚槽按 ICL `IGAccelResource` 参数编码核对，
  暂无分页重建和 aperture 实现。6 个非导出继承方法经导出的父虚表尾调，核对每条
  跳转与重定位。Family2 0x243cf 调用 IOSurface 0xa63c 的 `getMemoryDescriptor() const`。
  [绑定](XeGraphics/core/Backing.hpp) 只接收已准备的连续物理段，解除映射后配对释放。
- [中断](XeGraphics/hw/Interrupt.cpp) 对照 IntelXe.cpp 4514、4604–4663，
  由单个 PCI 消息中断源分发。GT0 OTHER 实例 0 的位 15 消费 G2H MODE_DONE，
  RCS0 用户中断读取独立 stamp，只有匹配在途 token 才唤醒。禁止用 MODE_DONE 代替退休。
  [显示端](XeFramebuffer/hw/VBlank.cpp) 对照 IntelXeFB.cpp 135–140、5073–5124，
  检查 GFX/Display 位 16、Pipe A IIR 位 0，读取 0x70040 并过滤重复帧。
  Family2 0x4d67a 的基类实现直接返回。调用方必须提供持有到完成或取消的真实
  DisplayPipe 和 IOAccelEvent，按虚槽 0x8e0 分发。

**验收边界**。主机测试执行共享核心、模拟 IOConnect、合成 CTB、MMIO 和 backing。
隔离内核的 `prepareBoot` 尚无平台调用方。Family2 资源创建到 `bindSurface`、
共享内存解析到 `submitPages`、物理 CT 环和门铃、显示对象到 `submitFamily` 的运行时
连接均未签收。共享客户端的独立页表尚未和设备地址空间统一。AGDC 私有属性、
系统 DisplayPipe 生命周期及异常停机后的 DMA 静默也未验证。真机 Metal 使用现役
IntelXe 原型通道。标准 5/6/8 仅做只读握手。禁止加载本阶段双 Kext。

## 1.3e 标准传输与硬件层

[标准传输](XeMTLDriver/IOAccel.c) 通过 `XeIOAccelerator.handshake` 打开同一
IOAccelerator 的 5、6、8，读 Device 0/1 各 64 字节，按 8、6、5 关闭。
真机门禁从已签名 bundle 取出该接口。本机现役节点返回 NVIDIAAccelerator。
只读握手成功不代表该节点支持新驱动的命令格式。

`XeIOAccelerator.exchange` 仅匹配 XeGraphics。每次交易独占连接，调用 Shared 0
创建、Queue 1 提交、等待、关闭队列、Shared 1 释放，保留首个错误。25G342
方法表只确定变长结构及标量数量。调用者提供资源请求、回包解析、命令结构和有界
等待函数。可选 XeChannel 请求 Shared 7，注册 Queue 0 异步通知，关闭队列后
以 Shared 8 销毁共享内存。等待超时后必须保留外部映射直至确认硬件停止。
[Mock](tests/ioaccel.c) 覆盖 26 个失败注入位置（含两种交易流程）及畸形回包。

[硬件层](XeGraphics/hw/Hardware.cpp) 对 8086:7D55 映射非缓存 BAR0。
Tahoe 将 IOPCIDevice 标为弃用，仅在内核适配函数签名局部处理该诊断。
GT0 含 Render，GT1 使用媒体 GSI 偏移。每域引用计数，ACK 超时回退。
CSS 检查结构、版本、长度与 RSA 区间，HuC 先解析 GSC CPD。签名认证由硬件负责。
GuC DMA 入口要求调用方已完成复位、固定 GGTT 映射、ADS、启动参数和 WOPCM 锁定。
本阶段只在仿真器执行 DMA，不运行真实硬件初始化。可用本地固件额外复核布局。

```sh
native-kext/build/hardware-tests /path/to/mtl_guc_70.bin /path/to/mtl_huc_gsc.bin
```

本机 GuC 70.53.0 与 HuC 8.5.4 解析得到上传长度 319936 和 558784 字节，
RSA 各 384 字节。两镜像共同分区算例的 base 为 0x90000，size 为 0x367000。

[内屏](XeFramebuffer/hw/Panel.cpp) 仅接管已建立的 Pipe A、DDI A 四通道 SST
10 bpc 模式。依据像素时钟和 HTOTAL/VTOTAL 核对 2880×1920、120 Hz ±0.5 Hz。
PSR、PSR2 或 FBC 开启时拒绝翻页。调用者负责链路、水位和映射。
RGB10A2 低位为 R，设置 RGBX 顺序位。Tile4 以 128 字节为步长单位，
最后写 PLANE_SURF，帧号变化且 SURFLIVE 命中后才确认。超时恢复旧平面，
恢复失败保留两块映射。[三组仿真测试](tests/hardware.cpp) 覆盖 Forcewake、
CSS/WOPCM/DMA、翻页及异常恢复。未验证真实面板翻页、低功耗或 120 Hz 帧节奏。

## 1.3d 真机门禁

在仓库根目录先运行 `./hacktion counters`。确认本次开机已有的故障位后再显式开启真机模式。
默认期望 dispatch_faults 为 0，1.3h 本机 25G342 的既有值为 0x22，复现命令如下。

```sh
XE_METAL_LIVE=1 NM_EXPECT_DISPATCH_FAULTS=0x22 native-kext/scripts/verify_abi_and_build.sh
```

[验证程序](tests/verify_metal_live.m) 用 NSBundle 加载插件，由主类
`+xeDeviceWithLiveTransport:` 选择传输。传 NO 时编码可用，提交以 Error 结束，不开端口。
传 YES 时核对 8086:7D55，服务不可用则返回 nil。工厂之后仅调用标准 Metal 方法。
[编码器](XeMTLDriver/Commands.inc) 每个命令缓冲区支持一次 dispatch 或一个渲染 pass。
1.3l 起 commit 异步提交，队列等待硬件 user fence（2 秒超时）并检查 PostSync，waitUntilCompleted 等到回调结束。
[传输接口](XeMTLDriver/XeTransport.h) 隔离引擎、VM 和提交生命周期。
这三项真机提交仍使用已加载的 IntelXe type 0 原型通道。

| 7D55 目标 | 输入与布局 | 本机 CPU 逐项比对 |
|---|---|---|
| CCS0 | vec_add，64 组 × 64 线程，三个 PAT3 页对齐缓冲区，偏移 4 字节 | 4096/4096 |
| RCS0 | tri_render，256×256 BGRA8 线性 IOSurface | 65536/65536 |
| RCS0 | tri_render，256×256 RGB10A2 Tile4 不透明 IOSurface | 65536/65536 |

渲染固定为单采样、Load/Store、顶点 0–2 的三角形，命中 4096 点，背景 61440 点。
Tile4 的 IOSurface 使用格式码 0，调用方必须了解布局。两种目标均直接映射原始页面，
无影子缓冲。这里只支持受信任的本仓样例，不验证任意着色器的内存访问。
运行时图像检查区分系统 libllvm-flatbuffers 与 LLVM 编译器。
每次提交后检查开机计数，原始快照在 build/before、build/after-{compute,render,tile4}。
dispatch_faults 0x2 → 0x2，missed_irq、hang、stall 均 0 → 0。粘滞位相同无法排除同位重触发。

**对象边界**。无有效系统队列时，实测私有 MTLIOAccelCommandBuffer 的析构会在
MTLUnsignedAtomicDecrement 崩溃。私有队列、命令缓冲区、缓冲区、纹理的继承探针
使用 XeABI 前缀，保留原始父类大小、协议和方法校验。实际运行的 XePrototypeDevice、
XeMTLCommandQueue、XeMTLCommandBuffer、XeMTLBuffer、XeMTLTexture 及编码器使用
NSObject 生命周期，单独验证所用 Metal 方法签名。只实现上述 Metal 子集，未实现系统
自动发现、完整 MTLDevice 协议或沙盒加载。库、函数和管线使用下表的 Metal 父类。

## 1.3d 离线控制面

- [GuCTransport](XeGraphics/core/GuCTransport.cpp) 按本仓 7D55 实现封装 CTB/HXG。
  主机模型每环 512 个双字，H2G 尾部补零，G2H 支持跨尾读取。单上下文按 LRC 注册、
  调度使能、MODE_DONE、提交、外部 fence 退休推进。doorbell 只统计发布次数。
  畸形消息或超时清环，保留 token 水位。未接入固件、MMIO、中断或实际 GT 复位。
- [DisplayPipeSync](XeFramebuffer/core/DisplayPipeSync.cpp) 使用 Panel 周期和调用者给出的
  锁存提前量，跟踪相位误差、跳帧、生产者时间线及单个待锁存目标。每个错过目标只计一次。
  [状态机测试](tests/sync.cpp) 与原有主机测试均开启 ASan 和 UBSan。
  两个模块已编入离线 Kext，未用于上面的真机用户态提交。


## 1.3c 离线验收

`xcrun metal` 和 `metallib` 现场生成四份输入。验证器在当前进程用 NSBundle
加载插件，通过 XeMTLDevice 的 xeNew 系列类方法执行三个同名用途的实例方法所共享的编译逻辑。
保留设备分配禁令。输入限定为当前 Xcode 生成的连续、16 字节补齐的 Darwin AIR 包装。
先校验长度、入口数和逐段 SHA-256，再解码 AIR 并检查函数名与阶段。函数拥有解码结果，
管线复制编译器生成的 ISA。验证器检查空数据、截断、损坏、缺失函数及阶段错误。
本节只验证编译和代码持有。

| 样本 | CS 字节 | VS 字节 | FS 字节 |
|---|---:|---:|---:|
| vec_add | 512 | — | — |
| tri_render | — | 224 | 336 |
| tex_blend | — | 320 | 640 |
| compositor | — | 464 | 1328 |

CS 使用 64×1×1 工作组，选 SIMD16。VS 使用 SIMD8，FS 选择 SIMD16，字节数包含
所有已编译变体。只读接口见 [Offline.h](XeMTLDriver/Offline.h)。脚本对每段代码复算
SHA-256 并打印。目标 PCI ID 为 7D55，渲染路径另核对 Mesa 平台 MTL_H。
离线设备信息无法实测 GMD ID。库、函数、计算和渲染管线在 DSC 父类之后各增加
8、sizeof(nm_air_module_t)、24、40 字节，验证器分别核对父类和子类大小。

[11 组主机测试](tests/core.cpp) 与双 Kext 使用同一份 C++17 源码，调用方负责串行化。

- [PPGTT](XeGraphics/core/PPGTT.cpp) 使用 32 页离线池和四级 9 位索引。
  48 位地址按无符号偏移输入，单次映射 4 KiB 或对齐的 64 KiB。PAT 索引 3
  取位 4、3，连同 RW/P 为 0x1b。64 KiB 在 16 个叶项上同时置 PS64 位 8，
  只允许整组解绑。回收空分支并保留根。编码交叉依据为
  [Linux Xe PAT 表](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/xe/xe_pat.c)
  和本仓 7D55 页表编码，未直接核对 BSpec 45101 原文。未分配硬件页或刷新 TLB。
- [UserClient](XeGraphics/core/Clients.cpp) 按[实证同步表](../docs/native-bringup/stage1-desktop-air-and-ioaccel.md)
  路由。默认构建的三个 0x850 槽对开放请求返回 NotReady，其他请求返回 Unsupported。
  主机 Session 使用归一化参数模拟 5 → 6 → 8，资源表按需扩展至 4096 项，独立引导测试队列保留 8 个在途命令。
  逻辑删除阻止新提交，在途引用保留至 FIFO fence 完成。关闭取消未完成命令并清空资源。
  未推定私有请求结构、异步消息和 trap 的 ABI。
- [DisplayPipe](XeFramebuffer/core/Display.cpp) 使用本机 EDO142 的 startup-timing，
  水平 2880/3036/3068/3250，垂直 1920/1944/1950/2048，像素时钟 798718757 Hz，
  标称 120 Hz，周期约 8333346 ns。只接受 10 bpc RGB10A2 Tile4。
  四槽 FIFO 满时拒绝入队，每次 VBL 最多完成一帧。每个目标错过只计一次 vbl_miss，
  目标到期时尚未就绪另计 late_prod。计数属于离线模型，未接入系统统计。

## 内核证据

`abi/25G342/verify.py` 读取 KDK 的 x86_64 Mach-O。用 nm 定位 gMetaClass、
superClass 和虚表，按 otool 外部重定位或本地指针解析继承关系。下表地址指向
MetaClass 构造函数调用 OSMetaClass C2 前的 movl 指令。x86_64 的 ecx 传入
classSize，前三个参数分别为 this、类名和父类元对象。IOAccelerator、IOAccelResource2、IOAccelSubmitter2 取 C2，其余取 C1。

| 类 | movl 地址 | classSize |
|---|---|---|
| IOAccelerator | 0x24c3f | 0x88 |
| IOAccelEventMachine2 | 0x11eb9 | 0xf0 |
| IOAccelEventMachineFast2 | 0x2ff2d | 0xd30 |
| IOAccelTask | 0x38c51 | 0x258 |
| IOGraphicsAccelerator2 | 0x3a283 | 0xdd8 |
| IOFramebuffer | 0xbe55 | 0x1d0 |
| AppleGraphicsDeviceControl | 0xe0f | 0x110 |
| IntelAccelerator | 0x1f543 | 0x3740 |
| AppleIntelFramebuffer | 0x211ce | 0x9338 |
| IntelFBClientControl | 0xa59fe | 0x110 |

## 伴生类与分派

以下地址均为 IOAcceleratorFamily2 的 x86_64 未滑移地址。表内槽偏移相对虚表地址点
（表首 + 16），单位为字节。资源和显示管线只核验参考类，不派生实现。

| 类 | 父类 | movl 地址 | classSize | 核心槽 |
|---|---|---|---|---|
| IOAccelDevice2 | IOUserClient | 0xca35 | 0x188 | 0x850 externalMethod |
| IOAccelSharedUserClient2 | IOUserClient | 0x2aea1 | 0x168 | 0x850 externalMethod |
| IOAccelSubmitter2 | IOUserClient | 0x183a7 | 0x568 | 队列直接父类 |
| IOAccelCommandQueue | IOAccelSubmitter2 | 0x44377 | 0x6a8 | 0x850 externalMethod |
| IOAccelResource2 | OSObject | 0x2108f | 0x180 | 0x1b0 pageon、0x1c0 pageoff |
| IOAccelDisplayPipe | IOService | 0x491a3 | 0x318 | 0x980 framebuffer_did_power_on、0x988 framebuffer_terminated |

Family2 的 newUserClient（0x3deae）在 0x3e154 取相对跳转表 0x3e6bc。
校验器读取表项并检查分支入口的接收者与间接调用指令。

| Type | 分支入口 | callq 地址 | 槽 | Intel 工厂地址 | 离线工厂产物 |
|---|---|---|---|---|---|
| 5 | 0x3e224 | 0x3e22a | 0xa18 | 0x24842 | XeAccelDevice |
| 6 | 0x3e357 | 0x3e35d | 0xa10 | 0x2482a | XeAccelSharedUserClient |
| 8 | 0x3e2fe | 0x3e304 | 0xae0 | 0x2497a | XeAccelCommandQueue |

队列另有 7 个本地实现无法导入。隔离构建按 Family2 的 0x4785a、
0x47868、0x47876 读取任务、GPU 任务和 PID，验证器核对三条读取指令。
默认构建拒绝提交。隔离构建要求服务仍活动且两种任务均存在。

## 20 个目标槽

前两项是 Family2 未导出的本地函数，接着 17 项为其纯虚槽，最后一项为 AGDC
纯虚槽。实现地址取 AppleIntelICLGraphics，最后一项取 AppleIntelICLLPGraphicsFramebuffer。
[slots.py](abi/25G342/slots.py) 保存逐槽地址和完整 Itanium 参数编码。

| 槽 | 实现地址 | 方法及参数 | 反汇编证据 | 离线行为 |
|---|---|---|---|---|
| 0x860 | 0x29cde | tmpTotalVRAM() | Family2 0x434aa，movl 到 EAX | 0 |
| 0x868 | 0x24658 | totalTextureMemory() | Family2 0x434b6，movq 到 RAX，Intel 用 64 位运算 | 0 |
| 0x878 | 0x23376 | getStampMemory(unsigned int*) | 写零后尾调 getMemoryDescriptor | 平台 stamp 描述符 |
| 0x888 | 0x247e2 | newEventMachine() | IGAccelEventMachine 元类 alloc | XeEventMachine |
| 0x998 | 0x28a1e | createUserGPUTask() | RAX 取已有任务或尾调 IGAccelTask::withOptions | XeTask |
| 0x9b0 | 0x233bc | populateAccelConfig(IOAccelConfig*) | 写配置，Family2 0x3ace4 不消费返回值 | 无操作 |
| 0x9c0 | 0x24678 | configureDevice(IOPCIDevice*) | 0x24699 setne AL，Family2 0x3aa2e testb | 核对 CT 交换与使能确认 |
| 0x9c8 | 0x246d8 | teardownDevice(IOPCIDevice*) | 直接返回，无结果写入 | 停机、释放 BAR0 |
| 0x9d0 | 0x28a14 | createKernelGPUTask() | 尾调 IGAccelTask::withOptions，Family2 0x3bd33 存 RAX | XeTask |
| 0xa00 | 0x247fa | newDisplayMachine() | IGAccelDisplayMachine 元类 alloc | XeDisplayMachine |
| 0xa20 | 0x2485a | newGLContext() | IGAccelGLContext 元类 alloc | 空 |
| 0xa28 | 0x24872 | newCLContext() | IGAccelCLContext 元类 alloc | 空 |
| 0xa30 | 0x2488a | newSurface() | IGAccelSurface 元类 alloc | 空 |
| 0xa38 | 0x248a2 | new2DContext() | IGAccel2DContext 元类 alloc | 空 |
| 0xa40 | 0x248ba | newVideoContext() | xor EAX，Family2 0x3ea4a 尾调 | 零 |
| 0xa60 | 0x24912 | newSysMemory() | IGAccelSysMemory 元类 alloc | 空 |
| 0xa68 | 0x24972 | newVidMemory() | xor EAX，Family2 0x3e8f9 testq RAX | 空 |
| 0xa70 | 0x2492a | newResource() | IGAccelResource 元类 alloc | 仅隔离模式分配 XeAccelResource |
| 0xa88 | 0x2495a | newMemoryMap() | IGAccelMemoryMap 元类 alloc | 空 |
| 0x850 | 0xa71f8 | vendor_doDeviceAttribute(unsigned int, unsigned long*, unsigned long, unsigned long*, unsigned long*, IOExternalMethodArguments*) | 0xa728d 调 doAttribute，0xa5cf8 等使用 32 位 IOKit 错误码 | 查询 1 和 0x980 |

**证据边界**。这些非模板成员的修饰名不含返回类型。反汇编能确认寄存器宽度、
对象分配路径、错误码和调用方使用方式，无法唯一确定原始 typedef、整数符号性、
指针静态类型或仅返回零的方法原型。代码中的 void * 等只表达本地 x86_64 桩的
返回约定。私有方法按本机 KDK 的调用点和寄存器约定核对。精确源码返回类型仍待带类型信息的证据。

## 产物门禁

私有基类只提供不透明存储。脚本保留 SDK 覆盖项，将具名成员适配器放入上述指定槽，
以 KDK 重定位补齐继承项。禁止直接链接 clang 中间结果。最终对十三个类逐项检查
元类 alloc 槽、分配字节数、父构造调用、实例表全部 2868 槽与尾零。两个
MH_KEXT_BUNDLE 都必须没有 pure virtual 引用。nm -ju 逐项对照 kernel、
IOGraphicsFamily、IOAcceleratorFamily2、AppleGraphicsDeviceControl 的 nm -gjU。双 Kext 另校验 IOPCIFamily 2.9 导出。

只匹配 8086:7D55。XeGraphics 声明 MetalPluginName 为 XeMTLDriver，
MetalPluginClassName 为 XeMTLDevice，未发布 GVA。两模块有独立的 kmod 入口，默认构建拒绝硬件启动。
离线未执行内核对象构造、启动集合链接、KPI 策略验证、硬件访问或显示测试。

## Metal 离线验证

本地 ad hoc 签名后用 NSBundle 加载。从 25G342 DSC 读取真实类链及实例大小。
XeMTLDevice 核验八个覆盖方法。其余八类按运行时协议递归核对全部必需实例方法编码，
包含继承协议。基类接口中的协议用于编译期声明，运行时检查以 Xe 子类为准。

| XeMTL 后缀 | DSC 直接父类 | 父类字节 |
|---|---|---|
| Device | MTLIOAccelDevice | 54424 |
| CommandQueue | MTLIOAccelCommandQueue | 712 |
| CommandBuffer | MTLIOAccelCommandBuffer | 768 |
| Buffer | MTLIOAccelBuffer | 376 |
| Texture | MTLIOAccelTexture | 536 |
| Library | _MTLLibrary | 64 |
| Function | _MTLFunction | 208 |
| ComputePipelineState | _MTLComputePipelineState | 128 |
| RenderPipelineState | _MTLRenderPipelineState | 328 |

本机复现过空端口导致初始化提前失败，ARC 释放半初始化对象时在 _MTLDevice dealloc
的 dispatch_release 崩溃。现在工厂先拒绝空端口和死端口，离线设备类禁止分配。
验证器检查参数错误退出 64、系统 build 不符退出 65。此处方法编码通过只代表 ABI 检查通过。
