<!-- SPDX-License-Identifier: MIT -->
# Tier 3 双图形 Kext 的 AuxKC 验证方案

仅适用 FLMH-XX-PCB、8086:7D55、x86_64 Tahoe 25G342。**当前禁止引导。**
本机现役 IntelXeFB 的 AuxKC UUID 对照见 [基线](../README.md)。
双 Kext 需要 SystemKC，BootKC 单独解析无法满足依赖。现役模块的来源不能证明新模块可安装。

## 在 native-kext 目录离线复现

```sh
XE_METAL_LIVE=0 bash scripts/verify_abi_and_build.sh
bash scripts/stage_usb_package.sh
XE_STAGE_ALLOW_START=1 bash scripts/stage_usb_package.sh
python3 -B scripts/check_auxkc.py
python3 -B scripts/check_auxkc.py --isolated
```

默认预检拒绝 root，核对系统 build、kmutil 参数、包所有者、符号链接、SHA-256 和全部三个签名。
在暂存副本重新运行 check_package.py，对照 KDK 版本和 nm -ju 的每个导入，
重新生成两个 imports.tsv 后再核验哈希。只允许同一版本、唯一提供者、零遗漏。
默认包与隔离包均为 ad-hoc 签名，仅能验证文件一致性。

| 导入方 | BootKC 提供者 | SystemKC 提供者 | START=0 数量（Boot / System） | START=1 数量（Boot / System） |
|---|---|---|---|---|
| XeFramebuffer | IOPCIFamily、iokit/libkern/mach KPI | IOGraphicsFamily、AppleGraphicsDeviceControl | 304 / 92 | 313 / 94 |
| XeGraphics | 同上及 IOSurface | IOGraphicsFamily、IOAcceleratorFamily2 | 359 / 377 | 378 / 386 |

两者没有直接符号依赖。服务顺序为 PCI → XeFramebuffer → AGDC 子服务 →
XeFramebufferReady → 同一 PCI 节点的 XeGraphics → XeConnectDisplayV2。
匹配条件与 KC 符号解析分别验收。两个 plist 都不声明 OSBundleRequired。

## B8 一次性沙盒链接

协调者在 25G342 临时卷实测，两个包及内容均属 0:0，显式列出两个 Bundle ID 和路径。
`kmutil create` 退出 0，生成 **816 KB** 的 AuxiliaryKernelCollection.kc，
`kmutil inspect` 逐个匹配输入 Mach-O UUID **2/2**。这是该次链接的证据。
本轮没有以 root 重跑，新审查包的 UUID 仍须逐次核验。没有安装、系统审批、引导或运行证据。

仅限机主在独立受控环境下操作。先完成普通用户预检，复核脚本和输入包。
创建模式要求可信的 root 会话与只属于 root 的一次性输入目录。以下命令在 native-kext 下运行，
不要直接提升可被其他用户改写的脚本或把未审查的包交给 root。
只复制已经审查的文件，原包保持不变。默认包去掉源路径的 -isolated 和命令的 --isolated。

```sh
set -eu
umask 077
INPUT=$(mktemp -d /tmp/xe-review.XXXXXXXX)
trap 'rm -rf "$INPUT"' EXIT
cp -R /tmp/native-kext-usb-stage-isolated/. "$INPUT/"
chown -Rh 0:0 "$INPUT"
chmod 700 "$INPUT"
python3 -B scripts/check_auxkc.py --isolated --create --root-stage "$INPUT"
```

脚本仅在 /tmp 下另建 0700 根，复制 SystemVersion.plist、BootKC、SystemKC 和审查包，
保持副本 0:0，使用 cp -cR 将完整 KDK 克隆至卷内同名路径，逐字节核对 kernel。
临时根退出时自动清理。不写宿主 /Library，不安装集合，不更新 Preboot。
--diagnose-missing-kdk 仅用于缺失 KDK 的负对照，不能作为链接验收。
25G342 使用 --auxiliary-path 指定输出和检查对象。以下为脚本在临时根内的完整调用，
ROOT 由脚本生成。/tmp 在日志中解析为 /private/tmp。

