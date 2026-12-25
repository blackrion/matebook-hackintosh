# MateBook Hackintosh — MateBook 14 (Meteor Lake) Whole-System Native macOS Monorepo

**目标机型**：HUAWEI MateBook 14 2024（`FLMH-XX-PCB`）  
**核心硬件**：Intel Core Ultra 5 125H（4P/8T + 8E 混合架构，32 GB LPDDR5X UMA）· Intel Arc Xe-LPG（`8086:7D55`，7 Xe-cores，Graphics `12.70` / Media `13.00` / Display `14.00`）· 内屏 `EDO142` `2880×1920 @ 120 Hz` 10-bit Retina OLED（原生 eDP DPCD 背光）· Intel AX201 Wi-Fi 6 / BT · Realtek ALC256 + ACE 1.5 · INTC1083 GPIO 精准触控板 · WD SN740 NVMe  
**系统基线**：macOS 26.7.3 Tahoe（`25G342`，`xnu-12377.161.15.701.48~2/RELEASE_X86_64`，本机配齐同版 `KDK_26.7.3_25G342.kdk`）

---

## 1. 工程哲学与双主线架构

本仓库遵循 **「整机原生白果第一性原理（Zero-Compromise Whole-System Native Mac Parity）」** 与 **四源真值对齐法**（本机 KDK 原厂契约 + Notion 硬件研究库 + 原生框架/`Snapdragon-Hackintosh` 参照 + 真实运行期底层计数器门禁），完整规范见精简宪法 [AGENTS.md](AGENTS.md) 及按需拆分文档 [docs/agents/WORKFLOW.md](docs/agents/WORKFLOW.md)、[docs/agents/ORCHESTRATION.md](docs/agents/ORCHESTRATION.md)。

```text
matebook-hackintosh/
├── .github/                         # GitHub Actions CI / CodeQL / Release / Toolchain 缓存工作流与 PR 模板
├── AGENTS.md                        # 全工作区精简最高宪法、四源对齐闭环与安全红线
├── docs/agents/                     # 按需查阅：WORKFLOW.md（构建/CI/攒批重启）与 ORCHESTRATION.md（多模型编排/审校）
├── LICENSE                          # 多组件许可证声明（BSD-2-Clause / MIT / PolyForm-Noncommercial / 上游补丁）
├── README.md                        # 整机原生架构总览、实测演进与主线规划（本文件）
├── hacktion                         # 统一只读状态、120 Hz 六层门禁、EDID/色彩审计、离线验证、热注入与基准 CLI
├── fastbuild                        # APFS st_dev-st_ino flock 并发互斥保护的 clang-cache 快速构建包装器
├── scripts/                         # 本地研发辅助脚本（如 install-hooks.sh 安装 <2s pre-push 护栏）
├── intelxe-mtl/                     # [核心模块 1] 原生 Intel Xe GPU/Display 14/NMXAccel/NVMTL/Mesa ANV/VideoToolbox
└── matebook14-native/               # [核心模块 2] 零包袱净树整机平台、FLMHPlatform 1.0、全源码 ACPI 与 120 Hz 评测套件
```

### 对标 `Snapdragon-Hackintosh` 与淘汰旧架构的核心进化对照

