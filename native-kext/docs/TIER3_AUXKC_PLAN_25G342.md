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

## 临时集合实验

以下命令独立运行。任一命令非零即表示本次没有通过创建门禁。

```sh
kmutil create --help
python3 -B scripts/check_auxkc.py --create
python3 -B scripts/check_auxkc.py --isolated --diagnose-missing-kdk
```

两次均创建独立临时根，复制 SystemVersion.plist、BootKC、SystemKC 和审查包。
工作目录设为该根。kmutil 会给集合路径加卷前缀，故 -B/-S/-A 使用卷内相对路径。
脚本打印实际命令，其等价形式如下，仅供核对，ROOT 由脚本生成。

```sh
kmutil create --new aux --arch x86_64 --build 25G342 --volume-root "$ROOT" \
  --boot-path System/Library/KernelCollections/BootKernelExtensions.kc \
  --system-path System/Library/KernelCollections/SystemKernelExtensions.kc \
  --auxiliary-path AuxiliaryKernelExtensions.kc \
  --kdk /Library/Developer/KDKs/KDK_26.7.3_25G342.kdk \
  --explicit-only --authentication \
  --bundle-path review/XeFramebuffer.kext --bundle-path review/XeGraphics.kext
```

诊断命令另加 --allow-missing-kdk。它允许在工具未找到匹配 KDK 时尝试构建，
不提供签名、批准或依赖。禁止省略 SystemKC、跳过审批或改动系统安全策略。
脚本仅在创建退出成功、文件非空且 kmutil inspect --show-kext-uuids 与两个
dwarfdump UUID 和 bundle ID 同时一致时接受临时产物，退出即清理。

**25G342 本机结果**　匹配 KDK 可供 ABI 检查。临时根的正常创建报告
Missing Developer Kit。加诊断参数后报告 No binaries or codeless kexts were provided。
kmutil find 显式指定两个审查包时也未列出它们。临时根缺少完整系统卷环境，
尚未分离签名、审批、存储库选择和卷布局各自的影响。没有可签收的 AuxKC。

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
