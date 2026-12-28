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

脚本拒绝 root，核对系统 build、kmutil 参数、包所有者、链接、SHA-256 和两个签名。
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

## B7 临时集合实验（25G342 实测）

**创建失败，禁止引导。** 在 native-kext 目录运行。脚本拒绝 root，创建模式失败时返回非零。

```sh
kmutil create --help
kmutil inspect --help
python3 -B scripts/check_auxkc.py --isolated --create
python3 -B scripts/check_auxkc.py --isolated --diagnose-missing-kdk
```

第一条 Python 命令在 /tmp 内新建 0700 目录，复制 SystemVersion.plist、两个系统 KC
和审查包，使用 cp -cR 将完整 KDK 克隆至卷内同名路径，逐字节核对 kernel。
第二条保留无卷内 KDK 的对照，只加 --allow-missing-kdk。两者在退出时清理临时根。
25G342 使用 --auxiliary-path 指定输出和检查对象。以下为第一条命令在临时根内的等价调用，
ROOT 由脚本生成。/tmp 在日志中解析为 /private/tmp。

```sh
kmutil create --new aux --arch x86_64 --build 25G342 --volume-root "$ROOT" \
  --boot-path System/Library/KernelCollections/BootKernelExtensions.kc \
  --system-path System/Library/KernelCollections/SystemKernelExtensions.kc \
  --auxiliary-path AuxiliaryKernelCollection.kc \
  --kdk /Library/Developer/KDKs/KDK_26.7.3_25G342.kdk \
  --explicit-only --authentication \
  --bundle-path review/XeFramebuffer.kext --bundle-path review/XeGraphics.kext
kmutil inspect --auxiliary-path "$ROOT/AuxiliaryKernelCollection.kc" --show-kext-uuids
```

### 两个独立的失败阶段

1. 只有宿主 KDK 时，即使指定 --kdk 和 --kernel，也报
   `Missing Developer Kit: As of macOS 13.0, you will need to install a KDK matching your build 25G342 to rebuild kernel collections.`
   把 KDK 放入临时卷的 Library/Developer/KDKs 后，不加 --allow-missing-kdk 即可进入扩展验证。
   日志中实际搜索的 Extensions 位于临时卷的 KDK 内。
2. --repository 配合两个 --bundle-identifier 的实验仍然没有收录二进制。
   显式 --bundle-path 可以在日志中逐包追踪。两个包都已找到，均在文件所有权验证时被拒。
   以下为关键输出，省略时间和临时目录随机后缀。

```text
Error occurred while building a collection: No binaries or codeless kexts were provided
Warning: com.apple.driver.KextExcludeList was not found!
Validation Error: Filesystem error: Invalid ownership (501:0) should be (0:0) on $ROOT/review/XeGraphics.kext
Validation Error: Filesystem error: Invalid ownership (501:0) should be (0:0) on $ROOT/review/XeFramebuffer.kext
```

2026-12-28 最终 START=1 包实测，完整 KDK 与缺失 KDK 对照分别为 PID 25131、25068。
两次 create 都返回 31，均未生成文件，脚本均退出 1。以下 UUID 来自输入包的 dwarfdump。

```text
create pid=25131 exit=31 bytes=0
org.hacktion.XeFramebuffer E31DFA5D-04DC-3274-A372-42B7670C305B inspect matches 0
org.hacktion.XeGraphics ABBE0A99-4637-3CE2-B08D-4BA99EB16679 inspect matches 0
inspect exit=0 UUIDs=0/2
```

脚本用本次 create 的 PID 和临时目录筛选统一日志。复核时将 PID 替换为当次输出值。

```sh
/usr/bin/log show --last 4m --style compact --predicate \
  "processIdentifier == $PID AND process == 'kmutil' AND eventMessage CONTAINS 'Invalid ownership'"
```

普通用户创建的副本无法满足这里的 root:wheel 要求。没有更改属主、跳过审批或写入宿主系统目录。
该错误已足以阻断本次验证，无法断言满足属主要求后授权、签名及链接一定通过。
缺失文件时 inspect 仍可返回 0，因此同时要求 create 成功、文件非空、inspect 成功，
且每个精确 Bundle ID 和对应输入 Mach-O UUID 在同一行唯一匹配。
输入文件的 _kmod_info、start/stop、__mod_init_func 和逐符号解析仅证明离线输入契约。
本次没有可用于检查依赖、入口点和实际重定位的 AuxKC。

## B7 双驱动联合仿真

运行上面的 verify_abi_and_build.sh。单次联合场景保留同一套地址空间、三缓冲和计数器，
完成 50 组各 120 帧 Tile4 翻页。每组末尾交回独立 Linear GOP，交替切换 120/60 Hz，
恢复 10-bit 后再由生产者提交 Tile4。每次转换额外处理四次空闲 IRQ。仅睡眠时重置帧计数基准。
第 30–33 帧注入 CCS0 超时、隔离、复位、重绑和重放，逐帧断言原扫描面、背光和新锁存。
第 4093 帧覆盖模拟 GuC 回复环 32768 dword 回绕。第 6000 帧后在亮度渐变第二步请求休眠，
读回 NACK 后回滚到 2048/4095，串行执行熄屏和休眠，拒绝旧帧唤醒，待新帧锁存后恢复背光。

binding 测试逐键核对 XeGraphicsDiag 12 项与 XeFramebufferDiag 27 项正常及失败快照。
属于主机序列化与故障注入证据，尚无内核 IORegistry 发布、实屏无黑帧或真机睡醒证据。

## 后续独立卷验证与回滚

1. 另行授权后，使用独立 APFS 卷组和单独救援 U 盘。先验证救援盘能启动、解锁并识别
   实验卷 UUID。保留原机已知可启动卷及备份，记录系统 build、KC UUID、签名、两个
   Kext 的哈希与加载列表。无法区分卷、无救援路径或系统封印异常即停止。
2. 仅在实验卷准备无冲突的 PCI 匹配基线，原图形驱动不得争用同一设备。先确认该基线
   能启动并有救援显示。通过受支持的签名、机主审批与系统管理的 AuxKC 流程验证
   START=0 配对。当前审查包不具备此资格。不得写在用系统、EFI、NVRAM 或 SSV。
3. 核对目标卷的 Boot/System/Aux 三个集合 UUID、目标包 UUID 与加载日志。
   START=0 只核验集合收录及拒绝接管。保留同一系统、面板、引导和电源配置，
   下一轮唯一变量为整对同版本 START=1。每轮由机主手动启动，禁止自动重启。
4. 逐级核对匹配顺序、GOP 一致、亮度回读、Tile4 锁存、跨进程像素、120 Hz 帧节奏、
   故障计数与睡醒。黑屏、GPU 超时、亮度不可恢复或 UUID 不符立即停止。
   从救援盘选择已验证的原卷。仅在实验卷恢复整对上一版与对应的系统管理集合，
   再次核对 UUID、签名、加载列表及基线计数。禁止混用两个阶段的单个 Kext。
