# MateBook Hackintosh — MateBook 14 (Meteor Lake) Whole-System Native macOS Monorepo

**目标机型**：HUAWEI MateBook 14 2024（`FLMH-XX-PCB`）  
**核心硬件**：Intel Core Ultra 5 125H（4P/8T + 8E 混合架构，32 GB LPDDR5X UMA）· Intel Arc Xe-LPG（`8086:7D55`，7 Xe-cores，Graphics `12.70` / Media `13.00` / Display `14.00`）· 内屏 `EDO142` `2880×1920 @ 120 Hz` Retina OLED（原生 eDP DPCD 背光）· Intel AX201 Wi-Fi 6 / BT · Realtek ALC256 + ACE 1.5 · INTC1083 GPIO 精准触控板 · WD SN740 NVMe  
**系统基线**：macOS 26.7.3 Tahoe（`25G342`，`xnu-12377.161.15.701.48~2/RELEASE_X86_64`）

---

## 1. 工程哲学与全新双主线架构

本仓库遵循 **「整机原生白果第一性原理（Zero-Compromise Whole-System Native Mac Parity）」**（完整规范见 [AGENTS.md](AGENTS.md)）：彻底抛弃历史项目的补丁堆叠与元脚本包袱，以 [`sqlsec/Snapdragon-Hackintosh`](https://github.com/sqlsec/Snapdragon-Hackintosh) 的裸机原生工程纯度为参照，并在 **120 Hz 双节拍硬件 VBlank 追踪（$R_{\text{scan}}$ / $R_{\text{flip}}$）、提交阶段主动帧交换保底频点（`XeMtlSwapLease`）、零固件二进制入库 ACPI 与自包含 21 项像素契约评测** 上更进一步。

```text
matebook-hackintosh/
├── AGENTS.md                        # 全工作区最高工程宪法、安全红线与双 Agent 协作协议
├── LICENSE                          # 多组件许可证声明（BSD-2-Clause / MIT / PolyForm-Noncommercial / 上游补丁）
├── README.md                        # 整机下一代原生架构总览、实测基线与闭环路线（本文件）
├── hacktion                         # 统一只读状态、120 Hz 六层门禁、跨模块离线验证与原生基准 CLI
├── fastbuild                        # APFS st_dev-st_ino flock 并发互斥保护的 clang-cache 快速构建包装器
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

所有命令默认**纯只读 / `/tmp` 临时目录隔离**，绝不隐式修改 `/Library`、EFI、NVRAM 或电源策略：

```bash
# 1. 一屏查看整机运行态身份、已加载 vs 磁盘 UUID 漂移、120 Hz FrameTrace/零拷贝/SLPC 与传感器快照
./hacktion status

# 2. 运行纯净版 120 Hz 六层流畅度 + 六大原生白果标尺门禁（支持 --mode signoff 与 --evidence 验收）
./hacktion gate --quick
./hacktion gate --mode signoff

# 3. 跨新双仓执行全量离线验证（ACPI iasl/acpiexec、OpenCore ocvalidate、FLMHPlatform 编译、8 项 IntelXe C++/ObjC 单测、零二进制卫生检查）
./hacktion check

# 4. 运行原生白果基准测试套件（scheduler / memory / pixel / audio / display / all）
./hacktion bench pixel            # 自包含 21 项 Metal + CoreImage + CARenderer 像素回归
./hacktion bench memory           # CPU LPDDR5X 多线程带宽 + Metal vec4 UMA 带宽 & 9-tap 毛玻璃吞吐
./hacktion bench scheduler        # 4P/8T + 8E 隔离线程落核驻留率与 UI IPC 唤醒 P99
./hacktion bench audio            # CoreAudio 实时回调周期抖动与零 overload 校验
./hacktion bench display --gui    # 弹出真实 NSWindow + NSVisualEffectView 120 Hz 毛玻璃轨迹压测窗口

# 5. 使用带并发锁的 clang-cache (CAS) 离线快速构建驱动
./hacktion build --only all --output /tmp/xe-build
```

---

## 3. 本机实测基线与六大原生标尺状态（2026-12-23）

> 严格遵循证据分层：**离线结果**（编译/单测/静态验证）、**本机实测**（当前 `25G342` 实时运行内核采集）与 **白果原生对照**（缺实机对照项诚实标明缺口）。

### 本机核心微基准实测（`matebook14-native/tools/perf-suite/`）

| 评测项 | 本机实测结果（`25G342` 当前运行内核） | 原生诊断结论 |
|---|---|---|
| **Metal / CoreImage / CARenderer 像素契约** | **`21 / 21 PASS`** | 渐变、多纹理、R8 mip、三角形、Threadgroup 共享内存、FP16、高斯模糊与 `IOSurface` 读写零像素偏差 |
| **CPU LPDDR5X UMA 内存带宽（`cpu_mem_bw`）** | Read **`49.06 GB/s`** · Triad **`38.01 GB/s`** · Copy **`36.29 GB/s`** · Write **`31.93 GB/s`** | 跨缓存大工作集实测基线已建立，供后续 SoC/内存频点与核间并发调优对照 |
| **GPU Metal UMA 带宽与毛玻璃吞吐（`gpu_uma_bw`）** | `vec4` **`17.53 GB/s`** · 9-tap 模糊 **`0.531 Gpixel/s`** · `IOSurface` 往返 **`2,162.7 µs`** | **直接暴露出当前运行旧内核未开 E1 (`surfvram=0`) 的 `2.16 ms` 跨表面往返开销**，部署新栈 + 开启 `intelxe_surfvram=2` 后重点验收该项跃升 |
| **异构 CPU UI 唤醒延迟（`scheduler_qos_bench`）** | UI IPC 往返 **P99 `20.20 µs`** | 唤醒响应达微秒级；`lab-ui-pcore` 实验槽已就绪，用于消除 `-hctput` 后台溢出对持续计算型 UI 线程的 P 核抢占 |
| **CoreAudio 实时音频稳定性（`coreaudio_rt_probe`）** | 周期抖动 **P99 `58.41 µs`** · 迟到 **`0`** · Overload **`0`** | 实时音频链路干净稳定 |
| **后台系统守护进程卫生** | `PerfPowerServices=0.0%` · `coreaudiod=0.0%` · `airportd=0.0%` · `bluetoothd=0.0%` | 零后台异常重试偷算力 |

---

## 4. 通往 120 Hz 果冻级丝滑的下一步授权部署闭环

当前所有源码级修复与新架构（`IntelXeFrameTrace`、`XeMtlSwapLease`、VBlank 相位 seqlock、Tile4 动态重查、`NMXAccel` 滚动窗口与等待来源归因、`FLMHPlatform 1.0.0`、`matebook14-native` 评测套件）均已完成离线编译与单元测试验证。当前运行内核仍为部署前旧二进制（`IntelXeFB` UUID 漂移且 `surfvram=0`）：

1. **备份与授权部署新驱动栈**：在核验 APFS 快照与独立 U 盘/EFI 备份后，经机主授权部署最新编译的 `IntelXe.kext`、`IntelXeFB.kext`、`NMXAccel.kext`、`NMXAGDC.kext`、`NVMTLDriver.bundle` 与 `FLMHPlatform.kext`。
2. **单变量开启 Wave E1 + E2 全链路零拷贝与 `lab-ui-pcore`**：在独立实验引导项启用 `intelxe_surfvram=2` 并对比移除 `-hctput`，重启后运行 `./hacktion status` 与 `./hacktion bench display --gui`（3 轮 × 30s），验收 `R_flip (dhw==1) >= 99.9%`、`direct_scanout=true`、`IOSurface` 往返降至亚毫秒以及 `mark` 77 ms 长尾归零。
3. **补齐同场白果 120 Hz ProMotion 对照样本**：按 [matebook14-native/docs/benchmarks.md](matebook14-native/docs/benchmarks.md) 协议导入真白果对照 JSON，完成最终 `--mode signoff` 全绿签收。
