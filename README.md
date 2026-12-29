# MateBook Hackintosh — MateBook 14 (Meteor Lake) Whole-System Native macOS Monorepo

**目标机型**：HUAWEI MateBook 14 2024（`FLMH-XX-PCB`）  
**核心硬件**：Intel Core Ultra 5 125H（4P + 8E + 2 LP-E，14 核 18 线程为硬件规格，系统实际在线拓扑另验，32 GB LPDDR5X UMA）· Intel Arc Xe-LPG（`8086:7D55`，7 Xe-cores，Graphics `12.70` / Media `13.00` / Display `14.00`）· 内屏 `EDO142` `2880×1920 @ 120 Hz` 10-bit Retina OLED（原生 eDP DPCD 背光）· Intel AX201 Wi-Fi 6 / BT · Realtek ALC256 + ACE 1.5 · INTC1083 GPIO 精准触控板 · WD SN740 NVMe

**系统基线**：macOS 26.7.3 Tahoe（`25G342`，`xnu-12377.161.15.701.48~2/RELEASE_X86_64`，本机配齐同版 `KDK_26.7.3_25G342.kdk`）

---

## 1. 工程哲学与纯原生重构定调

**开发从[整机 macOS 原生化路线图](docs/native-macos-roadmap.md)开始。** 以 Apple Intel ICL 的系统接口为基线，薄内核承担资源隔离、提交、同步与故障恢复。用户态实现 Metal 对象、编译和命令编码，`AIR → NIR → Intel BRW → Xe-LPG ISA` 直出。新代码只面向 `8086:7D55`。

2026-12-29，`main` 已合入 M2A 通用提交和 [M2B 原生 Metal 插件](native-kext/README.md)（`286f0026`）。现有证据覆盖离线 ABI、资源和命令回放。插件默认关闭，普通进程发现设备、GPU 队列完成与像素回读仍待隔离实机验证。媒体自动发现、输入、电源与整机验证并行。后续阶段、参考项目和退出条件统一维护在路线图。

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
├── native-kext/                     # XeGraphics、XeFramebuffer、XeMTLDriver 插件与 25G342 ABI
├── native-metal/                    # AIR 编译、Intel 指令生成和命令编码
├── native-media/                    # VideoToolbox 系统发现与 VCS/VECS 后端
├── native-input/                    # 键盘、I2C 触控板与系统 HID 接入
├── native-platform/                 # 平台适配、拓扑、电源、I/O 和分级启动验证
├── matebook14-native/               # 源码 ACPI、FLMHPlatform、整机探针和验收工具
└── intelxe-mtl/                     # 冻结的旧栈、硬件对照和历史回归工具
```

### 如何识别本次启动的驱动

先核对已加载的 Kext UUID、IORegistry 服务和进程实际映射。看到 `IntelXeFB`、`NMXAccel` 或 `NVMTLDriver` 时，对应结果归入[旧栈对照](intelxe-mtl/README.md)。评估新栈要分别确认 `XeGraphics`、`XeFramebuffer`、`XeMTLDriver` 接管，以及普通进程和 WindowServer 各自的提交与完成。每轮启动的证据见[冷启动记录](native-kext/docs/TIER3_COLD_BOOT_25G342.md)。

---

## 2. 常用统一命令（`./hacktion`）

状态查询只读，离线验证和探针运行可创建临时目录，均不隐式修改 `/Library`、EFI、NVRAM 或电源策略。

**新原生模块的离线入口**

```bash
./hacktion native --fast          # 源码检查和宿主测试，不改编译数据库
./hacktion native                 # 五模块编译、宿主回放、匹配 KDK 的 ABI 和严格静态分析
./hacktion native --gate          # 编译数据库、AST、改动模块与受影响的静态分析
./hacktion native --all-tests     # 板级、平台、Kext 和工具链 Python 单测
./hacktion native --profile       # 快速检查、改动验证和编译缓存统计
```

首次配置和复验方法见[开发工作流](docs/agents/WORKFLOW.md)。

**当前启动与历史回归工具**

`gate --fast` 也会执行本机探针。仅需离线检查时用 `./hacktion gate --offline`。下列实测结果均归于本次实际加载的驱动。

- `hacktion bench` 在 `.devtools/bench-bin` 缓存编译后的探针。
- `hacktion build` 默认输出到 `.devtools/build`，并行构建请用 `--output` 或 `FASTBUILD_AUTO_OUT=1` 隔离；`fastbuild` 共享 `.devtools/cas` 并在 `.devtools/.locks` 维护并发锁。

```bash
# 1. 一屏查看整机运行态身份、UUID 漂移、6 大真实底层计数器、色彩与传感器快照
./hacktion counters               # 当前启动的计数、实际队列深度、保护状态（支持 --json / --save / --diff）
./hacktion field --duration 30 --strict  # 当前窗口，失败返回 1，证据不全或干扰返回 2
./hacktion field --soak-minutes 60 --interval 60 --duration 55 --strict --out /tmp/hacktion-field.jsonl
./hacktion status                 # graphics_identity 区分驱动加载和窗口服务映射
./hacktion cts --video-direct     # 两个独立进程验证 H.264 硬件往返和单独解码，不预热 Metal
./hacktion drift                  # 只读检查遗留服务、显示与 kext 版本漂移
./hacktion edid                   # 核验 eDP 10-bit/色彩链路与 ICC 匹配（支持 --generate-icc）