| 关键维度 | 旧仓历史做法（已退役） | `Snapdragon-Hackintosh` 参考 | 本仓双主线架构（`intelxe-mtl` + `matebook14-native`） |
|---|---|---|---|
| **零拷贝直扫与背光** | FreeBSD `i915`/`XeGfx` 胶水 + `selfsnap` 拷贝 + 遗留 `SSDT-PNLF` | Adreno UBWC 4.0 直绑 DPU | Display 14 原生 **Tile4 + DPT 直扫 + 原子水位线**；`IntelXeFB` 经 eDP DPCD `0x340/0x354` 发布原生亮度，**剔除 `PNLF`**；已合入 DMC v2.23、HDR 与 10-bpc eDP 直出路径 |
| **GPU 交互升频策略** | 被动等 VBlank 迟到 2 次才升频，400 ms 空闲租约中途塌陷 | `X1EGpuDcvsPolicy` 120 ms 续期 + 50 ms 唤醒 | **`XeMtlSwapLease`**：提交阶段前移 45 ms 唤醒 + 每次翻页续租 120 ms，静止即释放（BMG 路径模块化隔离零回归） |
| **硬件级逐帧观测** | 仅靠应用层回调 FPS，无法区分合成慢、等待慢与翻页丢拍 | `X1EFrameTrace` `hw_frame` `dhw==1` | **`IntelXeFrameTrace`**（256 槽无锁 seqlock 环）分离 $R_{\text{scan}}$ / $R_{\text{flip}}$ 与 `present`/`other` 等待峰值，联动 `nmxaccel_present_window` |
| **板级代码与仓库纯度** | 5,700+ 行元脚本 + 487 KB 二进制 `DSDT.aml` 入库 | 零固件入库，纯源码驱动与独立 `perf-suite/` | **`matebook14-native` 零二进制入库净树**（`verify.py` 拦截 `.aml/.bin/.efi/\0`）；`FLMHPlatform 1.0.0` 全宿主单测 + 0-stale SMC 原子快照 + 硬件 C-state 直读 |
| **120 Hz 与像素门禁** | 宽松帧率区间、无像素确定性回归 | 90 Hz 毛玻璃拖窗 + M1 Max golden `21/21` | **120 Hz (`8.333 ms`) `native_window_drag`** + **自包含 `21/21` Metal/CoreImage/CARenderer 像素契约** + **EDID/ICC v4.3 色彩核验** |

---

## 2. 常用统一命令（`./hacktion`）

状态查询只读，离线验证和探针运行可创建临时目录，均不隐式修改 `/Library`、EFI、NVRAM 或电源策略。

- `hacktion bench` 在 `.devtools/bench-bin` 缓存编译后的探针。
- `hacktion build` 默认输出到 `.devtools/build`，并行构建请用 `--output` 或 `FASTBUILD_AUTO_OUT=1` 隔离；`fastbuild` 共享 `.devtools/cas` 并在 `.devtools/.locks` 维护并发锁。

```bash
# 1. 一屏查看整机运行态身份、UUID 漂移、6 大真实底层计数器、色彩与传感器快照
./hacktion counters               # <0.2s 6 行真实运行期底层计数器红黑榜（支持 --json / --save / --diff）
./hacktion status
./hacktion drift                  # 只读检查遗留服务、显示与 kext 版本漂移
./hacktion edid                   # 核验 eDP 10-bit/色彩链路与 ICC 匹配（支持 --generate-icc）

# 2. 运行 120 Hz 六层流畅度 + 六大原生白果标尺门禁（支持 --fast / --quick / --offline / --live / --mode signoff）
./hacktion gate --fast
./hacktion gate --quick
./hacktion gate --mode signoff

# 3. 增量/全量宿主单测与跨模块离线验证
./hacktion test --changed         # <1s 仅跑受 git 改动影响的宿主单测与 Python 单测
./hacktion test --all --asan      # 全量宿主 C/C++/ObjC 单测（ASAN + UBSan）
./hacktion check                  # 跨双主线模块离线验证（ACPI/ocvalidate/FLMHPlatform/核心 IntelXe+NMX+NVMTL 单测/零二进制检查）

# 4. 原生白果基准套件（scheduler / qos / memory / pixel / audio / display / startup / all）
./hacktion bench pixel            # 自包含 21 项 Metal + CoreImage + CARenderer 像素回归
./hacktion bench memory           # CPU LPDDR5X 带宽 + Metal vec4 UMA 带宽 & 9-tap 毛玻璃吞吐
./hacktion bench scheduler        # 4P/8T + 8E 落核驻留率与 UI IPC 唤醒 P99
./hacktion bench audio            # CoreAudio 实时回调抖动与零 overload 校验
./hacktion bench display --gui    # 真实 NSWindow + NSVisualEffectView 120 Hz 毛玻璃压测
./hacktion bench startup --gui    # Metal 冷启动首帧探针

# 5. 端云双引擎构建、热注入与 CI 产物拉取
./hacktion build --only all --output /tmp/xe-build
./hacktion run --plugin auto -- <cmd>   # 进程级 DYLD 热注入验证 NVMTLDriver.bundle（0 sudo / 0 重启）
./hacktion bootstrap --from-github      # 从 toolchain-cache 拉取预编译翻译器与 SDK
./hacktion pull-ci --pr <PR_NUM>        # 下载并 SHA-256 校验云端 CI 构建产物
./scripts/install-hooks.sh              # 可选：安装 <2s 本地 pre-push 护栏
```

