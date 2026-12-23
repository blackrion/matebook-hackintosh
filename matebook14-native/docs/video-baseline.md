# VideoToolbox H.264 首帧基线

```sh
out=$(mktemp -d)
./hacktion baseline collect --probes video video_metal --rounds 3 > "$out/video.json"
./hacktion baseline report "$out/video.json"
```

只要有一条路径未验证，命令就会返回 2 并保留原始记录。仅测 Metal 初始化后的路径可单独指定 `--probes video_metal`。

每个样本用同一份 `vt_roundtrip` 二进制启动一个新进程。两条路径分别统计，保留失败样本。新进程不代表系统服务、驱动或缓存已冷启动。

| 调用 | `bootstrap` | 首次调用 VideoToolbox 前的操作 |
| --- | --- | --- |
| `vt_roundtrip --json` | `direct` | 准备源帧，不主动初始化 Metal，不枚举编解码能力。直接创建硬件编码会话，失败后不重试。 |
| `vt_roundtrip --metal-first --json` | `metal-first` | 先调用 `MTLCreateSystemDefaultDevice()`，记录 `metal_device` 并持有设备至会话结束，再准备源帧。无默认设备时返回 `unverified`，不进入 VT。 |

三个时间均以毫秒表示。

- `metal_init_ms` 只计默认设备创建调用。direct 固定为 0，设备名为 null。
- `first_frame_ms` 从创建编码会话前计至首帧解码排空并确认收到 1920×1080 输出，含两次会话创建，不含 Metal 初始化和源帧准备。
- `startup_to_first_frame_ms` 从进入 `main` 计至同一终点，含可选的 Metal 初始化和全部 25 张 NV12 源帧准备，不含进程加载。未通过验证时为 null。

首帧单独往返，随后分阶段测量 24 帧批量编码和解码吞吐。两端都要求硬件加速，首帧和批次结束后均查询硬件使用属性。只有每帧编码数据有效、解码输出尺寸正确且齐全、硬件属性确认和计时有效时才返回 `observed`。失败记录 `reason` 和 `osstatus`，其中 0 表示该检查没有报告非零 OSStatus。不要只看进程退出码。

## 本机观测范围

2026-12-23 同一二进制各跑一次。direct 在 `VTCompressionSessionCreate` 返回 -12908。metal-first 取得 Intel Arc Graphics，硬编硬解属性均为真，完成首帧及后续 24 帧。设备创建 138.9 ms，VT 首帧 123.9 ms，从 main 到首帧 340.6 ms。

这组样本只覆盖本机合成 1080p H.264 短序列。默认 Metal 设备名不能标识实际 VT 编码器。结果不能证明系统集成已修复，也未验证像素质量、持续实时播放或白果对照表现。
