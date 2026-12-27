# 120 Hz 证据协议

## 离线

`python3 -B tools/verify.py --bin-dir /tmp/matebook14-native-bin` 将清单内全部探针输出到新目录。未指定时自动清理。headless-check 使用已知时间序列测试统计函数，不作硬件测量。

## 本机

在工作区根目录用 `./hacktion gate --live` 跑八组本机检查。它会显示测试窗口，在临时目录保留证据。单独用 `./hacktion gate --mode signoff` 核对整机条件。这两个入口不能合并。`--fast` 会跳过部分长测，`--quick` 缩短负载或输出，均不提供整机签收。

在准备好的图形会话前台分别运行以下命令。拖窗默认 CADisplayLink，可用 --cv 选择 CVDisplayLink。--quick 只作冒烟。所有探针默认输出 JSON，stderr 单独保留。

```sh
/tmp/matebook14-native-bin/native_window_drag --json > /tmp/matebook14-native-bin/run1.json
python3 -B tools/frame-pacing/report.py /tmp/matebook14-native-bin/run1.json
/tmp/matebook14-native-bin/cpu_mem_bw --mb=128 --iters=4 --reps=5 --json
/tmp/matebook14-native-bin/gpu_uma_bw --quick --json
/tmp/matebook14-native-bin/metal_pixel_regression --json
/tmp/matebook14-native-bin/coreaudio_rt_probe --quick --json
python3 -B tools/perf-suite/scheduler_qos_bench.py --quick --json
```

8.333 ms 为目标周期。FPS 由总时间计算，1% 和 0.1% Low 为最慢对应比例的平均间隔倒数。P50/P95/P99 用向上取整的秩。超过 10.42、12.50、16.67 ms 的比例分别报告。主线程回调、硬件扫描和实际翻页各自必须在 119–121 Hz。同一 pipe 与 epoch 的计数器差值给出 R_scan 和 R_flip，各为 dhw==1 数量除以有效样本。工程门槛均 ≥99.9% 且最大回调 ≤16.67 ms，最终均 100% 且最大回调 ≤10.42 ms。epoch 改变、缺少摘要、倒退或无样本均拒签。

带宽按十进制 GB/s（逻辑读写字节）报告。GPU 测量包含提交与等待，9-tap 是单轴卷积。IOSurface 测量包含锁和 CPU 读回。像素 1–7 为 Metal clear，8–14 为 CI，15–21 为 CARenderer。后两组在黑色背景绘制不同边距的矩形，逐像素检查 BGRA8（RGB ±1、alpha 精确）。QoS 以 CPUID 0x1A 采样，管道记录往返 P99。后台 P 核比例乘 0.2 为惩罚，前台驻留减惩罚低于 0.95 时建议对照测试。CoreAudio 以输出回调间隔偏离设备周期的绝对值统计抖动，超过 1.5 周期计迟到，监听 overload。

### 日用场景的独立证据

- `./hacktion bench display --gui` 保留原始包并增加 `analysis`。请同时看 `callback_fps`、`scan_hz`、`flip_hz` 和 `R_flip`。计时从首次可见回调开始，后续每一拍检查 AppKit 遮挡状态，在窗口两端核对锁屏和显示器供电。部分可见也算可见。桌面翻页不能逐一归属到某个窗口。
- `./hacktion bench msaa` 在 7D55 上核对当前 Mesa 的两组实际队列，用 `--icd /完整路径/libvulkan_intel.dylib` 可指定单独构建。需要 glslangValidator。每种设备组合实际写入并校对 8 轮多重采样内容，同时读取提交跟踪和加载路径。仅在显式请求时运行。
- `./hacktion bench image` 以 Core Image 的软件渲染器为参照，把同一组包含渐变、透明度和 P3 输入的图像分别渲染到位图和 Metal 纹理。固定两种目标的行序，原图要求字节完全一致。其余图像的局部回归界限为每通道最大误差 4、P99.9 不超过 2，数值范围 0–255。此检查不验证面板校色。
- `./hacktion bench surface` 用 Mach 端口把 IOSurface 传给另一个进程。每种布局跑 8 轮，接收端先用 GPU 验图，再检查 CPU 读回。即使内容正确，缺少缓存导入和写入标记仍返回 2。
- `./hacktion bench webkit --gui` 使用非持久 WKWebView，只执行探针内置的绘图代码。分别验证 2D 画布、WebGL2 两次不同颜色的回读、上下文存活和错误状态。它不读取 Safari 数据。
- `./hacktion bench audio --seconds 600` 向默认设备输出静音，核对录制跨度、实际周期数、迟到和 overload。最多允许 65,534 个回调，缓冲较小时请缩短观测。缺测返回 2。
- `./hacktion bench lan --interfaces en0 en1 --mbps 60 --seconds 30` 仅在本机两块接口各有不同的同网段私有 IPv4 地址时工作。显式选用才发送流量，每方向 30 秒。端口只互连本机地址。验证接收接口、收发字节增量、序号及随机载荷。按目标速率计时，调度迟到时跳过过期批次。速率不足目标的 98% 或路径无法核实时返回 2，实测丢包或重复返回 1。接收时间采用 Darwin 的 [SCM_TIMESTAMP_MONOTONIC](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/netinet/ip_input.c)，分报发送到接收内核、接收内核到用户进程的延迟。全程包含无线、有线和局域网转发，不能单独归因于某一端。

