<!-- SPDX-License-Identifier: MIT -->
# XeTier3 冷启审计 · MateBook 14 2024 · 7D55 · Tahoe 25G342

## Boot #13 · `02_mi` 在首次 DMA 绑定时 panic

**实机交接证据**来自 `F22E84B0-46C8-4D0C-8B87-6B6A08C4DBFE/m1_probe` 和
`Kernel-2026-12-29-055233.panic`，基线 `b1f5fff2`，XeGraphics UUID
`2AD9A138-BECF-3682-B995-4E895D2AA244`。本轮未访问实验卷或重新采集 panic。
`01_handshake.out` 为 0.679 ms，`opened=3 queried=2 name=XeGraphics kr=0x0`。
`xe_m1_live_probe`（PID 473）已通过列表创建，进入 `processSegment → IOAccelSegmentResourceList::prepare`
和 Xe 资源准备。`setMemoryDescriptor → prepare → walkAll → genIOVMSegments` 触发
`IOGMD: not wired for the IODMACommand @IOMemoryDescriptor.cpp:3537`。尚未证明 MI 已提交给 GuC。

### 25G342 x86_64 接线与所有权

- KDK `IOAccelResource2::prepare` 在 `0x26f8d` 取 `resource+0x40` 的映射，`0x26ffd` 调用
  `+0x138` 的 `IOAccelMemoryMap::prepare`（`0x52754`）。首次提交走 `0x57a32`，
  `0x57a4c` 对 `map+0x18` 调用 `+0x148`，即 SysMemory 继承的 `IOAccelMemory::prepare`
  （`0x258e`）。它经 `+0x1b0` 进入 `IOAccelSysMemory::wire`（`0x54edc`），
  `0x55066` 调用描述符 `+0x1f0`。随后 `0x57a59 → 0x527d0 → 0x527fc` 才回调 Xe 提交 PTE。
  Xe 必须提前发布页表，首次 DMA 绑定发生在这次 Family2 接线之前。
- XNU 的 `IOGeneralMemoryDescriptor::prepare` 在 `0xffffff80009f6f3e` 调用 `wireVirtual`，
  成功后递增 `+0x88`。`complete` 在 `0xffffff80009f7162` 递减，普通路径在最后一次才解除接线。
  `dmaCommandOperation` 在 `0xffffff80009f6877` 发现计数为零就跳到 `0xffffff80009f6a64`，
  行号 `0xdd1`，panic 返回地址正是函数 `+0x86e`。`IODMACommand::setMemoryDescriptor`
  在 `0xffffff80009ec149` 持有描述符，`0xffffff80009ec187` 自动准备 DMA 命令。
  `clearMemoryDescriptor`（`0xffffff80009ec1e0`）完成命令并释放引用，空绑定可安全清理。
- Xe 在 `device.gate` 内核对归属并保留客户端、源描述符和相关 IOSurface，在锁外执行
  `prepare(kIODirectionInOut)` 和 DMA 自动准备，重新加锁后复查归属再发布。密封 ISA 或状态页
  仅在源已接线时 `readBytes`，短读也配对完成。验证通过的私有副本独立接线、绑定并随 GPU 引用退休。
  内核 DMAStorage（含 GuC、LRC、CT、戳页和启动扫描面）和动态 DPT 使用相同规则。
  动态扫描面在显示事务取得帧缓冲锁前绑定，自持至最后一个邮箱或 DPT 引用释放。
- 绑定失败先 clear，成功绑定在释放时临时持有描述符，再 clear、complete、release。
  prepare 失败不调用 complete。分段失败和父类拒绝会撤销映射，已提交的映射等 IRQ 退休或
  GuC 确认撤销。撤销丢失确认时保留客户端与页表，等确认 GT 复位后重试。若始终无法确认 DMA 停止，
  保持隔离，禁止释放仍可能被硬件访问的页。

### Boot #14 离线候选

| 隔离产物 | x86_64 UUID |
| --- | --- |
| XeGraphics | `03EBEA3B-2C33-31C3-8663-1DBA7FF771B9` |
| XeFramebuffer | `DD98D4C9-295B-3EEF-B769-90D42889026B` |
| XeMTLDriver | `039553C6-6AFC-3245-944D-960C34986313` |
| xe_m1_live_probe | `B2D00595-4FFB-3593-A949-22A1124481E8` |

主机替身验证未接线读写保护、短读、绑定失败、第二页失败、嵌套准备、父类拒绝、密封副本、
在途关闭和丢失撤销确认。M1 以模拟 GuC 和真实 Mach 端口覆盖时间戳、复制、计算、渲染。
`processSegmentKernelCommands` 的时间戳走 `dispatch`，批命令走 `dispatchBatch`，均经 `publish`
注册上下文并提交。环先写 lane token，再写通道 0 事件戳并触发 `MI_USER_INTERRUPT`。
`serviceIRQ` 核对两种戳，时间戳任务还要有有效寄存器回写。退出设备锁后才 `signalStamp`。
`xeNativeWait` 依次检查 scheduled、completed 两条通知及错误字段。

本轮未加载候选。隔离启动仍须按 `handshake → mi → copy → compute → render` 逐级验证，
检查用户 PTE 提交、GuC 注册和门铃、对应 RCS0/BCS0/CCS0/RCS0 的退休计数、通知和结果数据。
超时、异常计数增长或数据不符即停止。`XeMTLDevice +allocWithZone:` 保持返回 `nil`。

## Boot #12 · M1 在 `step=wait` 立即失败

**实机交接证据**来自会话 `3BBC8DE2-C6E8-423D-AE30-A97F19301BF2/m1_probe`，
基线 `e0c96492`，XeGraphics UUID `6B2B5004-AD85-3D0E-BDC3-FC2F58303B63`。
本轮未访问实验卷。`01_handshake.out` 为 0.683 ms、`opened=3 queried=2`、`XeGraphics`、`kr=0`。
`02_mi.dmesg.txt` 与 `90_log.txt` 显示 5/6/8、设备查询、绑定、104 B initialize、allocMemory、
两次 shmem、通知注册和提交均成功。8/1 耗时 25 µs，提交计数增 1，纹理分配增 4096 B。
`02_mi.out` 在 0.679 ms 报 `kr=0xe00002ca step=wait va=0xfe4000 id=1 reply_len=0`。
未见 user prepare、用户 PTE commit 或 segment，`scheduled` 和 `rcs0_irq` 增量均为 0，
无 panic 或崩溃。原探针未记录通知内容，无法从该日志反推出唯一的 `arg6`。

### 已确认的分派缺口

25G342 Family2 `0x4612d` 调用队列 `+0xa30` 三参数 `parseSegmentList`。旧 Xe 继承了
`0x45e7a`，它把 shmem 写入 shared `+0x108`，再跳到 `+0x9f0`。后者 `0x45e72` 恒返回空。
即使两页和资源都有效，`0x46136 → 0x463cb → 0x463e6` 也会把 **9** 写入 queue `+0x610`，
跳过 prepare 和 `+0xa00`。这条分支可完整解释现象，9 是静态推导和离线复现值。
`0x453ef` 仍发送 scheduled，随后 `0x45405` 把队列错误复制到 fence `+0xc0`。8/1 可以返回成功。

ICL `0x2ab80 → 0x65aaa` 实现了 `+0xa30`，调用列表 `+0x130` 并释放初始化失败的对象。
Xe 现在在该槽创建 Family2 自有的 `0x58` B 列表（`0x3389b`），用原 shared、header 和第二页
调用 `0x33a68`。成功由队列 `0x461a0` 释放，失败就地释放。保留 `+0x9f0` 和 `+0xa00` 的职责。
`0x33b74 → 0x29de0 → 0x3e84` 用 shared `+0x20` 命名空间按 ID 直接索引，
与 `0x21297/0x21335` 的 RO `+0x100` 一致。reply `+0x30` 是 `0x2c380/0x2c387` 写入的全局身份。

### 失败位置与下一次判读

以下值为 `queue+0x610` 的十六进制值，先看首条失败通知的 `arg6`，再结合首次内核日志。

| 值 | 25G342 分支 |
| --- | --- |
| `0x4` / `0x6` | `0x44fd3/0x4512e` 加速器未就绪或队列已标记，`0x452b6` 优先级权限检查失败且策略为 3。`0x454ac` 可直接发两条错误通知。 |
| `0x8` | `0x45312/0x45346 → 0x45495` 新建或初始化 fence 失败（`0x3eb5e/0x1d856`），`0x47454` 取页指针失败，或 `0x46351` 临时列表分配或页访问失败。 |
| `0x9` | `0x4743b` shmem 查找失败、第二页已占用或长度符号位异常，`0x46276` 再查失败或递归深度超过 2，`0x463cb` 列表为空。 |
| `0xa` | `0x47237/0x4724c/0x472ec` 块类型、长度或对齐错误，`0x4736b` peer 锁失败，`0x46023..0x4610d` 列表头、组大小乘法或命令范围无效。 |
| `0xe00002bd` | `0x45c88` 或合并路径 `0x45e65` 准备失败。`0x33c26/0x33c50` 遍历非空指针并调资源 `+0x170`，中途失败逆序 complete。 |
| `0xe00002d8` | Xe 的 `+0xa00` 拒绝提交（`kIOReturnNotReady`）。检查 `segment enter` 的 count、canSubmit、depth、ownerTask、shared 和后续 submitted。 |

M1 的 `block=0` 经 `0x47165/0x472dd/0x47316`，`0x20714` 设置第二页起点 0 和整页长度。
`0x45fe2` 读取段数 1，`0x45ffd` 跳过 16 B 块头。24 B 列表头后跟一组 88 B，命令区间为 `[0,16)`。
`list+0xc/+0x10` 为 8 槽容量和指针数组，只有第一项非空。普通 type 0 由 `0x21216` 写入 `r+0x14`，
`0x2392b` 跳过帧缓冲分配。下表的普通 map 契约保持不变。`resolve failed` 区分映射、所选内存、
所有者、描述符、长度和 VA。`resource prepare` 与 `shared prepare` 区分所有者、映射和父类失败。
`0x4785a/0x47868` 读取 queue `+0x570/+0x5b0`，另核对 `+0x5b8`。`0x301b8` 读取通道 0 戳，
仅接受提交后才递增并写 `+0x5c8`。普通 MI 不授权翻页，stage 仍要求非零 root 和 token。

