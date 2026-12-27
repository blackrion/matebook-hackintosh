# MateBook Hackintosh — MateBook 14 (Meteor Lake) Whole-System Native macOS Monorepo

**目标机型**：HUAWEI MateBook 14 2024（`FLMH-XX-PCB`）  
**核心硬件**：Intel Core Ultra 5 125H（4P/8T + 8E 混合架构，32 GB LPDDR5X UMA）· Intel Arc Xe-LPG（`8086:7D55`，7 Xe-cores，Graphics `12.70` / Media `13.00` / Display `14.00`）· 内屏 `EDO142` `2880×1920 @ 120 Hz` 10-bit Retina OLED（原生 eDP DPCD 背光）· Intel AX201 Wi-Fi 6 / BT · Realtek ALC256 + ACE 1.5 · INTC1083 GPIO 精准触控板 · WD SN740 NVMe  
**系统基线**：macOS 26.7.3 Tahoe（`25G342`，`xnu-12377.161.15.701.48~2/RELEASE_X86_64`，本机配齐同版 `KDK_26.7.3_25G342.kdk`）

---

## 1. 工程哲学与纯原生重构定调

**架构目标、纯原生重构定调、25G342 实测边界与退出条件统一见[整机 macOS 原生化路线图](docs/native-macos-roadmap.md)。** 本仓唯一目标为 MateBook 14 2024（`8086:7D55`），**不再兼容 BMG 独显、Vulkan/Mesa ANV 主路径、SPIR-V 转译、`NVRM`/`NMXAccel`/`NMXAGDC` 桥接或 `FFmpeg` 媒体包装**；下文记录当前运行中的遗留基线与统一测试入口。

目标是普通 macOS 应用无需特殊启动步骤即可长期稳定使用。先用系统框架复现用户动作，再把结果与本机 SDK、KDK、硬件资料和运行中的驱动计数相互核对。见[整机审计](matebook14-native/docs/native-audit-20261227.md)、[开发工作流](docs/agents/WORKFLOW.md)和[协作说明](docs/agents/ORCHESTRATION.md)。

```text
matebook-hackintosh/
├── .github/                         # GitHub Actions CI / CodeQL / Release 工作流与 PR 模板
├── AGENTS.md                        # 全工作区精简最高宪法、纯原生单目标定调与安全红线
├── docs/agents/                     # 按需查阅：CODE_MAP.md、WORKFLOW.md 与 ORCHESTRATION.md
├── LICENSE                          # 多组件许可证声明（BSD-2-Clause / MIT / PolyForm-Noncommercial / 上游补丁）
├── docs/native-macos-roadmap.md      # 整机纯原生架构目标、实测边界与重构验收
├── README.md                        # 当前基线、实测记录与操作入口
├── hacktion                         # 统一只读状态、120 Hz 六层门禁、EDID/色彩审计、离线验证与基准 CLI
├── fastbuild                        # APFS st_dev-st_ino flock 并发互斥保护的 clang-cache 快速构建包装器
├── scripts/                         # 本地研发辅助脚本（如 install-hooks.sh 安装 <2s pre-push 护栏）
├── intelxe-mtl/                     # [核心模块 1] Intel Xe-LPG 7D55 图形/显示/媒体模块（旧 ANV/NMX 栈已冻结，待纯原生双 Kext + MTLIOAccelDevice 替代）
└── matebook14-native/               # [核心模块 2] 零包袱净树整机平台、FLMHPlatform 1.0、全源码 ACPI 与 120 Hz 评测套件
```

### 对标 `Snapdragon-Hackintosh` 与淘汰旧架构的核心进化对照

| 关键维度 | 旧仓历史做法（已退役） | `Snapdragon-Hackintosh` 参考 | 本仓演进与原生目标（`intelxe-mtl` + `matebook14-native`） |
|---|---|---|---|
| **零拷贝直扫与背光** | FreeBSD `i915`/`XeGfx` 胶水 + `selfsnap` 拷贝 + 遗留 `SSDT-PNLF` | Adreno UBWC 4.0 直绑 DPU | Display 14 原生 **Tile4 + DPT 直扫 + 原子水位线**；`IntelXeFB` 经 eDP DPCD `0x340/0x354` 发布原生亮度，**剔除 `PNLF`**；向含 AGDC 的原生 `IOFramebuffer` 收敛 |
| **GPU 交互升频策略** | 被动等 VBlank 迟到 2 次才升频，400 ms 空闲租约中途塌陷 | `X1EGpuDcvsPolicy` 120 ms 续期 + 50 ms 唤醒 | **`XeMtlSwapLease`**：提交阶段前移 45 ms 唤醒 + 每次翻页续租 120 ms，静止即释放（仅服务 7D55 原生路径） |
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
./hacktion counters               # 当前启动的计数、实际队列深度、保护状态（支持 --json / --save / --diff）
./hacktion field --duration 30 --strict  # 当前窗口，失败返回 1，证据不全或干扰返回 2
./hacktion field --soak-minutes 60 --interval 60 --duration 55 --strict --out /tmp/hacktion-field.jsonl
./hacktion status
./hacktion drift                  # 只读检查遗留服务、显示与 kext 版本漂移
./hacktion edid                   # 核验 eDP 10-bit/色彩链路与 ICC 匹配（支持 --generate-icc）

