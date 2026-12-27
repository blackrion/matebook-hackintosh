# VideoToolbox H.264 首帧基线

## 先回答应用能否用完这一程

从工作区根目录执行。各命令独立记录，任一路径失败都需要保留。

```sh
./hacktion cts --json
./hacktion bench export
./hacktion test --all --filter frame_delay_test --include-live
python3 -B intelxe-mtl/videotoolbox/tests/mtl_media_gate.py
```

| 范围 | 实际调用 | 能说明什么 |
|---|---|---|
| 普通 VT 客户端 | 新进程直接创建会话，另一新进程先建 Metal 设备 | 首次查找编码器是否依赖初始化顺序 |
| AVFoundation | 两个编解码格式各用两种追加方式，默认每种组合 3 个新进程 | MOV 写入、关闭、重新打开、逐帧时间戳和亮度内容 |
| 编码器期限 | 明确注册指定库，在系统提供的像素缓冲池上提交 | [MaxFrameDelayCount](https://developer.apple.com/documentation/videotoolbox/kvtcompressionpropertykey_maxframedelaycount) 的回读、无效值和逐帧交付期限 |
| 完整媒体回归 | 已安装版本先初始化 Metal。给 `--stack` 时只测试指定构建的库。 | 码率、画质、逐帧解码、元数据、上传一致性、超时和队列封禁 |

### 文件写入和背压

[导出探针](../tools/perf-suite/av_export.swift)使用 AVAssetWriter 和 AVAssetReader。在 1280×720 的 90 帧里轮换八条亮度带。要求硬件编码，重新打开后确认轨道格式、每帧时间戳、尺寸和全部 720 个亮度采样。读取阶段没有强制指定硬件解码器，硬解另由媒体回归验证。

保留 [async append](https://developer.apple.com/documentation/avfoundation/avassetwriterinput/pixelbufferreceiver/append%28_%3Awith%3A%29) 的结果。另一条路径订阅输入的[就绪状态](https://developer.apple.com/documentation/avfoundation/avassetwriterinput/isreadyformoremediadata)，每次收到信号后使用 [appendImmediately](https://developer.apple.com/documentation/avfoundation/avassetwriterinput/pixelbufferreceiver/appendimmediately%28_%3Awith%3A%29)。若暂时无法接收，仍使用同一个帧号等待下一次通知。整个过程不轮询、不跳帧。12 秒是本地短片的进程超时界限。挂起时报告停在启动、追加、关闭或回读阶段，后面的成功不会覆盖失败。

### 硬件编码交付

设置 M 后，输入序号 N 的调用返回前，序号不大于 N−M 的图像都必须已经交付。只统计待处理的帧数会漏掉重排时被后续图像超越的旧帧。测试记录回调令牌和时间戳，要求结束时每帧恰好一次。零延迟时即使源没有预告帧率，首帧也不能等到下一次调用。

恒定码率测试同时检查目标码率和图像内容。H.264 与 HEVC 的硬件输出可能在最后一个视频切片后带有填充。转成长度前缀格式时将这些字节保存为标准 filler NAL。保留每个场景的实际码率，平均值达标无法证明每个短时窗都等于目标。VBR 与恒定码率分别报告。

### 结束播放

计时从进程启动、会话打开、解码、失效和销毁分段观察。`decoder_runs` 覆盖每个内容核对和吞吐进程。`decode_ms` 只统计解码窗口，`close_ms` 覆盖失效和释放，`process_ms` 由父进程独立计时。关闭达到 1 秒就拒绝该轮，这是本项目的卡顿门槛。

在 7D55 上，媒体设备只有在具备独立计算、复制、视频队列时才省去图形队列。仍然等待设备工作结束。[vkDeviceWaitIdle](https://docs.vulkan.org/refpages/latest/refpages/source/vkDeviceWaitIdle.html) 涉及该逻辑设备拥有的所有队列。保留原队列族编号，避免改变 FFmpeg 和直接解码路径的索引。日志中出现 `media queues only` 才能确认走了该分支。详细边界见[本次审计](native-audit-20261227.md)。

## 单独复核首次注册

```sh
out=$(mktemp -d)
./hacktion baseline collect --probes video video_metal --rounds 3 > "$out/video.json"
./hacktion baseline report "$out/video.json"
```

只要有一条路径未验证，命令就会返回 2 并保留原始记录。仅测 Metal 初始化后的路径可单独指定 `--probes video_metal`。

硬编创建失败时，往返测试无法调用解码器。完整 CTS 会另取 [apple-vt.264](../../intelxe-mtl/videotoolbox/tests/h264/apple-vt.264) 的首个关键帧和参数集，以 `--decode-only` 交给两个新进程，在不预热和先创建 Metal 设备的条件下分别启动硬解。`decoder_only` 单列该结果。这里只验证硬件发现和第一帧输出，内容完整性由完整媒体回归验证。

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

## 25G342 首次注册隔离（2026-12-24）

原探针 vt_roundtrip.m 第 56–66 行只要求硬编，没有指定 EncoderID。按 probe_manifest.py 重编，同一二进制在新进程 direct 两次均 -12908（SDK VTErrors.h:37），metal-first 两次均完成 24 帧且两端硬件属性为真。一次未加跟踪的启动到首帧为 290.57 ms。仅本机测量。

1. DYLD_PRINT_LIBRARIES=1 显示 direct 已加载 Metal.framework 和 VideoToolbox.framework，但无 NVMTLDriver 和 IntelXe 编解码库。metal-first 加载 /Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver（0.1.8）、nvmtl 下的 libintelxevenc.dylib 与 libintelxeav1dec.dylib。/Library/Video/Plug-Ins 为空，/System/Library/Video/Plug-Ins 未见 IntelXe。NVMTLDriver 的 Info.plist 为 BNDL，无编码器声明。
2. nullmoth/plugin/NVMTLDevice.m:862 的 nvmtl_intelxecodecs_at_load 是 constructor，1129 行说明 IntelXe 在加载时注册。独立进程仅 dlopen 该 bundle 的可执行文件就能成功创建，设置 NVMTL_NO_INTELXEVENC=1 后恢复 -12908。相同开关下原探针 metal-first 仍取得 Intel Arc Graphics，却同样失败。缺失的是首次查找前的进程内注册。
3. videotoolbox/encoder/intelxevenc.c:1339–1341 导出工厂，1378–1412 的 IntelXeVEnc_Register 调用 VTRegisterVideoEncoderWithInfo。nm -gU 确认现场编码库导出注册和 H.264 工厂。下面两次独立调用均未加载 NVMTLDriver。linked 已链接编码库，仍返回 -12908（退出 1）。register 返回注册数 3，首次创建 0，EncoderID 为 io.github.yusufklncc.intelxe.videoencoder.h264，硬件属性 true（退出 0）。该对照只测创建，不代表解码或完整往返。

从仓库根目录运行以下对照。不要提前枚举编码器，枚举本身可能改变加载顺序。

```sh
out=$(mktemp -d)
clang -Wall -Werror intelxe-mtl/videotoolbox/tests/vt_cold_registration.c \
  /Library/GPUBundles/nvmtl/libintelxevenc.dylib -framework VideoToolbox \
  -framework CoreFoundation -o "$out/reg"
DYLD_PRINT_LIBRARIES=1 "$out/reg" linked
DYLD_PRINT_LIBRARIES=1 "$out/reg" register
```

**可控客户端的最小接入补丁**仅适用于明确选用 IntelXe、尚未加载 NVMTLDriver 的独立编码进程。按上例链接现场库，在单线程启动阶段、任何 VT 查询前调用一次。参见上述测试的 register 分支。勿同时启用两条注册路径，勿用于基线探针或通用分发二进制。

```c
extern int IntelXeVEnc_Register(void);
/* 在专用编码进程的 main 内 */
if (IntelXeVEnc_Register() <= 0) return EXIT_FAILURE;
```

部署前核验目标机 /Library/GPUBundles/nvmtl 下已有匹配的 libintelxevenc.dylib、libavcodec.63.dylib、libavutil.61.dylib 和 libvulkan_intel.dylib，检查签名及客户端库验证策略。仅替换经审校的自有客户端，保留原签名版本，重启该进程并核对实际 EncoderID、硬件属性和完整输出。回滚时退出客户端，恢复旧二进制并重启进程。现场库已齐，无系统文件安装步骤。

**系统级 direct 仍未修复。** 未改客户端的首次 VT 调用未加载仓内代码，改单个工厂或 dylib 构造器无法触发首次发现。未证明该系统会发现第三方编码 bundle，也没有证据支持复制到 /Library/Video/Plug-Ins 能解决问题。不得将上述自有进程接入当作系统部署方案。保留原始 direct 失败门禁，不注入、不改系统卷。