# 2. 运行 120 Hz 六层流畅度 + 六大原生白果标尺门禁（支持 --fast / --quick / --offline / --live / --mode signoff）
./hacktion gate --fast
./hacktion gate --quick
./hacktion gate --live             # 在可见桌面测 AppKit、Metal、WebKit 和 AVFoundation
./hacktion gate --mode signoff

# 3. 旧栈与 FLMHPlatform 宿主回归（范围见 ./hacktion test --list）及仓库综合检查
./hacktion test --changed         # 依据改动选择宿主测试，空选择不算执行成功
./hacktion test --all --asan      # 全量宿主 C/C++/ObjC 单测（ASAN + UBSan）
./hacktion test --all --include-live  # 另跑当前机器的显存导入、10 位链路与硬编交付期限
./hacktion check                  # 仓库离线验证、文档检查和宿主测试，不能据此签收新驱动

# 4. 日用路径。默认完整负载，需要冒烟时显式传 --quick
./hacktion bench pixel            # 自包含 21 项 Metal + CoreImage + CARenderer 像素回归
./hacktion bench image            # 7 个 Core Image 图像处理任务，软件与两条 Metal 路径逐通道对照
./hacktion bench msaa             # 7D55 实测纯媒体与图形设备的首次初始化、4 倍多重采样与回读
./hacktion bench surface          # 两个进程交换 IOSurface，先 GPU 后 CPU 验图
./hacktion bench export           # 各用两种 AVFoundation 追加接口导出 H.264、HEVC 并回读
./hacktion bench webkit --gui     # 非持久 WKWebView 本地像素回读
./hacktion bench memory           # CPU LPDDR5X 带宽 + Metal vec4 UMA 带宽 & 9-tap 毛玻璃吞吐
./hacktion bench scheduler        # 既有 4P/8T + 8E 观测口径与 UI IPC 唤醒 P99，LP-E 需另验
./hacktion bench audio            # CoreAudio 实时回调抖动与零 overload 校验
./hacktion bench audio --seconds 600   # 长测，受默认输出设备回调频率和采样容量限制
./hacktion bench lan --interfaces en0 en1 --mbps 60 --seconds 30  # 仅本机两个同网段接口，双向分开
./hacktion bench display --gui    # 真实 NSWindow + NSVisualEffectView 120 Hz 毛玻璃压测
./hacktion bench startup --gui    # Metal 冷启动首帧探针
./hacktion trace --capture --scene material --summary  # 可切换 text、scroll、plain 或 desktop

```

可选的仓库检查钩子由 `./scripts/install-hooks.sh` 安装。

<details>
<summary>旧栈复现命令（不参与新驱动验收）</summary>

```bash
./hacktion build --only all --output /tmp/xe-build
./hacktion run --plugin auto -- <cmd>   # 进程级 DYLD 热注入验证 NVMTLDriver.bundle（0 sudo / 0 重启）
./hacktion bootstrap --from-github      # 从 toolchain-cache 拉取预编译翻译器与 SDK
./hacktion pull-ci --pr <PR_NUM>        # 下载并 SHA-256 校验云端 CI 构建产物
```

</details>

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
