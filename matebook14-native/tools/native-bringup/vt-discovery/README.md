# 阶段 0 A · VideoToolbox 插件发现

本机 25G342、x86_64。只验证发现和工厂调用。stub 声明硬件加速且评分为 1000，工厂故意失败，不处理帧。**不要长期安装**，高评分可能干扰其他应用。未测试系统目录自动发现、WebKit 或实际硬件执行。

## 隔离复现

在本目录执行，需要 Xcode 命令行工具和 Python 3。输出路径限当前用户私有的 /tmp 一级目录（新建或权限 700）。每个配置使用独立目录。

```sh
./build_and_test.sh --out /tmp/vt-discovery-build
DECODER=av01 ./build_and_test.sh --out /tmp/vt-discovery-av01
DECODER=hvc1 ./build_and_test.sh --out /tmp/vt-discovery-hvc1
```

DECODER 默认 xst1，ENCODER 默认 avc1，均接受四个 ASCII 字母或数字。每次生成一个解码和一个编码声明。参考系统 AppleGVAHEVCDecoder 与 AppleGVAHEVCEncoder 的 CMClassImplementations，省略 Apple 硬件专属的 IORegistry 依赖和能力键。用 ad-hoc 签名验证可执行文件及整个 bundle。

```sh
out=/tmp/vt-discovery-build
export VT_DISCOVERY_LOG="$out/events.jsonl"
"$out/vt_discover_probe"
"$out/vt_discover_probe" --register-dir "$out/Plug-Ins"
"$out/vt_discover_probe" --register-info "$out/Plug-Ins/IntelXeVTDiscoveryStub.bundle"
```

每次输出四行 JSON，分别在四个新进程中直接创建解码会话、创建强制硬编会话、枚举解码器、枚举编码器。每进程限时 12 秒。无 Metal 预热，无预枚举，系统服务和缓存可能已热。解码使用 1280×720 空扩展格式描述，无真实码流参数集。私有 VT 符号按本机 ABI 动态解析。

| 构建脚本报告 | 操作 | 25G342 默认配置实测 |
|---|---|---|
| cold.jsonl | 不注册 | 列表 34/15，均未命中，创建 -12906/-12908，无事件 |
| control.jsonl | 分别调用 VTRegisterVideoDecoderBundleDirectory 与 VTRegisterVideoEncoderBundleDirectory | 两端注册返回 0，列表和创建与冷启相同，无事件 |
| positive.jsonl | 读取已构建 plist，加载 bundle，解析工厂，展开 CMMatchingInfo 后调用 VTRegisterVideoDecoderWithInfo 或 VTRegisterVideoEncoderWithInfo | 列表 35/16，均命中，探针内 ctor 和两个对应工厂被调用，创建 -19901/-19902 |

脚本成功表示构建、测量和 WithInfo 阳性对照通过。目录命中单独报告。WithInfo 模式中构造器由显式加载触发，工厂由 VT 创建会话时调用。该模式不能验证目录扫描器接受 plist。目录注册进程的系统日志还出现 FigSecurityUtilities -17620，未确定与未命中的因果关系。签名应用包内的目录对照也未命中。

- listed 对照实现 ID，matched_id 保留返回原值。动态解码器 ID 会追加点和 FourCC。nvmtl_loaded 为测量后 dyld 映像快照。默认配置枚举时加载了 NVMTLDriver，直接创建时未加载。av01 与 hvc1 解码直接创建时也观察到加载。
- av01 和 hvc1 目录对照均无事件，创建分别为 -12906 和 -12909。WithInfo 均列出且调用解码工厂，最终状态分别为 -19901 和 -12909。其他候选和格式校验可能影响最终状态，不能单凭状态推断是否调用。
- events 只读取本次操作期间新增的日志（最多 64 KiB）。按 PID 和进程路径区分 probe、VTDecoderXPCService、VTEncoderXPCService 与 other。不要并行运行。不同进程的事件仅有时间关联。沙盒、不同 UID、环境变量不继承或延迟写入都可能造成漏记。log_unavailable 表示读取时日志不可用。无事件不能排除 XPC 执行。

## 经授权后单独验证系统目录

```sh
./build_and_test.sh --out /tmp/vt-discovery-build --live-plan
```

仅打印命令，先审阅。默认日志为 /tmp/vt-discovery-probe.jsonl。计划使用普通用户探针，依次记录 before、live 和 after，只有临时安装和清理使用 sudo。要求 /Library/Video/Plug-Ins 已存在，同名目标存在时终止。退出时清理本轮新建的 bundle。若断电或强杀，须核对残留后手动清理。服务可能缓存旧结果。

按方向分别判定。仅 live 新出现匹配 ID 说明枚举发现。普通进程未注册且出现对应工厂事件，结合 PID、路径、前后基线确认调用方，才支持该方向继续。只有目录 API 返回 0 或 WithInfo 阳性，自动发现仍待验证。