# 2. 运行 120 Hz 六层流畅度 + 六大原生白果标尺门禁（支持 --fast / --quick / --offline / --live / --mode signoff）
./hacktion gate --fast
./hacktion gate --quick
./hacktion gate --live             # 在可见桌面测 AppKit、Metal、WebKit 和 AVFoundation
./hacktion gate --mode signoff

# 3. 增量/全量宿主单测与跨模块离线验证
./hacktion test --changed         # 依据改动选择宿主测试，空选择不算执行成功
./hacktion test --all --asan      # 全量宿主 C/C++/ObjC 单测（ASAN + UBSan）
./hacktion test --all --include-live  # 另跑当前机器的显存导入、10 位链路与硬编交付期限
./hacktion check                  # 跨双主线模块离线验证（ACPI/ocvalidate/FLMHPlatform/核心 IntelXe+NMX+NVMTL 单测/零二进制检查）

# 4. 日用路径。默认完整负载，需要冒烟时显式传 --quick
./hacktion bench pixel            # 自包含 21 项 Metal + CoreImage + CARenderer 像素回归
./hacktion bench image            # 7 个 Core Image 图像处理任务，软件与两条 Metal 路径逐通道对照
./hacktion bench msaa             # 7D55 实测纯媒体与图形设备的首次初始化、4 倍多重采样与回读
./hacktion bench surface          # 两个进程交换 IOSurface，先 GPU 后 CPU 验图
./hacktion bench export           # 各用两种 AVFoundation 追加接口导出 H.264、HEVC 并回读
./hacktion bench webkit --gui     # 非持久 WKWebView 本地像素回读
./hacktion bench memory           # CPU LPDDR5X 带宽 + Metal vec4 UMA 带宽 & 9-tap 毛玻璃吞吐
./hacktion bench scheduler        # 4P/8T + 8E 落核驻留率与 UI IPC 唤醒 P99
./hacktion bench audio            # CoreAudio 实时回调抖动与零 overload 校验
./hacktion bench audio --seconds 600   # 长测，受默认输出设备回调频率和采样容量限制
./hacktion bench lan --interfaces en0 en1 --mbps 60 --seconds 30  # 仅本机两个同网段接口，双向分开
./hacktion bench display --gui    # 真实 NSWindow + NSVisualEffectView 120 Hz 毛玻璃压测
./hacktion bench startup --gui    # Metal 冷启动首帧探针
./hacktion trace --capture --scene material --summary  # 可切换 text、scroll、plain 或 desktop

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

## 3. 日用体验验收

[2026-12-27 整机审计](matebook14-native/docs/native-audit-20261227.md)记录了这台 MateBook 的测量条件、实机结果、已部署内容和剩余问题。[验收问题拆解](matebook14-native/docs/reframe-native-experience.md)解释每个指标可以回答的问题。

| 日常动作 | 同时检查 | 不能据此签收的情况 |
|---|---|---|
| 拖动窗口、滚动文档 | 窗口可见性、AppKit 回调、Metal 呈现时间、扫描和翻页增量 | 回调接近 120 Hz，翻页却只有约 98 Hz。静态文字场景也无法代替滚动和毛玻璃。 |
| 打开网页 | WKWebView 的 Canvas 和 WebGL2 分别回读像素，记录上下文丢失 | 只创建上下文或只跑普通 Metal 程序 |
| 编辑图片 | 在软件渲染、Metal 位图和 Metal 纹理间核对渐变、P3 合成、调色、模糊和缩放 | 色块通过没有覆盖非均匀输入、行序和中间颜色 |
| 导出、播放、关闭视频 | 对照直接启动和 Metal 先启动，记录编码帧交付、文件回读、关闭及进程总耗时 | 只看编码吞吐、解码循环耗时或单次导出成功 |
| 听音频和接入局域网 | 核对实时回调覆盖、迟到和过载，检查实体网卡收发方向、实际交付和时延 | 静音输出无法证明扬声器音质。无线协商速率也不能代表吞吐。 |
| 长期亮屏、空闲和睡眠 | 保存每个窗口、故障增量、功耗以及编译负载。另测真实休眠与唤醒。 | 亮屏插电样本不能推断续航、合盖功耗和唤醒成功率 |

2026-12-25 的记录保留在 Git 历史中。当时记录的 119.66 FPS 是回调频率。队列模式、无线空间流、色彩和中断状态会随启动版本和负载变化，先查本次运行的计数和二进制身份。

## 4. 开发取舍

1. 优先在普通进程验证原生框架的完整调用。保留系统的沙盒、颜色管理、音频实时回调和电源策略。把手工注册和预先加载依赖的结果单列。
2. 先确认输出内容和资源生命周期，再比较吞吐。跨进程 IOSurface 的像素一致和共享后备存储是两项独立条件。计时包含初始化与释放，稳态另列。
3. 优先解决真实用户路径上的阻塞、上下文丢失和多余传输。固定双队列、提高最低频率和常驻服务都需要同一台机器上交错运行的场景数据以及功耗、故障证据。
4. 离线检查、虚拟机、设备实测和同协议 Apple 物理机对照分别记录。缺少物理机对照时，保留功能结论，整机对等维持未验证。