`0x1d4ba` 传递引用 0/1/2，XNU `0xffffff8000a2522c..5257` 处理端口和 64 位标志，
`0xffffff8000a1de20` 保留函数与 refcon 在 1/2。`0x1ee9a` 和 `0x1d8fa` 都发结果 0 和七个 64 位参数。
`_sendAsyncResult64`（`0xffffff8000a1f1f0`）的 64 位分支 `+0x134` 产生用户消息 ID 53、
长度 160 B（解码也接受去掉尾部填充的 156 B）。偏移 24 为通知头，size=60、type=150，偏移 48 为
`reference[2]=0x58454d31`，96 为 32 位 result，100 起为 cookie、0、两个时间值各自的全值和高半部、错误。
`wait_idx=0/1` 分别期待 `0x584501/0x584502`。接收失败时当前项清零，避免沿用上一条通知。
新探针在 compute/render 要求同包 `xeNativeLastTraceV2`，保留 v1 运行接口。

**离线候选**的隔离 XeGraphics UUID 为 `2AD9A138-BECF-3682-B995-4E895D2AA244`，
XeFramebuffer `DD98D4C9-295B-3EEF-B769-90D42889026B`，XeMTLDriver `039553C6-6AFC-3245-944D-960C34986313`，
探针 `B2D00595-4FFB-3593-A949-22A1124481E8`。两个配置均通过 2868 槽比对、17 项摘要和 4 件签名，
隔离版仅完成导入预检。`tests/m1.cpp` 用本机 Mach 端口和模拟队列复现空列表、失败释放、通知错误及正常退休。
尚未加载此版本。下次隔离启动须核对上述身份、两条通知、`scheduled=+1 rcs0_irq=+1` 和异常计数无增长，
失败即停止。普通应用及 WindowServer 的设备分配门禁继续关闭。

## Boot #10 候选 · Phase M1 原生用户队列

状态为离线通过，待隔离卷实机签收。Boot #9 交接基线为 `34f2dde9`，会话
`C4AFBDC6-72E1-4BC2-ABE2-250A0680E204`。该次桌面、双 GT GuC 和显示退休成功，
尚未证明用户 GPU 上下文可执行。M1 保持 `XeMTLDevice +allocWithZone:` 返回 `nil`。
只有显式调用 `xeNativeAccel()` 的探针使用这条编译和提交路径。它只打开 `XeGraphics`，
不会调用旧 `XePrototype` 的 IntelXe 或 DRM 接口。bundle 仍保留已有的独立原型入口。

### 25G342 x86_64 KDK 逐址核查

以下为 `nm`、`ipsw` 和 `llvm-objdump` 对本机 KDK 的静态证据。地址均为十六进制，
内核用未滑动虚址，驱动用各自 Mach-O 内地址。Family2 UUID 为
`6C4A16B1-66DC-3A8B-9F0B-D3E027B16EB1`，AppleIntelICLGraphics 为
`AF499EF4-E2D8-346C-B5B0-C77CDC2E9140`。`abi/25G342/verify.py` 对关键操作数做字节校验。
未使用的保留位均置零，未据此推断其他系统版本或任意资源类型的兼容性。

| 入口 | KDK 地址及 M1 采用的布局 |
| --- | --- |
| Device 5 | `6fbb0` 分派。`d080` get_config、`d1a4..d1cf` get_name 各返回 64 B。后者取 accelerator `+c88` 并限长，核对 `XeGraphics` 含末尾 NUL。仅开放这两个 selector。 |
| Shared 6/0 | `2da22 → 2d871/2d8a4 → 2b806`。`2b81d` 输入至少 `0x68`，`2b837..844` 输出至少 `0x58 + accelerator[+ce8]`。M1 无私有尾部，严格检查返回长度。`2b84d..859` 要求 `+20` 字节为 1 或 6，取 1。`+00` type 0，经 `2b867/2ba94` 和 `2c45c` 跳表至 `2bd52`。`+04` options 受 `2bb7f` 掩码限制。`+24` flags 中 `0x800` 关联 `+60` parent，`0x2000` 改变分配分支，`+26` bit 0 另有处理。均不启用。 |
| 分配 | `2be87..2bee2 → 21d60`。`+28` client 地址置零，普通分配使用 `0x10063`。`+30/+38` 为显式 VA/跨度，`+40/+48` 依资源变体解释，M1 置零。`+50/+58` 逻辑与分配大小相同，按 4 KiB 对齐。`21f50` 保存系统内存至 resource `+80`，`21fb7..21fd2` 取 sys `+d0` 描述符映射至客户任务。`2206e/22075` 保存长度，`220df..221fe` 返回 CPU 地址。 |
| 返回数据 | `2c269 → 2dc12` 写 `+00` 用户 GPUVA，`+08` 为 CPU 映射。`2c312` 写 `+50` 可用跨度。`2c316..324 → 23baa → 29300` 写 `+10/+18` 客户共享 RO/RW，`2933c` 确认 RO 顺序。`21297..21335` 将命名空间 ID 写入 RO `+100`，`23bbc` 读同一位置。`+28` 已驻留大小，`+30` 全局身份，`+38/+40` 系统/视频内存大小，`+48` 保护信息。删除只允许用任务资源 ID，见 `2c470/2c4f0`。 |
| 普通 map | `2c0a7/2c0c2` 调用 initialize/allocMemory。`2c0f6..115 → 26b52` 显式映射，`26b84/26b90` 先查 `+88` 再查 `+80`，`26bba/26bc9` 写 `+40` map 和 `+70` 所选内存。`52252` 写 map `+18`，`52666` 赋 VA。`26f8d..270a3` prepare 再取 map 和 memory。M1 交叉核对 map、所选 XeSysMemory、普通 type 0 的 `+80`、sys `+d0` 和 resource `+c8` 长度。缺 map 拒绝。内部 `0x40` 帧缓冲使用另一条已核对路径，不能把 `+88` 当描述符。ICL initialize 对照 `65ed6`。 |
| Shared 6/7、6/8 | `2cde2/2ce4d → 2a23e`，`2a2c2/2a2d3/2a2de` 分别写 64 位 CPU 地址、32 位长度、32 位 ID。分配两个 4096 B 对象。`2cea2` 销毁，先关队列，再逆序释放 shmem、资源及连接。 |
| Queue 8/0 | `IOConnectAddClient(queue,shared)` 在 `44b66` 核对任务与 accelerator，`44cc4..44cf2` 从 shared client `+100` 取得 `IOAccelShared2`，写 queue `+5b8` 和 GPU task `+5b0`。`44190 → 44d84/44e2b` 绑定通知对象 `+580`，`1d4ba..1d4ed` 保存三个引用。`44fa7..fbf` 要求通知和共享对象都存在。 |
| Queue 8/1 | `441aa/44210/44292 → 44eac`。`XeSubmitArgs` 共 32 B，`+04` count=1。`451a5..451bb` 取 24 B item，`+08/+0c` 为命令和段表 shmem ID，`+10/+18` 为调度和完成 cookie。`46fb1/46fc3` 按当前 shared 查找。`47165/472dd/4738c → 45e9a` 取单块形式。第二页 `+08` count=1、`+0c` block=0、`+10` 为列表。`45fe2/45ffd/460c9..4610d` 用列表 `+08/+0c` 表示首页内起止偏移，`+10/+14` 是资源数、组数。`4614d..4616b` 形成 `[a,b)`。 |
| 资源组及调用 | `33a68/33aae/33acc` 中每组占 `0x58` B，ID 从组首开始，`33b44` 从 `+56` 读取最多 6 个。`33b74` 按任务查 ID，`33bc2` 补空至 8 槽。内核 list `+0c` 是组数乘 8 的容量，`+10` 指向指针数组。跳过空位，拒绝越界、重复和异主资源。`33bee/33c26` 校验并准备，`45c34/45c4e/45c62` 依次 prepare、调用虚槽 `a00`、complete，`45c88` 错误落 queue `+610`。ICL `2acc8/2b080/2b0cd` 同样用 queue `+5c8`。 |

Family2 在 `2b9dd/44eed` 等处已进入 accelerator 临界区。锁序为 Family2 在外，
`device.gate` 在内。普通资源先核对映射并固定 DMA，离开 gate 后调用父类 prepare。
complete 在 gate 内减深度，离开后调用父类。IRQ 只在 gate 内采样，`Pending` 保留事件机，
释放 gate 后才调用 `signalStamp`。这消除了上述反向取锁路径，实机并发和退出仍须观测。

`Fast2` 的 `301b8/300ac/3123c/3015a` 分别取当前戳、递增、写入队列事件并记录提交。
`45394` 取 queue `+5c8`，`453ef` 先发调度通知。`45426/4544b/45469` 合并并复制事件至
BlockFence `+68` 后加 fence。`4533f/1d88d` 保存完成 cookie，`1d8fa..1d9a5` 返回七个
64 位参数，最后一个为错误。`128be..1292f/12ffa` 对应戳基址、偏移及 signalStamp。
XNU `_sendAsyncResult64` 在 `ffffff8000a1f269` 写消息 ID 53，`...f324/f332/f396/f3b0`
确定 64 位布局、载荷长度、结果和紧随的参数。接收端核对 ID、长度、类型、refcon、
两个 cookie 的次序、返回值和错误位。只收到调度通知时必须超时失败。

### 封印与 7D55 用户上下文

- `scripts/sealed_profiles.py` 固定 vector、triangle 与 4 个反射样本的摘要。构建只接受已审核字节。
  普通数据保持 RW。对 `0xfe1000` 的 ISA、`0xfe3000/0xfe5000` 的反射状态，先复制到
  kernel task 私有 DMA 缓冲区，再核对副本。禁止把可写源页改标为程序页。程序及状态 PTE
  低两位须为 1，数据为 3。`overlaps` 双向拒绝同一地址空间的 DMA 别名。反射样本的
  ISA、状态和已快照的包必须共同匹配同一个样本。用户不能指定物理地址或写 GGTT。
- `GuCBoot` 在 GT0 固定 CT、戳页和独立 ring/LRC，GT1 仅负责电源。`Hardware` 对照
  WOPCM、固件 DMA `c300..c314` 和 `c000` 状态，`MTL::lrc` 对照 `lrc.h`、`xe_m1a.h`
  及 `xe_core.cpp` 的 `4184/4286`。HWSP 位于 ring 之后，寄存器镜像再偏一页。
  DWORD `3/5/7/9/11` 分别为 `0x90009`、head、tail、base、`(ringBytes-4096)|1`，
  PDP0 `0x31/0x33` 为根地址高位和低位或 `0x1b`。不启用 ASID。descriptor 为 HWSP 或 `0x119`。
- 对照 `xe_core.cpp` 的 `2686..2718/4527..4633`，GuC 类 RCS/BCS/CCS 为 `0/3/4`。
  H2G 依次为 `20004502` 注册、`2000100b` 策略、`20001001` 使能，核对 ID 与 mode ACK。
  发布尾指针后 `20001000` 调度，CT tail 发布后写 `1901f0`。预取停用期间先做 TLB 失效，
  收尾时按引擎使用 PIPE_CONTROL 或 MI_FLUSH_DW。MI 级另读相对寄存器 `3a8`，
  RING_CTX_TIMESTAMP 写至槽内 `+16`，未覆盖哨兵时拒绝退休。戳页 `512+64*i` 为槽 token，
  `+0` 为 Family2 通道 0，最后发 MI_USER_INTERRUPT。M1 同时只允许一个用户挂起事件。
