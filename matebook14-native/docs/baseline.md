# 可移植 Mac 采集与复核

`baseline` 用同一套探针查看两端的兼容性和原始指标。报告始终保留 `signoff=false`。
`PASS` 表示探针输出通过校验，像素和音频还须通过各自的正确性检查。性能收益另用[配对实验](experiment.md)验证。
本机、云端虚拟机和物理白果应各自留档。

## 本机运行

在工作区根目录执行。每次创建独立目录，标准输出为 JSON，编译诊断走标准错误。
需要 macOS、Python 3.9+、clang 和 macOS SDK。

```sh
out=$(mktemp -d)
./hacktion baseline collect --kind matebook --rounds 3 > "$out/local.json"
./hacktion baseline report "$out/local.json"
./hacktion baseline pack > "$out/GrokMacProbe.py"
shasum -a 256 "$out/GrokMacProbe.py"
```

默认探针为 ipc、memory、pixel、gpu、video 和 video_metal。可用 `--probes` 指定子集。
`--quick` 只做冒烟。正式性能比较每侧至少三轮，不允许混用快测。
未检出 Metal 或硬件编解码器时仍保留其他探针结果。退出码 0 表示所选检查通过，
1 表示已观察到失败，2 表示缺证据、不可比或输入错误。即使非零也应读取 JSON。

## Grok Build

1. 将生成的单个 GrokMacProbe.py 附加给云端 macOS 会话。文件只包含采集逻辑和白名单内的源文件。无需工程检出、驱动、外部依赖、root 或网络。
2. 在云端临时目录核对附件 SHA-256。执行以下命令，并取回原始 JSON 与其 SHA-256。若只能粘贴文本，可要求原样输出 `python3 -m json.tool grok-vm.json`，按原键序用 Python 默认 `json.dumps` 加末尾换行还原，然后核对摘要。
3. 回到本机，先核对原始文件摘要再比较。重放只读 JSON，不执行文件内的命令。摘要核对只能确认传输一致性。

```sh
# 云端。IPC 含每轮 3000 个原始时长，建议单独传文件。
python3 -B GrokMacProbe.py collect --probes memory pixel gpu video video_metal --rounds 3 > grok-vm.json
shasum -a 256 grok-vm.json
python3 -B GrokMacProbe.py report grok-vm.json
# 本机。第一个参数为对照，第二个为候选。
./hacktion baseline compare "$out/grok-vm.json" "$out/local.json"
```

打包脚本限定为 `grok-vm`。虚拟机只用于功能契约和相同虚拟环境下的诊断。
两侧 workload 为探针源码集合的 SHA-256，变更采集协议还应更新 protocol。
比较会重算每轮结果与中位数，检查重复 run_id、供电、热状态、OS build、音频格式或显示模式。
跨虚拟机与实体机只比较像素契约。虚拟 GPU 的带宽、通知的刷新率、接口宣称的硬件编解码均无法证明实体设备性能。
虚拟机环境不保证每次分配到相同的宿主。时间戳、机型和来源仍需人工核验。

## 采样范围

| 选项 | 观察内容 |
|---|---|
| ipc | 双线程交互 QoS 管道往返 P99，跨架构路径不使用 Intel CPUID |
| memory | 每数组 128 MiB 的读、写、复制、Triad 逻辑吞吐 |
| gpu | Metal 向量和单轴卷积吞吐、IOSurface 往返。验证输入规模、重复次数、完整标量和像素回读数量 |
| pixel | 21 项 Metal、CoreImage、CARenderer 像素契约 |
| video | [硬件 H.264 编解码](video-baseline.md)，新进程直接创建 VT 硬编会话，1080p NV12，首帧独立计时，随后 24 帧测吞吐 |
| video_metal | 同一二进制另起进程，先创建默认 Metal 设备。保留初始化耗时，不能替代直接调用的结果 |
| audio | 默认输出设备回调抖动、迟到和过载。核对时长和回调覆盖，快测 2 秒，完整 10 秒。显式选择，不改设备采样率和缓冲区 |
| drag | 需显式传入 `--gui`，每轮打开 30 秒拖窗，统计主线程回调。实际翻页另看 [FrameTrace 证据](benchmarks.md) |

```sh
./hacktion baseline collect --probes audio drag --gui > "$out/interactive.json"
./hacktion baseline observe --seconds 30 > "$out/power.json"
```

observe 每秒取一个 FLMHPlatform 封装功耗快照，记录窗口前后的睡眠与唤醒计数，不主动睡眠或改变电源策略。
空闲时首次 sysctl 读取可能触发异步采集。正式计时前最多等待 2 秒，各采样点只在对应的一秒窗口内复读。
报告会列出初始状态、实际采样偏移、读数年龄和复读次数。按采样时刻减去年龄估算硬件更新时间，
间隔不足 50 ms 的缓存重复值标为 repeated，计算中位数时只计一次。超过 2 秒、无效或缺失时不输出中位数。
封装功耗无法代表整机功耗，零次唤醒不证明恢复成功。
整机电力、实物输入到屏幕的延迟、外设、网络、存储与多次睡眠恢复仍须另采实机证据。
完整签收条件见[六维证据协议](benchmarks.md)。
