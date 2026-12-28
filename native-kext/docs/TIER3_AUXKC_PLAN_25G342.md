<!-- SPDX-License-Identifier: MIT -->
# Tier 3 双图形 Kext 的 AuxKC 验证方案

仅适用 FLMH-XX-PCB、8086:7D55、x86_64 Tahoe 25G342。**当前禁止引导。**
本机现役 IntelXeFB 的 AuxKC UUID 对照见 [基线](../README.md)。
双 Kext 需要 SystemKC，BootKC 单独解析无法满足依赖。现役模块的来源不能证明新模块可安装。

## 在 native-kext 目录离线复现

```sh
../hacktion counters
bash scripts/verify_abi_and_build.sh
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
| XeGraphics | 同上及 IOSurface | IOGraphicsFamily、IOAcceleratorFamily2 | 344 / 377 | 358 / 386 |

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

binding 测试逐键核对 XeGraphicsDiag 12 项与 XeFramebufferDiag 27 项正常及失败快照。
属于主机序列化与故障注入证据，尚无内核 IORegistry 发布、实屏无黑帧或真机睡醒证据。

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
  XeGraphicsDiag 12 项检查 step/failure、PCI D0、双 GT、GuC、GGTT、IRQ 和 wake_count。
  XeFramebufferDiag 27 项检查 step/failure、graphics_bound、GOP 地址/尺寸/步幅、EDID、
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