### 持续使用

`./hacktion field --soak-minutes 60 --duration 55 --interval 60 --strict --out /tmp/field.jsonl` 每分钟测约 55 秒。每次使用新路径，JSONL 逐行追加。分别列出实测时间与经过时间。桌面超期比例的分母是有检查期限的提交，未知期限单列。跨重启、跨显示 epoch、锁屏或无可用计数的窗口无法证明桌面流畅。采样间隙新增的 GPU 封禁和丢中断也会记为故障。

严格模式在任一窗口失败时返回 1，证据不全或开发进程干扰时返回 2，中断返回 130。即使所有窗口通过，亮屏长测也不能替代空闲、续航或睡眠专项测试。全局 SleepDisabled、当前配置的自动睡眠计时器和临时电源断言是三个不同条件。

采集进程提前退出时，用 `./hacktion field --replay /tmp/field.jsonl --soak-minutes 60 --interval 60 --strict` 只读重算。可按时间顺序给出多份 JSONL。上一轮故障、文件末尾截断、重启和漏采区间都会保留。总时间跨度、有效计量时间和最长空档分别给出。没有明确预期时长的散落窗口不能证明一次完整长测。

## 外部证据与白果对照

[门禁](../tools/perf-suite/ui_smoothness_6layer.py)的 --evidence 接收一个 JSON 对象。drag 数组为三个独立 30 秒原始包。将像素、调度、音频结果字段合并到顶层，补充同窗口 E1、DPT、SLPC、fence、合成缓存、IO 和电源实测。累计计数必须先取窗口差值，缺失项不可补零。具体键和反例见[测试](../tests/test_suite.py)，测试数据严禁作为实测。默认 diagnose 只报告可观测值，signoff 失败返回 1。

顶层 `status` 和 `reason` 给出总判定，`checks.layers`、`checks.standards`、`checks.apple` 逐项给出相同结构。原布尔字段仅在对应项为 `PASS` 时为真。汇总优先报告已知失败（`FAIL`），其次是对照条件或格式无效（`INCOMPARABLE`），再其次是缺采样（`UNVERIFIED`）。例如 `gate --quick` 没采集音频周期时不能推断音频失败，已观测到 overload 则仍判失败。单项 baseline 不参与整机签收。

### apple 证据格式

`contract_passed` 表示提交的字段一致并达到数值阈值。`signoff` 还要求逐层排除 `quick` 和 `synthetic`，两侧都提供 `model`、`build`、`kind` 和 `hypervisor=0`。两侧系统构建须相同，`native.kind` 为 `apple-physical`，`local.kind` 为 `matebook`。原始样本和物理来源仍需独立复核。下面的格式示例故意没有物理来源。

`apple.source` 仅接受 `apple-physical`。评审人核验原始记录、物理机来源、机型、系统构建、单位及采样条件后才能填写 `source_verified: true`。程序无法认证声明，虚拟机和来源不明的数据不得填作白果。旧记录缺信息必须补采或核验后再提交。

`apple.model`、`apple.build` 记录白果机型和系统构建。`apple.protocol` 与两侧协议须一致，协议应固定具体负载、时长、预热、画质、编码参数、存储测试文件和功率测量边界。两侧 `workload_version`、像素分辨率、120 Hz 刷新率和供电状态（`ac` 或 `battery`）必须相同。每侧三个 run，每个 run 都要有六个原始值，六个 run_id 去首尾空白后不得重复。各维度 local 和 native 分别填本机和白果的三轮中位数，程序重算并精确比对。允许持平。

| run 键 | metric | unit | direction |
|---|---|---|---|
| graphics | drag_stutters | count | lower |
| compute_media | encode_throughput | fps | higher |
| cpu | pipe_rtt_p99 | us | lower |
| input_audio | audio_overloads | count | lower |
| network_storage | sequential_read | GB/s | higher |
| power | idle_power | W | lower |

拖窗卡顿按回调间隔超过 10.42 ms 计次。两种 count 允许零，范围为 0 至 2⁶³−1 的整数。其余值均为 (0, 10¹²] 的有限数，拒绝布尔值。六个对照指标之外仍须通过全部本机门禁。