- 对照 `IntelXe.cpp` 的 `4514/4604..4663`，`190030/190048` 使能，`190090/1900a0/190100`
  解掩码。`190018/190070/190060` 读 bank、选位和 identity，IRQ 类为 `0/3/5`，instance 0，
  vector 1。只有对应引擎、槽 token 和 Family2 戳都吻合才计一次用户 IRQ。PM drain 不计入。
  G2H `90001008` 和带或不带类型的 `90006000` 标记故障槽，禁止伪退休。1 秒 watchdog
  请求单槽抢占、disable 和 deregister，确认后 ban。缺 ACK 时隔离并保留 DMA，禁止复用。
  这会损失可用槽，不能据离线结果保证实体 GT 挂死后桌面一定可恢复。

### Boot #10 手动签收与离线结果

隔离版 XeGraphics UUID `96D2E340-0FD6-315B-8E0C-88A5853B6167`，XeFramebuffer UUID
`DD98D4C9-295B-3EEF-B769-90D42889026B`。核对实际加载 UUID 和 bundle 身份后，
在隔离系统普通用户终端逐级运行。每级成功才继续，`--stage=all` 可按相同顺序自动止错。

```sh
./xe_m1_live_probe --stage=handshake
./xe_m1_live_probe --stage=mi
./xe_m1_live_probe --stage=copy
./xe_m1_live_probe --stage=compute
./xe_m1_live_probe --stage=render
```

握手只开关 5/6/8 并读取配置和名称。MI 必须有真实 RCS0 时间戳及中断退休。
BCS0 核对 262144 字节。后两级从 `/Library/GPUBundles/XeMTLDriver.bundle` 编译 AIR，
CCS0 逐项核对 4096 个 float，RCS0 核对 256×256 BGRA8 的 4096 个三角形像素和
61440 个背景像素。每级打印耗时、`XeGraphicsDiag`、`XeCounters` 和 `XeM1Counters` 差分。
前者是槽快照，不能当作跨关闭累加值。握手要求 M1 增量全零，其他每级要求 scheduled 和
对应 IRQ 各增一。Mach 等待总计 2 秒，阶段上限依次为 6、6、6、30、30 秒。出现故障、
超时、错色或缺通知即停止。进程超时保护无法强制中断卡在内核的线程。

本次离线验收使用 `XE_METAL_LIVE=0`。两种 START 均零编译警告、2868/2868 虚槽、
类大小断言、`_kmod_info` 和零纯虚引用通过。BootKC + SystemKC 逐符号解析，
START=0 为 XeGraphics 361+378、XeFramebuffer 308+91，START=1 为 381+388、321+93。
ASan、UBSan、TSan 通过，11 组门禁 leaks 以及单独的 M1 bundle 编译检查均为 0 字节。
Metal Validation 的 abi、offline、gen4 stderr 均为 0 字节。Clang SA 严格入口 35 个单元，
扩展至 native-kext 编译库全部 63 个单元亦为零警告零错误。AST 340 文件零违规。
黑匣子 20/20，仓库快测用锁定哈希的 VirtualSMC 1.3.8 源码通过 339/339，零跳过。
两份 `/tmp/native-kext-usb-stage{,-isolated}` 审查包各 17 项 SHA-256 和四件签名通过，
隔离 AuxKC 仅做导入预检。未创建、安装或引导。

`tests/m1_compile.c` 实际加载构建出的 bundle，逐字节核对重编的指令和状态。
`tests/m1.cpp` 用替身模拟 IOKit 和 Family2，经过真实打包、资源映射、提交、CT 及 IRQ 处理代码，
用软件生成数据效果，并通过本机 Mach 端口回放通知。覆盖可写别名、复制后篡改、坏戳、
错误通知、G2H 故障及四种反射样本。未加载 Kext，未向 GPU 提交。真实 DMA 一致性、
GuC 调度、MSI、Family2 通知、读回和桌面稳定性均待 Boot #10，未做白果对照。

## Boot #8 · ab8cf525 · WindowServer 队首未推进

### 实机事实与推断边界

隔离卷 XeTier3，session `42D6F6C6-81C0-4E0C-B961-BAEF4DDB1553`。
`XeTier3 - Data/Users/Shared/tier3-diag/<session>` 的 t0s、t3s、t15s、t45s 均在。
t3s 的 IRQ 16 到 120，FRMCOUNT 从 0x12b0 到 0x1318，RC6、MC6 均增长。
t45s 两端 step=9、failure=0，XeFBServerOpened=Yes，IOFB index=0，
2880×1920、120 Hz、depth=0、link_bpc=8。启动期有 VBlank 的证据，
不能由 IRQ 120 推出 37.577 秒以后每一帧的投递情况。

- 37.414013 注册管线 VBL，随后 state=0。index 0 资源 prepare 成功。
  37.424611 开始第二次模式切换，销毁资源，setDisplayMode(1,0)，
  37.432157..37.432201 收到 did-change。旧日志每处只打一次，无法数出实际重建次数。
- 37.448221 type=2 被拒绝，37.577262 type=4 成功。37.577460 submit，
  37.577468 perform，未见 done、isTransactionComplete 或 signalTransactionComplete。
  t45s 有一张 22,118,400 字节的纹理，contexts_active、context_submissions、
  flip_pending、tile4_base 均为 0。这是快照，无法据此还原某一笔事务。
- 11:01:08.061 SkyLight 报 transaction 3 timed out。
  `WindowServer-2026-12-28-110219.ips` 记录 watchdog 终止。
  `WindowServer_2026-12-28-110220_MacBook-Pro.userspace_watchdog_timeout.spin`
  记录主线程 40 秒不响应，12/12 样本经过 Family2 +332655、+315855。
  UUID `6C4A16B1-66DC-3A8B-9F0B-D3E027B16EB1` 与本机 KDK 完全相同。

旧实现只认新 GPU token。给定 staged=0，submit 和 perform 都返回
`0xe00002d8`，与该栈及缺失回调吻合。旧版本未记录返回值、staged 或事务内存，
不能确定首笔是清空、颜色更新、内部帧还是外部 IOSurface。XeMTLDevice 为 nil
也不限定 WindowServer 会选哪一种。未取得从 CPU 写像素到面板的实机证据。

### 25G342 x86_64 事务协议

以下均为各 Mach-O 的映像内地址。Family2 的 transactionEnd 从 0x5122e 开始，
0x5136a 调 0x4b162，返回地址 0x5136f。wait_for_queue_slot_gated 从
0x4d1a0 开始，0x4d1c9 睡眠，返回地址 0x4d1cf。根据反汇编简化为以下伪 C。

```c
while (tail_23c - head_238 == 4) sleep(pipe);      // 4d1a0
t->status_58 = submitTransaction(t);             // 4d0e0, 4d115
ring[tail_23c % 4] = {t->barrier_60, t};        // +118, stride 48 hex
sfence(); ++tail_23c; signal(eventSource_c0);
if (current_248 || head_238 == tail_23c) return; // event_interrupt_gated 4c896
if (status == 0xe0014042 && !barrierReady()) { enableEvent(); return; }
current_248 = t;
if (status == 0xe0014042 || status == 0xe00002d8)
    status = performTransaction(t);              // 4ca2a, slot 8a8
if (status == 0xe00002d8) { current_248 = 0; return; } // 4cc8a
if (status != 0) { failAndAdvance(t); return; }  // 4cb4b..4cbbf
++head_238;                                     // 4cbd7
if (isTransactionComplete(t)) completeTransaction(t); // 4cbf3
```

- 0x4b560 transaction_end，0x4b5f2 beginTransaction，0x4b602 解参数，
  0x4b619 prepare，0x4b66e 合入资源事件，0x4b6a3 调 0x4b1aa 入队。Family2 submit 0x4d18c
  保留已有错误，否则返回 0xe0014042 以等待屏障。基类 perform 0x4dda0 返回
  unsupported。submit 直接返回 0 会跳过 perform。perform 返回 NotReady 留在队首，
  即使 VBL 重试，无 token 时结果也不变。普通错误在 t+0x160 记录结果，推进并以通知 8 结束。
- 0x4a6e2 注册 signalVBLInterrupt 并在 0x4a73c 禁用。首次入队在 0x4d106 调 +0x888
  enableTransactionInterrupt（0x4d634），它调 +0x878 enableVBLInterrupt
  （0x4d5c0），引用计数从 0 增至 1 时在 0x4d5f6 设 state=1，置 +0x281。
  0x4d20c 是独立的 enable_vbl_interrupt。0x4d654 和 0x4d5fe 负责反向关闭，
  没有单独的 set_vbl_enable 符号。XeFB 按 cookie 分开 Frame 和 Pipe，
  MSI 确认 Pipe A 新帧后，在锁外依次投递回调。旧 state=0 首次打印不证明一直关闭。
- 0x4a886 的 signalVBLInterrupt 在 0x4a8a7 转调 signalTransactionInterrupt
  0x4ad20（+0x2a4 开启时唤起 +0xd0）。0x4cdfe transaction_interrupt_gated
  在 0x4ce3a 查询完成，另有 accelerator+0xdc8 非零的强制分支，随后回到
  event_interrupt_gated。0x4ccb4 vbl_interrupt_gated 单独处理 VBL 通知。
  0x4d588 signal_event_interrupt 只在 +0x29c 且队列非空时触发 +0xc0，
  单独调用不能退休 current。0x4d326 completeTransaction 发通知 1，将 current 转为 live
  (+0x250)，0x4d43d 和失败路径 0x4cba2 都传 &t->event_a0 到 +0x8e0。
  该回调不证明像素已锁存。Family2 基类 begin/signal（0x4d674/0x4d67a）均为空，
  getStampIndex（0x4e5f0）返回 -1。

### 事务布局与 ICL 对照

0x4ecad 给出对象大小 0x1b8。0x4ada0 初始化，0x4b714 解析。下表列出能从
读写点确认的字段，未给保留区或厂商选项编造名称。