### 专项评测与真值工具索引

| 目的 | 入口 | 说明 |
|---|---|---|
| 系统 CTS 与物理缺口 | `./hacktion cts` | 汇总 MPS/Vision/IO CTS 与缺失物理项 |
| 混合负载音频与 UI 共存 | `./hacktion coexist` | 压力下实测 CoreAudio 与 4P+8E 放置 |
| 本地 KDK / 源码检索 | [references.md](matebook14-native/docs/references.md) | 定位本机 `KDK_26.7.3_25G342.kdk`、SDK 与 clangd compdb |
| 长帧定位与时间线 | [frame-timeline.md](matebook14-native/docs/frame-timeline.md) | 逐帧追踪唤醒、drawable、提交、GPU 与呈现回调 |
| 交错 A/B 实验 | [experiment.md](matebook14-native/docs/experiment.md) | 本机交替对比与回归二分 |
| 虚拟机样本对照 | [baseline.md](matebook14-native/docs/baseline.md) | 独立采集与对比（虚拟机不参与物理签收） |
| 整机签收协议 | [benchmarks.md](matebook14-native/docs/benchmarks.md) | 区分 `PASS`/`FAIL`/`INCOMPARABLE`/`UNVERIFIED` |

---

## 3. 本机实测进展与真实缺口（2026-12-25，基线 `main@8bf5ec1`）

**本机实测（macOS 26.7.3 `25G342`）**。经历 Wave 1–4 及 PR #33–#36 后，已部署并实测确认的核心跃升与**仍暴露在真实运行期底层计数器里的硬伤**并列如下（绝不以合成指标掩盖真实短板）：

### 已实测闭环 / 大幅跃升项

| 维度 | 初始基线 | 当前本机实测 | 依据 / 说明 |
|---|---|---|---|
| **120 Hz 合成压测 (`gate --live` & 拖窗)** | `steady.miss 3.574%` · `p99 16.68 ms` · 拖窗 `116.5 FPS` (`1% Low 34.5`) | **`steady.miss 0.341%`** · **`p99 8.36 ms`** · 拖窗 **`119.66 FPS`** (`1% Low 67.3`) · `client_reacquire` **-20×** | Wave 1 精准唤醒通道（`xe_waitchan.h`）消除惊群，合成拖窗锁 120 Hz |
| **Metal 首帧冷启动 (`bench startup`)** | `461–483 ms` (`MTLCreateDevice 141–168 ms`) | **`242.6 ms`** (`MTLCreateDevice 31 ms`) | Wave 3 延迟初始化与管线缓存加载（`-50%` / `-78%`） |
| **UMA 带宽与像素契约** | `16.29–20.65 GB/s` / `1151–1303 µs` | **`31.49 GB/s` / `872 µs`** · **`21/21 PASS`** | Wave 1+3 恢复满血带宽 |
| **1080p AV1/HEVC/H.264 硬编硬解** | AV1 `5/5` 帧 `-12909` 全挂；硬解 CPU `94–97%` | **AV1 `20/20` 帧 0 错 PASS**；硬解 CPU **-24~52%**；stderr `MESA: warning` 清零 | Wave 2+3 修复 `av1c` 解析与零拷贝路径 |
| **异构大小核 QoS (`coexist --quick`)** | `hcboost=8` 致后台溢 P 核 `65.7%` (`0.709 FAIL`) | **`hcboost=0` 实测 `0.97–0.99 PASS`**（`bg_p_ratio = 0.0%`，CoreAudio `p99 46.8–58.5 µs, 0 late/0 overload`） | Wave 4 内盘已收敛 `hcboost=0` |
| **关机 `WindowServer` 卡死** | 59/59 关机 `cpm_allocate()` `shutdownStall` | **连续 2 次关机清零**（`IntelXeVramPool` 预热 60.75 MiB） | Wave 3b 兜底生效（注：长期应改为 UMA 离散 GGTT 页） |
| **桌面静置功耗与 SMC 鲜活度** | 静置 `23.51W`（`p_gt 3–4.9W`）；SMC 首读 7/7 `stale` (`1112 ms`) | 静置 **`8.45–8.77W`**（`p_gt 91 mW`）；SMC 首读 **7/7 `valid` (`65 ms`)**；摘除 `ECEnabler` 零回归；`manufacturer=HUAWEI` | Wave 1+3+4；`cstate_info` 已实锤 `MSR 0xE2 lim=8`（PC10 已解锁） |
| **Display 14 管线** | 无 DMC / 8-bit 链路 + 误开 `dither=1` | **DMC v2.23** (`0 fail`) + **HDR 就绪** + **10-bpc eDP 切换（PR #35/#36）**（待 U 盘重启验收） | PR #36 已修复 GOP Fixed-RR VRR TG 准入 |

