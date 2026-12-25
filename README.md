# MateBook Hackintosh — MateBook 14 (Meteor Lake) Whole-System Native macOS Monorepo

**目标机型**：HUAWEI MateBook 14 2024（`FLMH-XX-PCB`）  
**核心硬件**：Intel Core Ultra 5 125H（4P/8T + 8E 混合架构，32 GB LPDDR5X UMA）· Intel Arc Xe-LPG（`8086:7D55`，7 Xe-cores，Graphics `12.70` / Media `13.00` / Display `14.00`）· 内屏 `EDO142` `2880×1920 @ 120 Hz` Retina OLED（原生 eDP DPCD 背光）· Intel AX201 Wi-Fi 6 / BT · Realtek ALC256 + ACE 1.5 · INTC1083 GPIO 精准触控板 · WD SN740 NVMe  
**系统基线**：macOS 26.7.3 Tahoe（`25G342`，`xnu-12377.161.15.701.48~2/RELEASE_X86_64`）

---

## 1. 工程哲学与全新双主线架构

本仓库遵循 **「整机原生白果第一性原理（Zero-Compromise Whole-System Native Mac Parity）」**（完整规范见 [AGENTS.md](AGENTS.md)）：彻底抛弃历史项目的补丁堆叠与元脚本包袱，以 [`sqlsec/Snapdragon-Hackintosh`](https://github.com/sqlsec/Snapdragon-Hackintosh) 的裸机原生工程纯度为参照，并在 **120 Hz 双节拍硬件 VBlank 追踪（$R_{\text{scan}}$ / $R_{\text{flip}}$）、提交阶段主动帧交换保底频点（`XeMtlSwapLease`）、零固件二进制入库 ACPI 与自包含 21 项像素契约评测** 上更进一步。

```text
matebook-hackintosh/
├── .github/                         # GitHub Actions CI / CodeQL / Release / Toolchain 缓存工作流与复合 Action
├── AGENTS.md                        # 全工作区最高工程宪法、安全红线与双 Agent 协作协议
├── LICENSE                          # 多组件许可证声明（BSD-2-Clause / MIT / PolyForm-Noncommercial / 上游补丁）
├── README.md                        # 整机下一代原生架构总览、实测基线与闭环路线（本文件）
├── hacktion                         # 统一只读状态、120 Hz 六层门禁、跨模块离线验证、热注入与原生基准 CLI
├── fastbuild                        # APFS st_dev-st_ino flock 并发互斥保护的 clang-cache 快速构建包装器
├── scripts/                         # 本地研发辅助脚本（如 install-hooks.sh 安装 <2s pre-push 护栏）
├── intelxe-mtl/                     # [核心模块 1] 原生 Intel Xe GPU/Display 14/NMXAccel/NVMTL/Mesa ANV/VideoToolbox
└── matebook14-native/               # [核心模块 2] 零包袱净树整机平台、FLMHPlatform 1.0、全源码 ACPI 与 120 Hz 评测套件
```

### 对标 `Snapdragon-Hackintosh` 与淘汰旧架构的核心进化对照

| 关键维度 | 旧仓历史做法（已退役） | `Snapdragon-Hackintosh` 参考 | 我们新一代架构（`intelxe-mtl` + `matebook14-native`） |
|---|---|---|---|
| **零拷贝直扫与背光** | FreeBSD `i915`/`XeGfx` 胶水 + `selfsnap` 拷贝 + 遗留 `SSDT-PNLF` 假背光设备 | Adreno UBWC 4.0 压缩表面直绑 DPU | Display 14 原生 **Tile4 + DPT 直扫 + 原子水位线**；`IntelXeFB` 直接通过 eDP DPCD `0x340/0x354` 发布原生 `IntelXePanelParameters` 亮度，**彻底剔除 `PNLF`** |
| **GPU 交互升频策略** | 被动等 VBlank 迟到 2 次才升频，且 `400 ms` 空闲租约在顺滑拖窗中途到期塌陷回 RPn | `X1EGpuDcvsPolicy` `swapFloorOpp` 每次交换续期 `120 ms` + `50 ms` 唤醒 | **`XeMtlSwapLease`**：在 MTL 有效交换路径替代旧 400 ms idle 租约，`WindowServer` 提交阶段即前移触发 **`45 ms` 唤醒**，每次有效显示翻页续租 **`120 ms` 交互保底频点**，静止 `120 ms` 即刻释放回 RPn（BMG 独显运行态升频/扫描决策隔离不变） |
| **硬件级逐帧可观测性** | 仅靠应用层回调 FPS 或聚合平均值，无法区分合成慢、等待慢与翻页丢拍 | `X1EFrameTrace` 记录 `hw_frame` `dhw==1` | **`IntelXeFrameTrace`**（256 槽无锁 seqlock 环）**双节拍分离统计**：$R_{\text{scan}}$（硬件 VBlank 连续率）与 $R_{\text{flip}}$（新画面逐帧 `dhw==1` 锁相率，杜绝静止桌面虚高），并分离 `present` 与 `other` 等待峰值 |
| **板级代码与仓库纯度** | 5,700+ 行元脚本、硬编码切片守卫与 487 KB 厂商二进制 `DSDT.aml` 入库 | 零固件入库，纯源码驱动与独立 `perf-suite/` | **`matebook14-native` 零二进制入库派生净树**（`verify.py` 强制拦截任何 `.aml/.bin/.efi/\0`；板级 ACPI/HWP/SMC 与补丁保留原始版权做去包袱派生整理，评测与编排全新编写；`FLMHPlatform 1.0.0` 默认跑宿主算术单测、配置 SDK 环境变量后完整链接 kext） |
| **120 Hz 与像素门禁** | 宽松帧率区间、无独立像素确定性回归 | 90 Hz 毛玻璃拖窗 + 外部 M1 Max golden `21/21` 像素对比 | **120 Hz (`8.333 ms`) `native_window_drag`**（`NSVisualEffectView` 毛玻璃联动内核 `frame_trace`）+ **自包含解析参考 `21/21` Metal/CoreImage/CARenderer 像素契约** |

---

## 2. 常用统一命令（`./hacktion`）

状态查询只读，离线验证和探针运行可创建临时目录。部分命令会保留本地文件，均不隐式修改 `/Library`、EFI、NVRAM 或电源策略。

- `hacktion bench` 在 `.devtools/bench-bin` 缓存编译后的探针。
- `hacktion build` 默认输出到 `.devtools/build`，可用 `--output` 指定独立目录。`fastbuild` 使用 `.devtools/cas` 缓存编译结果（可通过 `LLVM_CACHE_CAS_PATH` 覆盖），在 `.devtools/.locks` 写入并发锁文件。
- 显式指定的报告、导出文件和构建产物保存在对应目标路径。

```bash
# 1. 一屏查看整机运行态身份、已加载 vs 磁盘 UUID 漂移、120 Hz FrameTrace/零拷贝/SLPC 与传感器快照
./hacktion status
./hacktion drift                  # 只读检查遗留服务、显示与 kext 版本漂移

# 2. 运行纯净版 120 Hz 六层流畅度 + 六大原生白果标尺门禁（支持 --fast / --offline / --live / --mode signoff）
./hacktion gate --fast
./hacktion gate --quick
./hacktion gate --mode signoff

# 3. 增量/全量宿主单测与跨模块离线验证
./hacktion test --changed         # <1s 仅跑受 git 改动影响的宿主单测与 Python 单测
./hacktion test --all --asan      # 全量宿主 C/C++/ObjC 单测（ASAN + UBSan）
./hacktion check                  # 跨双主线模块离线验证（ACPI iasl/acpiexec、ocvalidate、FLMHPlatform、核心 IntelXe/NMX/NVMTL 宿主单测、零二进制检查）

# 4. 运行原生白果基准测试套件（scheduler / qos / memory / pixel / audio / display / startup / all）
./hacktion bench pixel            # 自包含 21 项 Metal + CoreImage + CARenderer 像素回归
./hacktion bench memory           # CPU LPDDR5X 多线程带宽 + Metal vec4 UMA 带宽 & 9-tap 毛玻璃吞吐
./hacktion bench scheduler        # 4P/8T + 8E 隔离线程落核驻留率与 UI IPC 唤醒 P99（qos 为快速子项）
./hacktion bench audio            # CoreAudio 实时回调周期抖动与零 overload 校验
./hacktion bench display --gui    # 弹出真实 NSWindow + NSVisualEffectView 120 Hz 毛玻璃轨迹压测窗口
./hacktion bench startup --gui    # Metal 冷启动首帧探针（需 --gui）

# 5. 端云双引擎快速构建、零重启热注入与本地护栏
./hacktion build --only all --output /tmp/xe-build
./hacktion run --plugin auto -- <cmd>   # 进程级 DYLD 热注入测试 NVMTLDriver.bundle（0 sudo / 0 重启）
./hacktion bootstrap --from-github      # 从滚动 Release toolchain-cache 拉取预编译翻译器与 SDK
./hacktion pull-ci --pr <PR_NUM>        # 下载并 SHA-256 校验云端 CI 构建的 kexts + userspace 产包
./scripts/install-hooks.sh              # 可选：安装 <2s 本地 pre-push 护栏（--uninstall 卸载）
```

### Agent 开发与独立对照

| 目的 | 入口 | 证据范围 |
|---|---|---|
| 系统 CTS 与物理测试缺口 | `hacktion cts` | 汇总系统 CTS 证据与缺失物理验证项 |
| 混合负载音频与 UI 共存压测 | `hacktion coexist` | CPU / 磁盘压力下实测 CoreAudio 与 UI 响应 |
| 从虚拟机取回原始样本 | [baseline collect / pack / report / compare](matebook14-native/docs/baseline.md) | 同一组探针可在本机和 Grok Build 独立运行。虚拟机不参与整机签收 |
| 定位一次长帧 | [gate --live 与 trace --summary](matebook14-native/docs/frame-timeline.md) | 逐帧记录唤醒、取 drawable、提交、GPU 执行和呈现回调，内核计数按测试窗口关联 |
| 验证改动收益 | [experiment run / compare / bisect](matebook14-native/docs/experiment.md) | 本机交替 A/B、配对统计与历史回归区间 |
| 检索平台和开发资料 | [refs inventory / find / compdb](matebook14-native/docs/references.md) | 整机源码、系统头文件、KDK 与 clangd 编译数据库 |
| 核验整机结论 | [gate --mode signoff --evidence](matebook14-native/docs/benchmarks.md) | 区分通过、失败、缺采样和不可比，必须核验物理白果来源 |

`gate --quick` 的退出码 0 表示完成诊断。自动化应读取 `status`、`checks` 和 `signoff`。
`gate --live` 会打开窗口和记录 Instruments 轨迹。它与六层门禁独立，不能代替整机签收。

---

## 3. 本机实测基线与六大原生标尺状态（2026-12-23）

**本机实测（25G342）**。已启用 `intelxe_surfvram=2` 和 Tile4 DPT，加载 `FLMHPlatform 1.0.0`。已部署的 `NVMTLDriver.bundle` UUID 为 `7A8CAABB-0E2C-3F5E-AFF3-A2F50C77CBD2`，`IntelXeFB.kext` UUID 为 `61017F14-AA88-3444-BA8E-410AC851F8FD`。USB 与内置 OC_ESP 的引导、背光和 EC 验证范围见[板级实测记录](matebook14-native/docs/architecture.md)。

| 测试 | 本机结果 |
|---|---|
| `metal_pixel_regression` | **21 / 21 PASS** |
| `gpu_uma_bw` | `surface_roundtrip_us = 796.3 µs`，较优化前的 1,622.5 µs 降低 **50.9%**。另做 75 对交错测试，往返中位数为 817.4 µs，`full` 中位数为 565.9 µs |
| `gpu_uma_bw` 吞吐 | `glass9 = 1.005 Gpixel/s`，`vec4 = 32.52 GB/s` |
| `./hacktion bench display --gui`（120 Hz Liquid Glass 拖窗） | 平均 119.01 FPS，帧间隔 p50 为 8.332 ms，p95 为 8.402 ms，`over_16.67ms = 0.28%` |
| 同轮显示计数 | `mark over_8333us = 0`，`underruns = 0`，`plane_faults = 0` |

往返耗时不能单独证明跨进程直扫。`mark` 与拖窗帧间隔的统计范围不同，拖窗仍有长帧。

### 既有本机记录（未随本轮图形测试复测）

| 评测项 | 本机结果 | 采样说明 |
|---|---|---|
| **CPU LPDDR5X UMA 内存带宽（`cpu_mem_bw`）** | Read **`49.06 GB/s`** · Triad **`38.01 GB/s`** · Copy **`36.29 GB/s`** · Write **`31.93 GB/s`** | 跨缓存大工作集 |
| **异构 CPU UI 唤醒延迟（`scheduler_qos_bench`）** | UI IPC 往返 **P99 `20.20 µs`** | UI IPC 往返 |
| **CoreAudio 实时音频稳定性（`coreaudio_rt_probe`）** | 周期抖动 **P99 `58.41 µs`** · 迟到 **`0`** · Overload **`0`** | 本次采样窗口 |
| **后台系统守护进程卫生** | `PerfPowerServices=0.0%` · `coreaudiod=0.0%` · `airportd=0.0%` · `bluetoothd=0.0%` | 进程 CPU 占用快照 |

**离线验证**覆盖源码、链接、配置结构和宿主测试，无法验证启动与唤醒。**白果对照缺口**仍为同场 Apple Silicon ProMotion 120 Hz 实机数据，当前结果不足以签收整机原生对等。

## 4. 下一步验证

1. **AppleACPIEC** 关闭补丁后已通过冷启动和桌面检查。补测交流电插拔、电池放电、开合盖与多轮睡眠唤醒，完成对照前保留模板原状。
2. **深睡眠** 仅在独立实验 U 盘验证 `lab-s0ix`，记录低功耗驻留和唤醒后显示、输入、网络与传感器恢复情况。
3. **内核时延** 在 `xe_core.cpp` 分别追踪 `umaSurfaceCopy` 约 1 ms 的耗时、约 143 µs 的唤醒延迟及 `nophase` 样本，核对其与拖窗长帧的关联。
4. **原生对照** 按[评测协议](matebook14-native/docs/benchmarks.md)采集同场 Apple Silicon ProMotion 120 Hz JSON，再运行 `--mode signoff` 核对差距。
