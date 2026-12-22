# 120 Hz 证据协议

## 离线

`python3 -B tools/verify.py --bin-dir /tmp/matebook14-native-bin` 将六个探针输出到新目录。未指定时自动清理。headless-check 使用已知时间序列测试统计函数，不作硬件测量。

## 本机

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

## 外部证据与白果对照

[门禁](../tools/perf-suite/ui_smoothness_6layer.py)的 --evidence 接收一个 JSON 对象。drag 数组为三个独立 30 秒原始包。将像素、调度、音频结果字段合并到顶层，补充同窗口 E1、DPT、SLPC、fence、合成缓存、IO 和电源实测。累计计数必须先取窗口差值，缺失项不可补零。具体键和反例见[测试](../tests/test_suite.py)，测试数据严禁作为实测。默认 diagnose 只报告可观测值，signoff 失败返回 1。

apple 对象包含 model、build、protocol 及 graphics、compute_media、cpu、input_audio、network_storage、power 六个对象。每个对象要写明 metric、unit、direction（higher 或 lower）、native 和 local 同协议三轮中位数。外部记录由评审人核验来源和单位，程序仅判定字段和阈值，无法认证记录真实性。没有白果硬件采样时不得声明对齐。