### 2026-12-25 深审暴露的真实运行期硬伤（待架构级根治）

| 真实底层计数器 / 现状 | 实测读数 | 架构根因 |
|---|---|---|
| **真实桌面 VBlank 错帧 (`nmxaccel_vbl_miss`)** | **`49,764 / 88,307`（56.4%）**；`depth=0` | `NMXAccel` 仍锁死单帧串行深度，未启用稳定双帧流水线（`depth=2`） |
| **硬件色彩管线丢弃 (`nmxaccel_color_unhandled`)** | **`93,336 / 93,336`（100% `plane_gamma`）** | `NMXAccel` 丢弃 `plane_gamma`/degamma/post-CSC，尚未对齐 KDK `AppleIntelPlane` |
| **GPU 内核超时兜底 (`intelxe.stats`)** | **`fallback wakeups 261,117` / `missed irq 190`** | `irq_wake`/`tlb_inring`/`bind_async`/`ANV_UFENCE` 四项零阻塞机制全部默认关闭 |
| **Metal 着色器编译链** | 5 跳 IR（`libLLVM 146 MB` 打印 `.ll` 文本再 Rust 词法解析） | 缺系统只读预热 `seed.nvpc`、常驻编译服务（仿 `MTLCompilerService`）与直读 AIR Bitcode |
| **整包深度省电 (`flmhpm.cstate_info`)** | **`PC3–PC10 = 0.00%`**；428 万次 HWP 拦截 | Display `PSR2/FBC/DC5-6` 全关（面板已实测 `psr2_ready=1`）+ 四套电源/调度 kext 叠加 |
| **外设与整机闭环** | Wi-Fi 160 MHz 仅 **`1200 Mbps` (`NSS=1`)**；`SleepDisabled=1`；开机 19.5s pre-BSD 黑洞 | AX201 锁单流；`S0ixStandby 0.11.3` 尚未实机合盖复测；`NMTrust` 尚未接入收敛 `amfi=0x80` |

**白果对照缺口**：同协议物理 Apple Silicon ProMotion 120 Hz JSON 仍待采集，当前不作整机原生对等签收。

---

## 4. 下一步四条原生架构攻坚主线（基于 KDK + Notion 四源对齐）

1. **T1 · Display + 呈现真 120 Hz 原生闭环**：对照 KDK `IOAcceleratorFamily2` 与 `AppleIntelICLLPGraphicsFramebuffer`，打通 `nmxaccel_depth=2` 流水线、`plane_gamma`/CTM/10-bpc eDP 完整色彩管线与 VRR TG 水位，并用 UMA 离散 GGTT 页替代 `IntelXeVramPool` 连续内存池。
2. **T2 · GPU 内核零阻塞与中断直唤**：根治 `261k fallback wakeups / 190 missed irq`（验证 `irq_wake`/IRQ filter），逐项推进 `tlb_inring`、`bind_async`、`ANV_UFENCE` 默认化并审查高频 `surface fences`。
3. **T3 · Metal 编译栈原生化**：保留 Mesa ANV 硬件底座，补齐系统只读预热 `seed.nvpc` 缓存 → 独立常驻编译服务（仿 `MTLCompilerService`）→ Rust 直读 AIR Bitcode 甩掉 `146 MB` `libLLVM` 文本往返（中长期探索 ANV 私有 NIR 入口）。
4. **T4 · 整机低功耗 `PC3–PC10` + 休眠 + 外设满血**：对照 Notion `i915 PSR/DC3CO` 与 `intel_display_power`，U 盘安全启用 **PSR2 + FBC + DC5/DC6** 冲击 `PC3–PC10 > 0%`；收敛多套 HWP/调度 kext 叠加；补跑 U 盘 S0ix 睡眠闭环、19.5s 开机黑洞隔离、AX201 `2×2` (`2402 Mbps`) 与 `NMTrust` 签名收敛。