```sh
cd "$ROOT"
kmutil create --new aux --arch x86_64 --build 25G342 --volume-root "$ROOT" \
  --boot-path System/Library/KernelCollections/BootKernelExtensions.kc \
  --system-path System/Library/KernelCollections/SystemKernelExtensions.kc \
  --auxiliary-path AuxiliaryKernelCollection.kc \
  --kdk /Library/Developer/KDKs/KDK_26.7.3_25G342.kdk \
  --explicit-only --authentication \
  -b org.hacktion.XeGraphics -b org.hacktion.XeFramebuffer \
  --bundle-path review/XeFramebuffer.kext --bundle-path review/XeGraphics.kext
kmutil inspect --auxiliary-path "$ROOT/AuxiliaryKernelCollection.kc" --show-kext-uuids
```

### 失败判定

B7 普通用户副本 501:0 被拒，create 返回 31、输出 0 字节，inspect 仍返回 0。
当时还遗漏了 --explicit-only 对应的两个 -b。缺少卷内 KDK 会更早报 Missing Developer Kit。
必须同时满足 create 成功、文件非空、inspect 成功、每个 ID 恰好出现一次且与 dwarfdump
读出的 UUID 一致。失败时按本次 PID 和临时目录查日志。禁止跳过认证或把沙盒 KC 搬入系统。

## B7 双驱动联合仿真

运行上面的 verify_abi_and_build.sh。单次联合场景保留同一套地址空间、三缓冲和计数器，
完成 50 组各 120 帧 Tile4 翻页。每组末尾交回独立 Linear GOP，交替切换 120/60 Hz，
恢复 10-bit 后再由生产者提交 Tile4。每次转换额外处理四次空闲 IRQ。仅睡眠时重置帧计数基准。
第 30–33 帧注入 CCS0 超时、隔离、复位、重绑和重放，逐帧断言原扫描面、背光和新锁存。
第 4093 帧覆盖模拟 GuC 回复环 32768 dword 回绕。第 6000 帧后在亮度渐变第二步请求休眠，
读回 NACK 后回滚到 2048/4095，串行执行熄屏和休眠，拒绝旧帧唤醒，待新帧锁存后恢复背光。

binding 测试逐键核对 XeGraphicsDiag 28 项与 XeFramebufferDiag 51 项正常及失败快照。
属于主机序列化与故障注入证据，尚无内核 IORegistry 发布、实屏无黑帧或真机睡醒证据。

## D3hot 与首帧验收

完整离线门禁中的 `tests/DeepIdle.inc` 在每轮保留两条独立模拟管道，各自最多一笔
在途事务。一条已经写入 PLANE_SURF，一条尚未收到生产者信号，同时有第三方 CCS0 任务。
重复 50 轮，逐轮检查实际 stamp、两个 GuC 槽按序重绑、两侧 DPT 计数及页面引用归零、
旧 fence 拒绝、FRMCOUNT 复位和首个 VBlank 锁存。额外注入卡住的 PMCSR、解码失败、
计算超时、GOP 交还失败和首帧生产者失联。仿真不表示本机有两块内屏。

| 阶段 | 必查证据 | 不通过时的处理 |
|---|---|---|
| 睡前 | 保存两侧 IORegistry 快照、PCI 节点、驱动 UUID、显示 ID、亮度、色彩和翻页计数。确认受信任的 `XePanelStep7D55V1` 已提供链路服务 | 缺所有者就停止，禁止用固定成功值替代 Train 或 FreshLatch |
| 排空 | 最多等 50 ms 收取计算 stamp。关闭翻页入口，等待 GOP 的 SURF 和 SURFLIVE 一致，再取消在途事件。核对 `flip_drains` 增长和 `flip_pending=0` | 回读失败保留 DMA 引用。禁止强制释放或继续切 D3 |
| 入睡 | 双 GT 休眠、GuC 停止、Forcewake 释放后检查 PMCSR 低两位为 3。示例 0x0008 → 0x000B。PME_Status 写 0，保留 PME_Enable | 10 次 1 ms 回读失败后验证回退 D0。保留错误，不能把回退算作深睡 |
| 唤醒 | D3hot → D0 等 10 ms，读回 Memory Decode 与 Bus Master。训练、Forcewake、GuC、槽位、IRQ、CTM、Gamma、新帧与背光全部恢复 | 拒绝旧帧和旧 stamp。未编程的首帧缺生产者信号时在第二个 VBlank 取消。已编程的面必须先确认硬件恢复 |
| 合成 | 同一轮 `sleep_d3hot_count`、`wake_d0_count`、`wake_count`、`wake_first_frames` 各增 1。检查 120 Hz、10-bit、首帧 SURFLIVE、旧 SurfaceID 退休和 WindowServer 日志 | 任一漏翻、黑屏、Display not ready、WATCHDOG 或残余引用立即回滚。单独量测 PC3–PC10，不能从 D3hot 推算驻留率 |