| 位置（十六进制） | 作用与证据 |
| --- | --- |
| t+10/18、20/28/30、38 | 队列链、加速器/管线/客户端、状态块指针 |
| t+40、48、50、54、58 | timestamp、64 位 dirty、32 位 options、ID、提交状态。0x4f0b0，0x4d56a..0x4d587 |
| t+60、a0 | 屏障及完成 IOAccelEvent。0x4adca、0x4ade2、0x4b0da。0x4b659..0x4b66e 合并 resource+38 所指事件数组中由 byte[16] 选出的 0x40 字节项 |
| t+128/130、138、140 | dirty bit 16 的两个参数、事务中断时刻、prepared 位。0x4c104、0x4ce1d、0x4b07d |
| t+150/158、160/164、168/170/178、198、1b0 | 通知对象和引用、执行状态和通知 ID、时序记录、通知类型、跟踪值。0x4d478、0x4ca1a、0x4cc26、0x4b8f9 |
| s=*(t+38)，p=s+i×70 | 固定 i=0,1，每面 j=0,1。没有可直接读取的活动面计数。0x4af8a、0x4b648..0x4b697、0x4f1ce |
| p+10/20/30 + j×8 | IOSurfaceDeviceCache、IOSurface、IOAccelResource2。0x4b89f..0x4b8ad、0x4c5aa、0x4f044 |
| p+40、48、58、68、78 | plane gamma、源/目标/脏矩形（各四个 float）、plane options。0x4f05c..0x4f0e3 |
| s+0/8、f0、108/138、150、158/160 | 前后 gamma、scaler、颜色矩阵与参数、旋转、前后 CSC 表。0x4f0e4..0x4f1cd、0x4bf4a |

dirty 低两位分别更新两个面。输入 args+0x18+i×0x40 的类型 0 在 0x4bac2 清资源，
1 在 0x4b84d 查 IOSurface 及设备缓存，2 在 0x4ba4d 查另一资源对象。
未标脏的面在 0x4b999 继承当前状态。0x4ae20 内部 flip 设置 dirty=3、
resource 和原尺寸矩形。dirty bits 2/3 更新面 gamma，4 更新 scaler，5/6 更新前后 gamma，8 为时间戳，9/10 为 CSC。没有证据能把某个 options 位直接解释为全屏 blank
或把清资源等同于关闭 eDP。0x4f5ec 复制 16+16×count 字节的 gamma 数据。

AppleIntelICLGraphics 的 IGAccelDisplayPipe 无独立 start 符号。0x76ae6 init
先调用基类。0x77096 initFramebufferResource 读取显示模式、像素与 aperture，
0x76e7a 初始化资源，0x77406 destroy。0x789e6 submit 经基类表 +0x8c8
（含 16 字节表头）转给 +0x8b8。0x78a52 perform 在 0x78b0b 调 0x783da
DecodeTransaction，再处理 gamma（0x79050）、PQ（0x791fa）和 FB 回调。
0x78fe6..0x79015 对 NotReady 保存重试状态。0x792a0 isTransactionComplete
调 FB +0x6b8 并比较输出是否为 -1。0x78988 signalTransactionComplete
经事件机 +0x1e8 和 0x266f2 更新 Intel 显示 stamp。Xe 未签发该厂商 stamp。

### 服务发现、2D 与颜色

- Machine::start 0xdc52，found_framebuffer 0xdffa，在 0xe04f 调 createDisplayPipe
  0x3f254，保存在 machine+0x88+8×index。0x3f26b/0x3f290 为工厂与 init。
  Family2 管线没有独立 start 实现。0x49358 init 在 0x49532..0x495da 写入
  IOCFPlugInTypes、IOAccelTypes、IOAccelIndex、IOAccelRevision。四项在 t45s 均存在。
  setPipeIndex 0x50930 用 0x509dd → 0xdfea 取管线。未发现需要额外
  registerService 的证据。三次 CoreDisplay 查找失败的具体上层原因仍未确定。
- newUserClient 0x3deae，跳表 0x3e6bc。0 为 Surface，1/3/7 走 newContext，
  2 在 0x3e29e 调 +0xa38 new2DContext（ICL 0x248a2），0x3e2be 初始化
  IOAccelContext2。4 为 DisplayPipeUserClient2，5/6/8 为 Device2/Shared/Queue，
  9 为 GLDrawable，0x20/21 为 SurfaceMTL/MemoryInfo。系统 IOAccelerator2D.plugin
  的 x86_64 代码 0x86b/0x870 调 IOServiceOpen(type=2)，ACCF0000 与 IOFB 匹配。
  插件错误与此一致，日志的 private 对象无法反证或唯一归因。没有 2D 命令实现，继续拒绝。
- IOGraphicsFamily 0x206ba 对 rgsc/ggsc/bgsc 读连接参数，0x20919 返回范围
  0..0x10000，0x184fd..0x18517 初始化为 1.0。ICLLP FB 的 0x36f9e、
  0x3720a、0x372a3 属于 setAttributeForConnection。另一路 extGetAttribute
  0x1dd4b..0x1dd72、0x1dfb1..0x1dfe4 对 gslb/gslg/gslr 查 IOFB*GammaScale
  OSNumber，缺失返回 0xe00002ce。XeFB 只在缺失时发布 16.16 单位值，保留系统写入。
  未证实该查询触发 watchdog。

### Boot #9 候选范围

V4 双端必须配套。Family2 管四槽，Xe 只在 perform 接受当前一笔。无换面或清资源
在新 Pipe A VBlank 退休，不写扫描面、不伪造 GPU token。内部 index 0 的原生全屏
BGRA8 可直接扫描同一份固定 DMA 页。在原有 GGTT 预留尾部追加一个 64 KiB 对齐的
线性别名（+0x2610000..+0x3b28000，右端不含，5400 页），沿用先验整段检查、
46 位限制和停机交还。保留三套 Tile4 DPT。切换时必须看到 SURFLIVE 命中，
重复线性帧也等下一帧。没有核验的外部 CPU IOSurface、叠加面、第二资源或缩放
请求不允许当作内部页面，返回终止错误。无换面颜色事务只验证排队和退休，
未实现新的厂商 gamma/PQ、物理消隐或软件合成器。

done 先在锁内按事务和 token 确认完成，再在锁外通知事件源。已开启 Pipe VBL
时由注册回调发事务中断，未开启或睡眠取消时直接通知事务中断。取消需要先确认交还。
黑匣子观察 pipe submit / performTransaction / done / isTransactionComplete /
signalTransactionComplete、pipe VBL enabled / deliver 和拒绝码。display_queued、
display_retired、linear_retired 随快照发布，附加发布仅在第 1、16 笔无 fence 退休，
非逐帧实时遥测。Boot #9 须同时验收实际 Setup Assistant 或桌面像素、持续刷新、
无超时和无 watchdog。还需实测扩大后的 GGTT 候选区、实际 plane 来源与睡醒。

### 离线验收与隔离审查包

- START=0/1 构建均零警告，各 2868/2868 个虚槽通过，_kmod_info 存在，无纯虚引用。
  XeFramebuffer 0x3b0、XeAccelCommandQueue 0x6a8、XeDisplayPipe 0x3d8 不变。
- BootKC + SystemKC 导入全部解析。START=0 的 XeGraphics 为 361+378，
  XeFramebuffer 为 308+91。START=1 分别为 381+388、321+93。
- 主机回放模拟 Family2 队列及 IOFB/寄存器，调用实际 XeDisplayPipe、解码和退休代码。
  4 轮各 4 笔先排满再处理，16 笔均等下一帧，含 4 笔线性帧。另测有 fence 的
  Tile4、错误资源、延迟锁存、取消与恢复。模拟器无法证明真实 MSI 或真实用户态内容。
  ASan、UBSan、TSan 通过，10 组 leaks 均 0 字节。Metal Validation 的 abi、
  offline、gen4 三份 stderr 均 0 字节。Clang SA 35 个单元零警告零跳过，
  AST 133 个文件零违规。黑匣子测试 20/20。
- 仓库快测首次因缺 VirtualSMC 源码跳过 4 项。按依赖锁核验 1.3.8 源码归档的
  SHA-256 后，在临时目录指定 BATTERY_SDK，重跑 339/339，零跳过。
- `/tmp/native-kext-usb-stage` 与 `/tmp/native-kext-usb-stage-isolated`
  各 16 项 SHA-256 及各三件代码签名通过。隔离 AuxKC 只做导入预检，未创建或安装。
  隔离 XeGraphics UUID `C84B4F2E-CD25-3E14-9F37-8A89EBFBD130`，
  XeFramebuffer UUID `DD98D4C9-295B-3EEF-B769-90D42889026B`。

## Boot #7 · e7dea6cf · 首次打开显示服务

照片最后一行是 02:27:27 的 `XeFB: newUserClient type=0`。Boot #3 没有
加速器与显示管线，Boot #6 的首轮采集早于加速器上线。#7 提前上线后，
停滞时间也提前，未留下 t0s。这些现象符合首次打开触发故障，但没有 PC、
寄存器、panic 或等待栈，不能确定是哪条指令停机，也不能据此认定死锁。

### 已证实的模式通知 ABI 缺陷

以下为本机 25G342 x86_64 的 Mach-O 地址。以 IOGraphicsFamily 和
IOAcceleratorFamily2 各自的映像为基准。地址相同的虚表偏移须区分接收对象。

- FB `100ce → 100eb` 先等控制器安静（`fe4b waitQuiet`），`101b7` 关系统 gate。
  type 0 在没有其他控制台 FB 时于 `10244` 调用 setPlatformConsole(0,5,11)，
  `1024f +978 → 19976 open`。控制台此后可能不再显示进度。
  `199c7` 再关系统 gate，`19b8c` 按需取得控制器，`19c0f` 关控制器 gate。
- FB `19c17 → 114e2 → 115c8 +728(1)` 到加速器 `3d780 requestProbe`。
  `3d7a4/3d7b0/3d7b8` 给等待者计数 +90 加一、锁 +88、计数减一。
  `3d7c4` 递增 +158 的 busy 计数（同 `41da2`，不再拿一把互斥锁）。
  GPU +850/+858 是继承的跟踪钩子 `42100/4212c`，调用点 `3d7db/3d80c`。
  中间 `3d7f7` 的 +858 属 **GPU+378 的 Machine**，进入 `dc52 start(IOPCIDevice*)`。
  `dd1e/ddaf → dffa` 查重，`e04f +908 → 3f26b → 3f290` 创建 Pipe，
  由 XeDisplayPipe 调回 `49358`。探测在 `3d815/3d821` 减 busy、释放 +88。
- Pipe `494ba` 以空 shared、类型 0x40 创建内部资源，`3eb1f/3eb3c` 经工厂和
  +138 到资源 init。`212c8..21328` 使用内部命名空间及读写数据区。
  `494c7` 已使用返回对象，分配失败仍是基类风险。`4951d` 注册组 0x170、
  掩码 0x184f。`49532..49559` 按需复制 IOCFPlugInTypes，`49581..495da`
  设置 IOAccelTypes 路径、IOAccelIndex 和 IOAccelRevision=2。