以下为 **合成格式示例**，仅展示顶层 `apple`，核验标记刻意置为 false，不可用于签收。完整离线正例见 [sample()](../tests/test_suite.py)，拒签反例见 [test_parity_gate.py](../tests/test_parity_gate.py)。

```json
{
  "apple": {
    "model": "fixture", "build": "test", "source": "apple-physical", "source_verified": false,
    "protocol": "fixture-v1",
    "local": {
      "protocol": "fixture-v1", "workload_version": "test-v1", "resolution": [2880, 1920], "hz": 120, "power": "ac",
      "runs": [
        {"run_id":"L1","graphics":0,"compute_media":61,"cpu":101,"input_audio":0,"network_storage":4,"power":6},
        {"run_id":"L2","graphics":0,"compute_media":59,"cpu":99,"input_audio":0,"network_storage":2,"power":4},
        {"run_id":"L3","graphics":0,"compute_media":60,"cpu":100,"input_audio":0,"network_storage":3,"power":5}
      ]
    },
    "native": {
      "protocol": "fixture-v1", "workload_version": "test-v1", "resolution": [2880, 1920], "hz": 120, "power": "ac",
      "runs": [
        {"run_id":"N1","graphics":0,"compute_media":61,"cpu":101,"input_audio":0,"network_storage":4,"power":6},
        {"run_id":"N2","graphics":0,"compute_media":59,"cpu":99,"input_audio":0,"network_storage":2,"power":4},
        {"run_id":"N3","graphics":0,"compute_media":60,"cpu":100,"input_audio":0,"network_storage":3,"power":5}
      ]
    },
    "graphics": {"metric":"drag_stutters","unit":"count","direction":"lower","local":0,"native":0},
    "compute_media": {"metric":"encode_throughput","unit":"fps","direction":"higher","local":60,"native":60},
    "cpu": {"metric":"pipe_rtt_p99","unit":"us","direction":"lower","local":100,"native":100},
    "input_audio": {"metric":"audio_overloads","unit":"count","direction":"lower","local":0,"native":0},
    "network_storage": {"metric":"sequential_read","unit":"GB/s","direction":"higher","local":3,"native":3},
    "power": {"metric":"idle_power","unit":"W","direction":"lower","local":5,"native":5}
  }
}
```

## 整机 CTS 与混合负载

在工作区根目录执行 `./hacktion cts --quick --json` 和 `./hacktion coexist --quick --json`。
两份 JSON 可单独传给六层门禁的 `--evidence`，也可将顶层 `system_cts`、`mixed_criticality` 合入已有证据。
手填的布尔成功标记会被拒绝。结构化记录、枚举和真实功能验证分开处理，`enumeration_only` 和未完成的 CTS-V 项均阻止签收。
`observed_auto` 只覆盖实际测量项。缺条件记为 `unverified`，校验失败记为 `failed`。

CTS 测量 MPS 矩阵与模糊、Vision 矩形和重复特征推理。临时文件启用 F_NOCACHE，写入含 fsync，
快测 16 MiB 和 128 次随机读。文件系统吞吐不代表 NVMe 裸盘性能，链路速率不代表无线吞吐。
外设热插拔、手势、音视频共存、长时热稳态和整夜 S0ix 仍需实机专项验证。

并发测试每轮同时运行 CoreAudio 和 placement，快测每轮音频约 2 秒。
第二轮增加逻辑 CPU 数一半（至少 2 个）的计算进程和 1 个 4 KiB 随机读进程。
默认 `--pressure-policy darwin-bg` 使用 PRIO_DARWIN_BG。用
`./hacktion coexist --quick --pressure-policy nice` 复测旧的 nice(+10) 干扰。
`pressure_workers` 按磁盘、CPU 顺序记录每个进程的 Darwin 后台标志、nice 和线程
`qos_class_self`。进程后台标志与线程 QoS 分开解读。delta 为干扰值减基线值。

placement 依次采 UI、BACKGROUND、UTILITY，主线程每 1 ms 检查完成标志，采完再 join。
`ui_qos`、`bg_qos`、`utility_qos` 包含请求值 requested、pthread 回读 reported、
Mach 优先级 pth_priority 和 pth_curpri，均为采样中点快照。P 核比例按 CPUID 命中点计算，
`util_p_ratio` 只作诊断。音频与 placement 同时启动，结束时间可能不同。
干扰下要求 late、overloads 均为 0，IPC P99 ≤ 1000 µs，UI P 核比例减后台 P 核比例的 0.2 倍 ≥ 0.95。
未通过或无法测量时 coexist 返回非零。短窗口不能替代长期稳定性或物理白果对照。