`pm_error` 的 0 表示正常，1 为能力链异常，2 为初态异常，3 为入睡超时，
4 为唤醒或解码失败，5 为回退失败，6 为计算或 DPT 未排空。`flip_cancellations`
统计取消次数，不计入成功锁存。诊断是发布时的快照，需同一启动周期前后对照。
`sleep_wake.ready` 仅表示两侧所读计数符合预期。单份快照无法证明真实时间、设备身份、
链路质量或系统稳定性，`boot_ready` 固定为 false。

## 创建独立 APFS 测试卷前的只读检查

以下命令仅查询。不要复制旧磁盘编号。包生成与签名在上面的离线构建阶段完成。
若需保留供预检的两份审查包，按 README 的 `XE_REVIEW_DIR="$PWD/build"` 方式生成。

1. 在原系统记录版本、根卷、System/Data 卷组、物理存储和默认启动路径。核对备份能恢复，
   一次性救援菜单可选原卷。无救援介质、无解锁凭据或卷身份不清时停止。

   ```sh
   sw_vers -buildVersion
   diskutil info /
   diskutil list external physical
   diskutil apfs list
   diskutil apfs listVolumeGroups
   python3 -B scripts/preflight_tier3_volume.py --stage build/review-1
   ```

2. 在磁盘工具中打开“显示所有设备”，逐层核对外置盘序列号、Physical Store、容器 UUID、
   卷名和可用空间。默认预检仅报告根容器容量。把下面的 diskN 换成当次确认的外置 APFS
   **容器**，再运行创建前检查。默认 80 GiB 是规划阈值，另须满足安装器和快照空间要求。

   ```sh
   diskutil info diskN
   python3 -B scripts/preflight_tier3_volume.py --stage build/review-1 --container diskN
   ```

3. 检查 `dry_run=true`、`offline_ok=true`、`errors={}` 与 `checks.apfs` 的容器、容量及物理盘。
   同盘分区、重复卷名、标识不唯一、空间不足均停止。脚本只检查物理盘是否重叠，外置属性、
   加密解锁、安装器版本及备份须单独核对。未提供目标时不能据此认定可创建。
4. **写入边界**。只有机主另行授权后，才由机主在确认的容器上选择“添加 APFS 卷”，命名
   XeTier3，使用 APFS。禁止抹盘或重新分区。确认摘要仅增加一个卷，内容不符即取消。
   添加后重新查询 `diskutil apfs list` 和 `diskutil info /Volumes/XeTier3`，确认新 UUID、
   名称、挂载点、空间和原卷身份。创建前检查会拒绝已存在的 XeTier3，勿重复创建。
5. 安装前核对完整安装器为 25G342，显示所有目标，只选新卷。安装后重新查询卷组和两个
   卷的 UUID，核对新 System/Data 成对、与原卷无共享、具备恢复入口。未确认前不得部署。
   后续首启及回滚沿用下列清单。只读脚本不会执行添加、安装、挂载、修改引导或重启。

## Tier 3 独立 APFS 卷组首启清单

仅在机主另行授权后执行。当前 ad-hoc 审查包不具备首启资格。任一项缺失即停止。