- FB `19ec6` 发送事件 1。正常上线的事件 2 在 **`1a7bd → 15884 → 15894`**，
  离线路径在 `1a7cf`，`19faf` 属 `19f7b enableController` 失败分支。
  FB 跳表 `a498` 的前两项都去 `a2e1`（掩码 1）。组通知 `1fb7e` 筛选后
  由 `1fdc4/1fe99` 同步进入 `49684 display_change_handler`。`49704/49714` 拿 +88 和 busy，
  `49738 → 40526 → 40570` 查询 getVRAMRange，经 `1d0bc → 166c6 → 166db`
  查询 getApertureRange，按需在 `405ad` 映射。`49758/49764` 已释放再分派。
  `49a40` 跳表将 1/2 分别送到 `49795/498fa`。另有事件 40，经 `4981a`
  到 `4ac70` 更新在线状态，离线时释放活动事务。
- `497c0 → e0b0` 在 `e0da` 重拿 +88。时间戳完成检查 `e12f/e1f5`，
  `e14c` 调 Pipe +868（void），`4a6ae → 49c54 → 4d9a4` 排空事务，
  首次空队列不等待。活动资源可经 `e187 → 4a26a` 完成并销毁。
  `e201` 调 Machine +868，`e20a` 检查 AL，失败记录日志，`e23d` 禁用加速器。
- `49907 → e280` 在 `e2b5` 重拿 +88，嵌套深度归零时 `e2f9` 调 Machine +870。
  **`e306 testb %al,%al`**。零值在 `e308` 跳到 `e3b2`，若 GPU+0xc91 的
  0x20 位为零，经 `e45e → 575e4 → 5760f _panic`，消息为 driver returns false，
  IOAccelDisplayMachine.cpp 第 345 行。`3ad2b..3ad45` 查到 IOPCITunnelled 时会置该位。
  真值分支在有 VRAM 时经 `e31b` 启用加速器，
  `e34d` 调 Pipe +870（void），`e3e7` 解锁。
- 重编 e7dea6cf 的 START=1，旧 Machine 两槽为 void，`58a/5da` 将 ops.ctx
  载入 RAX，`59d/5f0` 尾跳到只写一个字节的回调 `25bc4`，留下指针低字节。
  **低字节为零可选中失败分支**。现场地址和标志位未知。新实现完成模式状态原子写后
  明确返回 true。本次隔离签名产物在 `587/5da` 调用模式操作后于 `58d/5e0` 写 AL=1。
  槽数相同也可能有错误，故同时检查 KDK 消费指令和签名产物返回指令。
  宿主用 256 字节对齐的上下文运行生产适配器，模拟上述锁序及跨线程到来的 VBL。
  宿主模型不执行 XNU 或 KDK。

### 中断、扫描面及返回后的客户端

- FB `1a165` 注册 handleVBL，目标是自身，cookie 存于私有区 +78。
  `1a189..1a209` 创建延迟事件和定时器。`1470a` 在 `1471b` 取 FB+90，
  空时去 `148c4` 诊断退出。否则更新时间，`14863` 按需唤醒信号量。
  节流开启才访问 `14881/1489e` 的事件和定时器，另有 `148e5` 条件 CLUT 分支。
  `146dc/14698` 通过 +ae0 关闭或恢复本 cookie。Pipe `4a727` 以自己为目标
  第二次注册 VBL，`4a73c` 立即关闭自己的 cookie。旧单槽返回 Busy，后续
  `4d5d9/4d60c` 无法用该 cookie。现分开管理两路 VBL 和连接事件，Pipe 初始关闭，
  在事务完成回调前取快照，逐路校验代次，防止注销后误投。
- IRQ 在 IOInterruptEventSource 工作循环分派。调用外部代码前释放 device.gate
  和面板锁。`4a886` 读时钟，`4a8a7 → 4ad20` 与 `4a8c5` 按条件通知 +d0/+c8。
  两个直接处理函数均未见等待 FB 两个 gate 的指令。宿主覆盖注册后立即到达及
  持有加速器锁时到达，不能排除实机其他线程、低内存或睡醒时的竞争。
- Pipe `4a74c → 4a398` 查询模式和像素（`4a3fe/4a42c`），`4a545..4a56a`
  写宽、高、字节数、行距和长度。`4a59e` 请求索引 0，`54a90` 封装描述符，
  `54ac1` 检查容量，`54ae7` 保存到 SysMemory+0xd0。资源 +88 在 `4a5fe`
  赋值，`4a60b` 调 prepare，成功才在 `4a615` 置活动位。空 shared 的 map
  经 `26f99 → 26c8d` 使用 GPU+150 的内核任务，`26e28/26e37` 写 +40/+70。
  Map 的 +90/+18 是任务和存储，`52666` 写 VA，`527c2 → 57a59 → 527fc`
  提交 PTE，`524de` 释放。旧实现只查询用户映射。新实现校验对象、描述符及
  2880×1920×4 长度，仅在独立内核根表映射 5400 个 DMA 页。失败回滚。
  complete 撤销接入资格，即使 PTE 暂存也不能据此接受新显示客户端。
- FB `19a88..19b46` 查询 backlight 服务并注册 DisplayDims 电源设置，未直接
  按 IODisplayHasBacklight 属性分支。`1a269..1a671` 设置 CLUT、连接事件、
  光标能力和 gamma。`1a682..1a701` 更新在线状态、参数处理器、I2C 和
  显示连接。`1a79e` 只打开依赖项。`1a7ec postOpen → 1af8d initFB` 查当前
  模式、像素和孔径（`1ba53/1bb01/1bc41`），`1afed` 进入光标处理。open 本体
  未见直接重写 EDID、IOFBConfig 或调用 setDisplayMode。嵌套显示匹配需实机观察。
  `1a809..1a8cc` 处理 gate 和待应用属性，`1a8f3` 返回。
- FB `10264` 创建客户端，`102a1` 取控制器 gate，`102b0/102c4` attach/start，
  `23e28..23e65` 保存客户端。Family2 的 type 4 是另一条路径。
  `3deae` 在 `3df16/3e146` 取放锁，跳表 `3e6bc` 指向 `3e254`，
  要求 GPU+ccf（Config+47，参照 ICL `240a6`）。旧 Xe 拒绝 4。现在限定已准备的
  扫描面和 WindowServer 配置权限，释放设备锁后交给基类 `3e28e/3e449/3e461`
  初始化、附加、启动（`50628`）。`50930/509f3` 的管线选择和权限检查仍由系统执行。
  首次事务及后续像素正确性未经实测。

### 冷启签收条件

同一启动 UUID 核对 t0s、t3s、t15s、t45s 的实际时间。前两者相对守护进程，
后两者相对 kern.boottime。创建目录前还需取得启动信息和检查权限。若冻结早于
launchd 调度或写盘，可能没有目录。仅凭缺目录无法区分这些情况。
核对 `XeFBServerOpened=Yes` 与 type 0 返回成功、两个 VBL 注册、prepare 成功，
若申请 type 4 再核对返回码。记录桌面首帧、VBL 增量、事务完成及故障计数。
未做实验盘冷启，不能签收这些项目。

## Boot #6 · 6ee89613 · 2026-12-29

会话 `1387FC1C-5634-40A2-8C81-6164F2D29AC6` 只有 t0s。dmesg 在 33.466608 s
出现 XeFB start，33.518024 s 已上线，亮度 666/1024，EDID 两块。XeGFX 从 33.526456 s
到 33.548375 s 选中 0xf2c00000，present=0，invalid=9703。33.572456 s 扫描面已就绪。
33.576052 s 进入 reserve，末条内核消息为 36.257631 s。两者相隔 2.681579 s，缺少结束时间。
t0s 的 XeGraphicsDiag 仍为 PCI，XeFramebufferDiag 为 online、8 bpc、标称 120 Hz，尚未绑定加速器。
这些字段可能早于最后一条日志。disk、kmutil、log 有缺失的退出状态，无法据此定位冻结毫秒。

交接照片随后显示双 GuC、Family2、online、pipe init 及首轮 IRQ 返回，之后还有屏幕锁状态和网络日志。
之前缺少 pipe init 返回、其他客户端类型及第二次 IRQ 的观测点。Boot #3 到 #5/#6 同时改变了加速器、
显示管线和背光发布，缺少阻塞栈、panic 与单变量对照，不能从这些变化确定冻结原因。

### 预留耗时

- 旧版 Binding 已在分配时向前枚举 DMA 段。三块扫描面在 reserve 之前完成映射，
  tile4 和 Window::change 均按下标取页，后者安装发生在后续 reset 阶段。没有逐页重扫 O(N²) 的证据。
  现每批最多 16 段，校验段长度、地址、对齐、偏移与总范围。三块各 5,400 个单页段共 1,014 批，
  DPT 填充不再调用 DMA API。宿主测试使用模拟 DMA，不能量化实机映射或 UC 总线时延。
- GuC 70.53.0 镜像 320,320 字节，CSS+120 的私有区为 8,392,704 字节。
  reserve 和 ads 原来重复清零，GT1 经 CPU UC 映射写两遍。现每个 ADS 只初始化一次，覆盖尾部和 golden。
  GT1 ADS 仅在提交前由 CPU 写入，改用 WC 并在发布前执行全栅栏。MediaCT 和它承载的 SLPC 页仍为 UC，
  两块媒体映射 GPU PAT2 保持不变。WC 的实机耗时、GuC 接管和恢复需复测。
- GGTT 保留完整的即时预检和逐项写后读回。仅全零范围省略清零写入，Boot #6 的高位杂值仍须清除。
  比较 GGTT verified、ADS ready、DPT ready 三项累计微秒值。第二项含分配与首张 DPT，
  第三项增量含剩余两张 DPT、保护检查和电源描述符准备。

### A · GT 电源

按 intelxe-mtl/kernel/IntelXe/ 下 xe_core.cpp 2467–2501 及 IntelXe.cpp 4230–4251、
4349–4390 核对。两个 GT 都设置 SLPC MAX 参数 7 和策略 26=1。GT0 设置 28/6，
先发 GuC RC {0x3004,1}，再写 POWERGATE_ENABLE 0xa210=1。GT1 启动时 MIN 交给固件，
先写 0x38a210=2，再发 RC，media 13.00 保持 VDN gating 关闭。两处均在 forcewake 内读回。
默认 gRc6Ctl=-1，不覆盖 RC_CONTROL 0xa090。GT、render 和 media 的 ACK 分别为 0xdfc、
0xd84 和 0x380dfc。pollIdle 的 1,000 次上限属于 park 路径，未发现上线一秒自动触发的对应调用。

对照 IntelXe.cpp 3798–3850、4214–4224，xe_m1b.h 54–64 和 xe_platform.cpp 131，
补齐 GT0 0xcf30[3]、双 GT 0x8718[23]、GT0 掩码写 0xe49c[9]、0xe5f0[3]、
0xe4f4[1]、0xe18c[0] 和三引擎 RING_CMD_CCTL 0x3f7e0912（UC MOCS 9）。
RING_IDLEDLY 的 Xe2 和 media 13.01 条件不匹配本机 12.74 / 13.00。以上差异可从源码确认，
仍缺冻结时的 RC6/MC6 驻留、forcewake 和 PCIe 状态。

### B · IRQ 归属和重入

对照 IntelXe.cpp 4604–4681 和 IntelXeFB/IntelXeFB.cpp 5073–5124。

| 寄存器 | 本实现与旧驱动的边界 |
| --- | --- |
| 0x190008 | 先写零屏蔽，仅读回并 W1C tile 0，收尾成功才恢复 bit 31。旧实现回写整个状态。 |
| 0x190010 | W1C 仅含 bank 0/1 和 display bit 16，即 0x10003。保留无归属来源并停止重开。 |
| 0x190018/70/60 加 bank × 4 | 逐位选择、等 bit 31，确认 class 4 instance 0/16 vector 0x8000 或 class 0/3/5 instance 0 vector 1 后才清对应位。 |
| 0x44200 | 屏蔽并恢复原 bit 31，处理 A/B bit 16/17 和 HPD bit 21。旧驱动还处理 C/D、PCH 23、MISC 22、PORT 20 等来源。 |
| 0x44408/18、0x44478 | A/B 仅 W1C VBlank bit 0，最多清两次再读回。HPD 取相应叶子。其他 pipe 位或粘滞位禁止重开。 |

本次将显示叶子处理提前至客户端退休前。此前 GT0 ready 后忽略 CT，现只取有隔离记录的迟到 ACK，
有界处理，未知消息保留在队首并记录 pending。GT1 检查是否已排空。异常会屏蔽整条路由，可能中断显示进度，
需保留 irq masked 及其前一条 CT 日志。Routes 已阻止排队中的空回调重新开闸。释放设备锁后再通知 FB。
240 帧模拟覆盖双 GuC 与 VBlank 同时到达和空回调，不能证明物理 MSI 频率或调度公平性。

### C · 25G342 x86_64 KDK

- IOAcceleratorFamily2 的 machine start(IOPCIDevice*) 为 +0x858 / 0xdc52。
  found_framebuffer 在 0xe04f 调 +0x908，0x3f26b 和 0x3f290 分别调用 newDisplayPipe 和 init。
  此路径不要求出现 IOService::start。0x494ba 调 +0x8d0 createResource(nullptr,0x40)，
  0x3eb1f 调 +0xa70 的 Xe 工厂，再经 +0x138 初始化，Xe 允许空 shared。
  0x494c7 直接改返回对象标志，分配失败有空指针风险。0xe05b 保存工厂返回值，0xe06f 增加计数。
  未发现本次固定返回空的路径。0x4951d 注册 FB 通知，模式回调为 +0x868/870。
  初始资源、pipe init 和后续 framebuffer resource 分开记录。
- IOGraphicsFamily 的 IOFramebuffer::newUserClient 在 0x100eb 等控制器，0x1024f 调 open，
  0x19f7b 调 enableController，0x1a165 附近注册中断，0x166db 取 +0x9a8 aperture。
  光标基类 0x20942/0x2094e 返回 Unsupported。现在先在面板锁内检查活动状态，再交回基类。
- AppleBacklight 的 AppleIntelPanelA::doIntegerSet 在 0x1d69、0x1f15、0x2159 经 +0xa58
  发送连接 0 的 bklt。对照 IntelXeFB.cpp 651–684 和 IntelXeBacklight.h 229，保留锁内退出 PSR
  和 AUX 串行读写。Intel HDR 0x344/0x354 读取失败立即返回，避免误写 VESA。
  亮度参数字典由单一发布者在释放面板锁后更新，重入或并发改值时重读最新值。
  诊断快照仍沿用原有发布路径。未取得 WindowServer 或 corebrightnessd 的锁等待栈。

### 后续判读

t0s 启动后独立等三秒抓 t3s，避免等待首轮五秒探针。两轮 dmesg 各自尽早 sync。
按 captured.txt 核对实际采集时间。若冻结更早，仍可能缺 t3s。检查 pipe init 返回和内部资源、
任意类型 newUserClient、控制器、连接、背光、模式、光标和 AGDC 的首次记录。
IRQ 2 区分进入和返回，16/120 记录 primary 累计、当次帧号及 RC6/MC6 原始计数。
这些序号统计工作循环动作，不能直接换算 VBlank 频率。对照时间、帧号和实际加载 UUID 后再判定。
本次未安装、未引导，不能签收启动速度、稳定性或桌面。

## Boot #5 上线后停滞 · 4c8ca82a

交接照片和磁盘时间线显示，GT0 和 GT1 均报告 `0x8002f034`，加速器注册后打印
`XeGFX: online`。启动会话 `DFDE2507-985F-4A8F-8C24-04AD49A81136` 已建目录，
未见 t15s。最后可见的屏幕锁状态、文件落盘时刻都不能确定内核停止的精确秒数。
没有该次 IRQ、客户端选择器或阻塞线程的栈，以下为离线确认的缺陷和风险。

### 首连配置

25G342 IOAcceleratorFamily2 的地址均为 x86_64 映像偏移。AppleIntelICLGraphics 简称 ICL。

- Family2 在 0x3a370 清空 this+0xc88，0x3acd4 取这个地址作为 IOAccelConfig，
  0x3ace4 调 +0x9b0。0x3a4c2 检查首指针，0x667d0 明示 accelName 必须非空。
  ICL 0x23f7b 至 0x23f82 把静态名称写入 config+0。旧 Xe 实现未写。
  type 5 的表项 0x6fbe0 将 selector 1 指向 0xd1a4。0xd1b4 直接把 this->accelerator+0xc88
  中的指针作为源，0xd1ca 调 __strncpy_chk，长度 64。Xe 已允许这个请求。
  新实现只写入静态 XeGraphics 名称，保留其他默认值。ABI 门禁验证实际产物的存储指令和目标字符串。
- Family2 0x434aa 读取 +0xca8 的低 32 位，0x40195 显式允许独显内存为零。
  保留 UMA 的 tmpTotalVRAM=0。0xd103 与 0xd111 分别读取该字段与纹理预算并写回配置。
  ICL 0x24658 返回其预算的 3/4，按页向下取整。Xe 直接调用 Family2 导出的
  getMaxSingleSysMemorySize（0x40158），沿用 Family2 在 0x3ba87 保存的预算和相同比例。
  该数值不能证明任意大小的单块映射已受支持。上述路径未见以零 VRAM 作除数。
- ICL 0x23376 返回描述符并设偏移 0。Family2 0xd684 取 getStampMemory，0xd691 检空。
  Xe 使用已验证的页。0x3e863 取 +0xca0 的通道数，0x3e873 进入事件机 init，默认一个通道。
  IOAccelEventMachineFast2 大小 0xd30，IOAccelTask 大小 0x258，任务 init 槽 +0x118。
- 0x3e22a、0x3e35d、0x3e304 分别调用 type 5、6、8 工厂，0x3e461 调客户端 start。
  sharedStart 槽 +0x990 在 0x2b15c 调用，0x2d789 写 +0x100，0x2ba42 和 0x2bca8 读取。
  队列 0x4785e、0x4787a、0x4786c 读取 +0x570、+0x578、+0x5b0，0x45c88 写 +0x610 的
  32 位错误值。资源 map 在 0x26e28 和 0x26e37 写 +0x40、+0x70，系统内存 0x54ae7 写 +0xd0。
  本机 WindowServer 签名含 com.apple.private.iomfb.set-block-client-profile=windowserver。
  entitlement 查询和父类 open 均在 gate 外，shared 启动失败的父类 stop 也移至锁外。

### 显示与中断

- IOAccelDisplayMachine / IOAccelDisplayPipe 基类大小分别为 0x178 / 0x318。
  两者 +0x5c0 与 +0x5c8 均指向 IOService。显示机专用的 init、start(IOPCIDevice*)、stop()
  分别由 0x3b1a1、requestProbe 的 0x3d7f7、0x3cb11 调度。无需再次启动。
  Pipe 在 0x3f290 经 +0x850 初始化，Xe 调用父类 0x49358。0x4a59e 调资源工厂，
  0x4a5a7 有空值分支。0x4ca2a、0x4cbf3、0x4d115 分别调 perform、isComplete、submit。
  0x4cba2 与 0x4d43d 均取事务内嵌事件 +0xa0。0x4d588 为事件通知入口。
- IntelXe.cpp 4514–4517、4647 与本地匹配。0x190070 选择 identity，0x190060 回写
  已识别的完整 id，再清 0x190018 对应位。未识别或超时的源保持屏蔽。IntelXeFB.cpp
  135–141、5073–5124 对应 0x44200 的 bit31、Pipe A/B 的 bit16/17、HPD 的 bit21。
  只清 0x44408 / 0x44418 的 VBlank 位和 0x44478 的 HPD。最多消费两层 IIR，
  在恢复 CTL 前读回叶寄存器，避免摘要消失掩盖粘滞位。外来位、全一读值或未清源阻止 tile 重开。
- XeConnectDisplayV3 在 gate 内完成应答并捕获帧号，保留 framebuffer 后释放 gate，
  再交给显示端。Transaction 只登记完成结果。回调前释放显示锁，注销和停止等待异线程在途回调，
  同线程重入跳过自等待。VBL、HPD 重新核对注册代次，事务持有 Pipe 到取消或通知返回。
  Pipe 仅在局部状态锁下核验 fence 和更新状态，释放后再通知 Family2。事件戳也在 gate 外通知。
  这些路径通过离线检查，无法据此排除实机控制器或其他工作循环间的锁等待。

### 观测边界

隔离版按调用点原子限一次。优先核对 t0s 的 dmesg、载入 UUID、irq begin / display returned、
VBL deliver / returned、open / opened、device get_name / result 和 pipe 阶段。
t0s 在守护进程建会话目录后启动，内核日志完成后先 sync，一轮结束再 sync。
只有 t0s 或探针缺失均标记不完整。脚本未安装，极早停机仍可能没有任何记录。

25G342 本机 Metal 共享缓存的 MTLIOAccelService 在 0x7ff80f64d5eb 检查初始化结果，
nil 时 0x7ff80f64d5ee 跳至 0x7ff80f64d4de，跳过 0x7ff80f64d61c 的 MTLAddDevice。
离线 bundle 测试验证 alloc、空端口、失效端口和有效 Mach 发送权均无法得到 XeMTLDevice。
该实验没有连接 GPU。尚无证据说明 WindowServer 会黑屏、重试或挂起。

## Boot #3 真机记录