- [ ] 优先使用独立外置物理盘上的 APFS 容器及完整 25G342 System/Data 卷组，独立 Preboot、
  Recovery 和救援介质。记录 diskutil apfs list、diskutil info /、卷组 UUID、两个卷 UUID、
  物理盘序列号和挂载点。对照主卷，拒绝共享 Data、同名误挂、符号链接或目标为 /。
  断开不必要的数据盘，主卷保持未挂载，禁止写真实 EFI、NVRAM、SSV 或改变安全和电源策略。
- [ ] 备份主卷数据和可启动基线。在不改默认启动盘的情况下，由机主用一次性启动菜单分别验证
  原卷、救援 U 盘和无冲突实验卷均可启动。预演解锁、无内屏救援、外接显示及日志取回。
  记录三次选择路径与耗时。若启动器仍注入竞争驱动或需要改现役引导才能隔离，停止。
- [ ] 保存基线加载表、三个 KC 标识、签名、SHA-256、面板 EDID、亮度和 counters。
  核验 7D55 只有一套匹配者。只在实验卷 Data 的 Library/Extensions 和 Library/GPUBundles
  预备同批双 Kext 和 XeMTLDriver.bundle。要求受支持的签名、审批及目标卷系统管理的 AuxKC。
  禁止直接复制临时集合。核对 BootKC、SystemKC、AuxKC 和实际收录的两个 Mach-O UUID，
  单独核对用户态 bundle 的签名和 UUID。确认测试未更改主卷或默认启动项。
- [ ] 先用 START=0 整对验证收录、拒绝接管与 GOP 救援显示。保持 bundle 和其他变量不变，
  换成 START=1 整对重新核验，再由机主手动一次性选择实验卷。启动后首先复核根卷 UUID、
  kmutil showloaded、IORegistry 父链与日志。任何不符都停止进一步负载。
- [ ] 检查 XeFramebuffer → AGDC → XeFramebufferReady → XeGraphics → XeConnectDisplayV2。
  使用 `ioreg -lw0 -r -c XeGraphics` 和 `ioreg -lw0 -r -c XeFramebuffer` 保存快照。
  XeGraphicsDiag 28 项检查 step/failure、PCI D0、双 GT、GuC、GGTT、IRQ 和 wake_count。
  XeFramebufferDiag 51 项检查 step/failure、graphics_bound、GOP 地址/尺寸/步幅和拒绝原因、EDID、
  pipe_active、vbl_enabled、mode_error、AGDC、link_bpc、rgb444。失败或缺键不签收。
- [ ] 检查 2880×1920、120 Hz、10-bit 链路和扫描面，实测色阶、亮度分档及恢复读数。
  记录 50×120 帧前后 XeCounters，要求零新增漏翻、迟到、未处理色彩、轮询回退及 IRQ 丢失。
  验证 120/60/120、Tile4/Linear、热插拔，再测息屏与唤醒首帧。任何黑帧或背光失控立即回滚。
- [ ] 普通进程冷启 MTLCreateSystemDefaultDevice，核对实际加载的 bundle 路径、UUID 和设备归属。
  依次验证计算、渲染、跨进程 IOSurface、采样和 MRT 逐像素读回。每阶段前后记录 stall、
  hang、missed_irq、dispatch_faults，缺项、异常掩码或计数增长即停。rc018d 缺 dispatch_faults，
  不允许填零。离线编码和原型提交都不能证明系统自动发现或真实 Family2 提交成功。

### 一分钟回滚演练

目标为一分钟内撤离实验启动路径，启动完成耗时另计。黑屏、超时、故障增长或卷身份不符立刻执行。

1. 0–15 秒停止负载，不再重试。若仍可交互，保存最后诊断并正常关机。失去响应按已演练的机主救援流程关机。
2. 15–30 秒确认断电，拔掉独立实验盘，保留已验证的救援介质。禁止热拔正在使用的卷。
3. 30–60 秒由机主手动开机，从一次性菜单选已核对的原卷，失败则进入救援盘。禁止自动重启或修改默认项。
4. 恢复后复核根卷、加载 UUID、显示、亮度和 counters。保留实验盘离线取证，仅在实验盘整体恢复上一版
   双 Kext、bundle 与系统管理集合。未实际演练前不得声称一分钟内恢复桌面。