交接的黑匣子启动 UUID 为 `80ADDB3B-341F-4CBE-B6A1-DBC55CA3A50A`。
五个原生 Kext 已加载。XeFramebuffer 在 2880×1920、120 Hz 亮屏进入桌面，
`step=9, failure=0, gop_reject_reason=0`，读取两块 EDO142 EDID。
XeGraphics 通过 PCI、GOP 和显示握手，`pci_command=7, pci_pmcsr=8`，
`GMD_ID=0x0311c004`，停在 `step=4, failure=4, ggtt_ok=0`。
显示端 `graphics_bound=0, vbl_enabled=0, brightness_1024=0xffffffff`。

旧版没有记录候选窗口的 PTE 分布。两处全零检查与集成 GSM 的冷启特性冲突，
可在宿主复现拒载。本轮没有 Boot #3 的 GSM 转储，不能确定当次属于哪种分布。
驱动未完成启动足以解释绑定和 VBlank 缺失。鼠标、合成帧时间和 CPU 占用仍需实测。

## Boot #4 现场边界和修复依据

交接记录显示，456512e0 在 08:50:57 启动 logd，08:51:00 启动 logd_helper，
08:51:01 后无后续写盘，未见 tier3-diag 目录、syslogd、displaypolicyd 或 WindowServer。
最后可见的 Wi-Fi 日志只标记控制台进度。没有 panic、线程栈、MSI 计数或本次 GGTT
选窗结果，无法确认是否进入 XeGraphics，也无法把某个风险认定为本次唯一根因。

### 25G342 KDK 调用点

- Family2 的 IOGraphicsAccelerator2::start 从 0x3a752 开始。0x3a9a8 取 this+0x88，
  0x3a9b2 执行 IOLockLock。0x3aa28 同步调用 +0x9c0 configureDevice，
  0x3ace4 调 +0x9b0 populateAccelConfig。0x3af3d 取 IOSurfaceRoot，
  0x3af4e 清零第二参数，0x3af50 调 waitForService。XNU 0xffffff80009c0eb1
  将空超时转为 UINT64_MAX，0xffffff80009c0ebd 进入 waitForMatchingServiceWithToken。
  加速器锁在成功路径 0x3b821 释放。未见 start 直接获取 PCI 锁或关闭工作循环 gate。
- 0x3b098 的 +0x880 createEventMachine 经 0x3e83b 调 +0x888 newEventMachine。
  0x3b159 调 +0xa00 newDisplayMachine，0x3b1a1 初始化它。显示机另在发现 framebuffer
  时经 0xe04f → 0x3f26b 调 newDisplayPipe。0x3b2c7 创建 Family2 工作循环，
  0x3b2cc 存入 this+0xf0，0x3bd2d 调 +0x9d0 createKernelGPUTask。start 本体未见
  直接调用 +0x688 getWorkLoop、+0x860 tmpTotalVRAM、+0x868 totalTextureMemory
  或 +0x5b0 registerService。0x3ba81 是 +0x9b8 calcMaxGPUPhysicalMemoryBytes。
- AppleIntelICLGraphics 的 IntelAccelerator::start 在 0x2009e 进入，
  0x20279 连接 framebuffer controller，0x202f1 调父类，0x2032a 加锁，
  0x205a8 初始化中断桥，0x207c6 启动图形引擎，0x20883 解锁，0x209ff 发布服务。
  旧 Xe 路径允许 IRQ 工作循环先取设备锁，再进入显示锁和系统回调。Family2 持锁进入
  configureDevice 后又会取设备锁并同步启动 GT1 和 SLPC。存在交叉等待窗口，尚无证据
  证明控制器锁实际成环。新路径在无 IRQ 工作循环时消费 MODE_DONE 并完成双 GT 激活。
  configureDevice 只核验就绪条件。父类成功后才建立 IRQ 和定时器、复查挂起源、开启 tile。
  此后出现错误时配对调用父类 stop。编译产物的调用点顺序由 ABI 门禁检查。

### 有界工作和资源归属

- 窗口为 9731 页。沿用 Boot #2 的 SURF=0xfea00000 并假设没有可接管窗口，
  旧算法检查 64512 个起点，候选 PTE 读取为 9731 + 64511 × 64 + 64512 = 4202947 次。
  新算法按 xe_probe.cpp:346 首选 0xf6c00000。遇合法 Present 即跳过该候选，
  扫描最多 29193 次，另有至多三次首项复读。未计独立 GOP 验页和预留复验。
  预算耗尽会拒绝接管，即便别处可能有可用窗口。物理 UC 延迟和实际耗时未测。
- 原三块扫描面各 22118400 字节，均请求 5400 个连续主机页。KDK 的
  IOBufferMemoryDescriptor::initWithPhysicalMask 在 0xffffff80009eaaeb 检查 0x90，
  0xffffff80009ead5f 调 IOKernelAllocateWithPhysicalRestrict。内核 dSYM 可见
  kmem_alloc_contig_guard 的回调在 0xffffff8000333019 转入 cpm_allocate。
  0xffffff80009ea980 也可能等待系统 mapper。这些分支表明存在阻塞风险，未测得当次规整。
  扫描面和 Reserve 分配的对象使用 46 位物理掩码及 kMapped 的实际分段地址。
  逐段检查长度、前进、对齐和上限，按页填 GGTT 和 DPT。Owner 的 CSS、页表池与主 CT
  仍要求单一 IOVM 段，取消 HostPhysicallyContiguous。没有绕过系统 mapper。
- 对照 IntelXe.cpp:2095、2699、2994、3280–3350、3357–3418 和 xe_core.cpp:2467。
  保留 GT0 全复位 5 s、GT1 GuC 复位 5 ms、DMA 100 ms、READY 3 s、
  MMIO 首响应 50 ms、BUSY 2 s 的超时预算。长等待先短轮询至多 100 µs，随后
  睡眠让出 CPU，GuC 终止错误立即失败。SLPC 的毫秒级等待也改用睡眠。
  每个超时独立计时，不能据此推断完整启动耗时。AUX 冷启使用 slider(level,false)，
  探测在 IOFramebuffer::start 前，失败不阻断显示。没有设置亮度或切换 HDR 模式。
- 对照 IntelXe.cpp:4604–4663 和 IntelXeFB.cpp:5068 起的确认顺序。只清理已识别的
  GT 身份和显示源，写回实际 identity。Pipe IIR 最多消费两次 VBlank，其他位保留。
  遇未知 tile、master、混合向量或仍挂起的显示源保持关闭，已入队的空回调不能再次使能。

### 冷启控制台

隔离版只在两端 start、PCI 获取、configureDevice 和 teardownDevice 打印。
先看 XeFB 的 GOP、bklt 和 online，再看 XeGFX 的 gmd、ggtt_base、扫描面 DMA、
预留、GT0、GT1、Family2、IRQ 和 register。teardown 保留复位前的双 GuC 状态与路由读回。
未到达采样点的零值不代表寄存器读数。IOLog 在实际 verbose 控制台的可见性仍待确认。

## 硬件核对

以下核对使用只读的 `intelxe-mtl/kernel/IntelXe/` 中 xe_probe.cpp、xe_probe_checks.h、
IntelXe.cpp、xe_regs.h、xe_m1a.h、xe_m4.h 和 xe_core.cpp。背光对照
`IntelXeFB/IntelXeBacklight.h` 的 Panel。系统地址为本机匹配 KDK 的未滑移地址。

| 环节 | 核对结果与下一次真机观察项 |
| --- | --- |
| GGTT | 独占 PCI 并核实 GOP 后，从 0xf6c00000 起按 64 MiB 间隔向下选窗，窗口末端不超过 0xfee00000，避开整个 GOP。任何合法 Present 都拒绝，包括整窗重复映射。统一值必须不指向 GOP 的 DPA，排除全一读数。非统一值要求 bits 63:54 非零项严格过半。预留阶段重读 SURF、LIVE、GOP 首项和整个窗口，清零后执行屏障和全窗读回。安装要求全零，卸载逐项比对 PA 与 PAT 后回零。 |
| Forcewake | GT 请求和应答为 0xa188 / 0xdfc，GT0 同时使用 Render 0xa278 / 0xd84。GT1 的低位 GSI 加 0x380000。保留超时、撤销和重试。GT0 使用完整复位，GT1 只写 GDRST 的 GRDOM_GUC，确认 MIA 复位。 |
| WOPCM | 0xc050 LOCKED 与 0xc340 VALID 必须一致。已锁布局在 8 MiB 内验证并保留，未锁仅用 4 MiB，保留 36 KiB 上下文和 24 KiB GuC 开销。GT1 未锁时按本机 HuC 8.5.4 镜像 561152 字节向上对齐并加 16 KiB 保护区，GuC 基址 0x90000，回读 agent 位。未执行 HuC DMA 或认证。 |
| GuC 70.53.0 | 双 GT 在复位后写 MTL PAT、Global MOCS 和 L3 表。补全 ADS 两个 WA KLV，控制标志 GT0 为 0x400800，GT1 为 0x400000。保留 FEATURE 20、禁用日志、设备参数 0x7d550008、SHIM 0x8602。核对 CSS DMA 319936 字节、RSA 指针 0xc200、0xc300–0xc314、WOPCM 目的偏移 0x2000 及 GUC_STATUS 的 READY 字节 0xf0。 |
| CT | 六个 SELF_CFG KLV、CONTROL_CTB、4 KiB H2G 与 128 KiB G2H 匹配。GT0 和 GT1 的 VF 标志分别为 0x190240 / 0x190310，通知为 0x1901f0 / 0x190304，均使用绝对地址。通知写 0 沿用完整驱动的 mmioSend 与 ctSend。保持每个上下文独立核对 MODE_DONE。 |
| Media 与 SLPC | Wa_22016122933 要求 Media 13.00 的 ADS、CT 和 SLPC 共享页使用 CPU 无缓存及 GGTT PAT 2。GT1 的 8 KiB SLPC 紧随 CT，GT0 和上下文保持 PAT 3。核对 0x13816c、0x138000、0x138020、0x13800c、RESET 和 RUNNING=3。原生路径要求同步 CT 回复，参考驱动部分电源命令使用 FAST_REQUEST。GT1 最低频率参数和同步回复须实测。仅启动电源 GuC，未开放媒体队列。 |
| IRQ | Tile / master 为 0x190008 / 0x190010，GuC 共享使能和双掩码为 0x190038 / 0x1900e8。保留 RCS0、BCS0、CCS0 用户中断以及 0x44200 和 Pipe A 的 0x44404/08/0c。未知身份拒绝清除。优先 MSI-X，再选 MSI。参考驱动也要求消息中断，只有共享 INTx 时拒绝启用。 |
| Family2 | KDK 的 IOGraphicsAccelerator2::start 入口 0x3a752。双 GT 激活后调用父类，路由启用后再 registerService。XeGraphics 仍为 0x1070，XeFramebuffer 增加通知指针后为 0x358。虚表验证不能证明 IOKit 回调或系统 Metal 可用。 |
| EDO142 | 优先 0x340–343 能力、0x344 bit 4 和 0x354 小端 nits，缺能力时回退 VESA 0x700–724。Intel 使用参考默认 400 nits，活动读值更大时扩到该读值。未启用或零读值按参考返回 1024，不能据此推断实测亮度。探测不写面板。显式设置先写亮度，再按位切换模式，Intel 写四字节。滑块零保持最低亮起，最多五步逐步读回，失败尝试还原。 |

### 新黑匣子读法

- 先核对加载 UUID。优先读取服务，失败时检查 GFX0 上的 39 项 XeGraphicsDiag。
  `ggtt_base` 是选中或最后检查的候选。扫描早退时两个计数只覆盖已读部分，
  完成预留时 `ggtt_valid_present` 与 `ggtt_invalid_high` 才是清零前整窗页数。
  `ggtt_ok=1` 只表示预留和全窗读回完成。
- 两组 `wopcm_size / wopcm_offset / guc_status` 保留锁位和状态位，GT1 加 `media_`。
  结合 `fw_gt0_ok / fw_gt1_ok / guc_stage` 判断是否已采样。未到达时零值不代表硬件返回零。
  `irq_reg / irq_value` 保留路由准备或使能末次读数。复位、恢复掩码和服务退出不会覆盖失败读数。
- 实机签收需双端 Online、无失败、`guc_stage=4`、有效消息中断、`graphics_bound=1`、
  `vbl_enabled=1`、有效背光和真实亮度变化，再核对 VBlank 计数、帧节奏与指针响应。
  Boot #4 没有可用于确认实际阶段的驱动快照。

### Boot #4 后离线复核

双 START 零警告，均通过 2868/2868 槽、模块入口、纯虚引用和导入检查。
隔离产物与审查包的 XeGraphics UUID 为 `7CD6E24F-F1DC-32B2-B663-4AB2A3519845`，
XeFramebuffer UUID 为 `C0E5FB40-74CA-3AF3-A085-6E8C69D9912B`。

| START | XeGraphics BootKC / SystemKC | XeFramebuffer BootKC / SystemKC |
| --- | --- | --- |
| 0 | 361 / 377 | 305 / 92 |
| 1 | 381 / 386 | 318 / 94 |

ASan、UBSan、TSan 通过，9 次 leaks 均为零，Metal Validation 三项 stderr 均为空。
严格 Clang SA 35 个单元无告警、失败或跳过，AST 124 个文件无违规，黑匣子 13 项通过。
仓库快速测试 335 项通过、4 项跳过。两个审查包各 12 项摘要、签名和 AuxKC 导入预检通过。
未创建 AuxKC，未安装或引导。构建门禁和独立打包共用 build/bundle.symbols，需串行运行。

### 456512e0 历史离线复核

- 使用同一张模拟的 8 MiB GSM，对照 9a5eafe8。随机保留高位和统一非 GOP scratch
  分别从拒绝变为可选。重复合法 Present 及指向 GOP 的重复非 Present 仍拒绝。
  全零窗口均可选。另对 2048 个连续滑窗逐一完整重扫，统计一致。
- 双 START 编译零警告，虚表均为 2868/2868，类大小、模块入口及依赖核验通过。
  下表按 BootKC / SystemKC 列出审查包导入数量。

| START | XeGraphics | XeFramebuffer |
| --- | --- | --- |
| 0 | 358 / 377 | 305 / 92 |
| 1 | 378 / 386 | 314 / 94 |

- ASan、UBSan、TSan 和 leaks 通过，Metal Validation 的 abi、offline、gen4 均无 stderr。
  严格 Clang SA 35 单元无告警、失败或跳过，AST 124 文件无违规。黑匣子 13 项通过。
  快速仓库测试 339 项中 335 通过、4 跳过。双包签名和 SHA-256 核对通过。
- 隔离包 XeFramebuffer 为 `0E75E4F2-EC71-37EB-BB31-C7945E9FC131`，
  XeGraphics 为 `A764D7BF-481F-3D59-9553-F83EBC78266C`。
  本轮只做 AuxKC 导入预检，未创建集合、安装或重启。以下保留前几轮审计记录。

## 现场证据

2026-12-28 的只读导出位于 `/tmp/tier3-boot1-evidence/`。该轮未装新图形栈。
`GFX0.txt` 的 IOPCIDevice 为 0:2:0，子节点 IONDRVFramebuffer 的注册表 ID
为 `0x1000004ba`。`dmesg.txt` 对同一 ID 记录四次 type 0 newUserClient
失败（`0xe00002be`）。`log.txt` 在 06:45:21 和 06:45:26 记录
CGXMappedDisplayStart 的 IOServiceOpen 失败（`0xe00002c7`）。
PID 162 的崩溃报告显示 CoreDisplay 在 CGXMappedDisplayStart+12992 断言并 SIGABRT。
这两处错误码不同，现场没有新驱动的调用栈或 Pipe A 寄存器。

## E94AD33D 启动记录与离线复现

本轮交接记录显示 XeFramebuffer 已从 AuxKC 加载，在 GOPProbe 留下
`step=3, failure=3`。该快照没有保存寄存器，无法反推是哪一个条件最先失败。
同机既有冷启日志给出的 GGTT 为 `0xfea00000`，DPA 为 `0x800000`，
物理地址为 `0x4000800000`。旧检查会用 256 MiB 限制 32 位 GGTT，
并拒绝 DDI 和 PIPE_MISC 共同表明的 8-bpc。两条路径在主机夹具中可分别复现。

[Board 夹具](../tests/Board.hpp) 按该日志构造 5400 页，末端为
`0xfff18000`（不含）。8-bpc 模拟值按掩码取 DDI `0x8a000006`、
PIPE_MISC `0`、XRGB8888 格式 `8 << 23`。GGC、WOPCM、PSMI、VRR 和
其余寄存器均为仿真输入。没有采到该次失败的逐位读数。实际引导仍须核对
GOP、GGTT、Ready、FamilyStart、Online、首帧与扫描面交还。

## 匹配与接管

- IONDRVFramebuffer 以名称 display、类别 IOFramebuffer、得分 20000 匹配。
  现役 IntelXeFB 的生成配置为 60000，另有 IntelXeReady 前提。
  新双驱动采用 KDK 的 ICL 类别、显示类掩码与分数，保留唯一主 ID `0x7d558086`。
  XeFramebuffer 在 IOFramebuffer 类别为 80000。XeGraphics 在 IOAccelerator 类别为
  1000，仅当同一节点有 XeFramebufferReady 时参与匹配。分数只影响同轮同类别候选，
  无法替换已经成功启动的驱动。仍须确认 AuxKC 收录和实机加载时序。
- XeFramebuffer 只恢复 D0、内存译码、映射 BAR0 并借用 BAR2 描述符。
  IOFramebuffer::start 在 0x13707 通过父类虚表起点加 0x5d0 调用父类 start，
  并非通过 PCI 对象地址点调用 open。Family2 的 0x3a7a0 同理。只有 PCIBinding
  调用 PCI open。两个服务复核同一 GOP 和 GGTT 后才开启 DMA。发布 Ready 之后异步
  重匹配，停机撤销属性，连接时再次检查归属和 ready。没有同步等待同一节点的另一个驱动。
- [GFX0 夹具](../tests/GFX0.hpp) 记录 revision 08、子系统 19e5:3e71、
  BAR0 `0x4018000000` / 16 MiB 与 BAR2 `0x4000000000` / 256 MiB。
  物理地址按 64 位校验，GGTT 内的 SURF 偏移单独校验。子系统和本轮注册表 ID
  不作为硬编码匹配条件。binding 覆盖独占打开和回收，Board 用该容量、主 ID 和
  revision 走 Takeover、Reserve、Acquire，检查 GuC 参数 `0x7d550008`。

## 显示与电源

- IOFramebuffer::start 在 0x139e2 调用 copyController(1)。IOFBController
  在 0x9ec2 取 IOFBDependentID，0x9ee8 检查类型。powerStateWillChangeTo
  在 0x18c8a–0x18c8d 直接取控制器工作循环。现在先发布来自 PCI 注册表的
  64 位 ID 和 32 位索引 0，写入失败就停止。控制器实际分配仍由系统负责。
- enableController 复核实时模式。getApertureRange 仅返回校验后的线性扫描区。
  继承的 getVRAMRange 在 0x1d0d5 转交 getApertureRangeWithLength，
  不把整个 BAR2 暴露给用户态。模式数量、列表、信息、时序、像素、启动和当前
  模式、切换、单连接属性及 DDC 均在 XeFramebuffer 实现并核验槽位。
  EDID 缺失时 hasDDCConnect 为假，getDDCBlock 返回未就绪。AUX 读取失败
  本身不拒绝 start。图像仍需通过 2880×1920、120 Hz、8 或 10-bpc 链路、
  线性步幅 11520、LIVE 一致、有效 GGTT、颜色寄存器读取及 AGDC 启动检查。
  Tile4 接管后不提供伪线性 CPU 映射。
- 初始电源为 On，同态 On 不请求 XePanelStep7D55V1。缺少提供者时，
  首次 Blank/Sleep 的 Save 失败并保留运行态，不能完成休眠。未捕获真实
  固件模式、PM 回调顺序、VBlank 或 WindowServer 首帧，不能据此保证亮屏。
- IRQ 在独立工作循环处理。计时器发布、路由使能和中断处理共享递归锁，
  路由未使能时忽略回调。添加和移除事件源、父类 start 及服务注册留在锁外。
  XeFramebuffer 注册 IOSurfaceRoot 的首次匹配通知，已有服务也会回调。停机先同步移除通知，
  再撤销 Ready 属性。离线线程测试未执行真实 IOKit 工作循环。

## 加速器和插件

Family2 在 0x3b2cc 设置私有工作循环，0x4349c 的 getWorkLoop 返回该循环。
XeGraphics 通过已验证的父虚表 0x688 槽转发。Family2 在 0x3bda8 写入
IOAccelRevision=2。IntelAccelerator 在 0x209ff 调用 registerService，
XeGraphics 也在父类成功后发布。没有可加载的 GL 驱动，故不声明 IOGLBundleName。

25G342 Metal 的 getMetalPluginClassForService 在 0x7ff80f64cab9 调用
gpu_bundle_find_trusted，随后查找指定类或 bundle 主类。插件名 XeMTLDriver
和类名 XeMTLDevice 已与 bundle 及导出符号对齐。MTLIOAccelService 在
0x7ff80f64d5d3 调用 objc_alloc，初始化失败不会进入 MTLAddDevice。
当前 XeMTLDevice 的 allocWithZone: 和 newCommandQueue 均返回 nil。
离线测试明确要求直接 alloc 被拒绝，XeIOAccelerator 仅实现包传输。
本次保留该门禁。可信加载、完整原生设备和队列仍是系统 Metal 的阻断项。
