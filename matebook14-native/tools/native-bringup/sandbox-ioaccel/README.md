# Tahoe 25G342 沙盒与 IOAccelerator 探针

在目标机以普通用户运行 `./run_matrix.sh`。需要 Xcode 命令行工具、Python 3、
sandbox-exec 和系统 WebKit GPU profile。每轮在 `/tmp/sandbox-ioaccel-build/run.*`
生成探针、实际使用的 SBPL、各进程 stderr 和每档一份 JSON。父目录须归当前用户且权限为 0700。
脚本用 `-Wall -Wextra -Werror` 编译，清除 DYLD 库与框架搜索路径及插入库变量。
探针只链接系统框架。实际加载的第三方插件可能自行加载其他库。

直接运行产物 `probe` 会按顺序输出单份 JSON。也可单选 `io`、`surface`、`metal`、
`mapping`。矩阵为每项启动新进程，避免 Metal 已加载插件使 dlopen 命中缓存。
IOKit 取首个匹配服务，成功打开后立即关闭。另测 16×16 IOSurface 分配。
mapping 先以 O_RDONLY 打开文件，再用 RTLD_NOW | RTLD_LOCAL 加载，可能执行插件初始化。
不写入驱动目录。dyld 列表包含 GPUBundles 下的映像和 bundle 可执行文件。

## 档位与证据边界

- unsandboxed 直接运行。
- app-sandbox 使用版本 1、deny default、导入 system.sb、只额外允许读取构建目录
  和执行探针本身。导入只定义 system-graphics，未调用它。此最小配置不能代表所有签名 App。
- webkit-gpu-like 使用版本 3，运行时提取本机 WebKit GPU 的 IOAccelerator 连接、
  消息过滤分支及属性规则。允许读取 GPUBundles，无该目录的 file-map-executable 授权。
  保留探针自身执行和映射、系统框架与进程启动所需权限。未复刻完整 WebKit 的 syscall
  白名单、签名或 entitlement。版本 1 对照中同样只添加读取授权仍可加载，不能代替版本 3。
  先尝试 x86_64 的 YES 分支。仅在 sandbox_apply 返回 71 且报告 Operation not permitted
  时改测系统自带的 NO 分支，JSON 保留 filter_attempt 和 message_filter。
  此时只能判断服务连接与映射，无法签收消息过滤、selector、trap 或真实 WebKit 进程。

## 25G342 本机记录

| 档位 | IOAccelerator 0/1/2/5/6/8 | IntelXe 0 | IOSurfaceRoot 0 / 分配 | Metal | 插件读取 / dlopen |
|---|---|---|---|---|---|
| unsandboxed | 全部 0 | 0 | 0 / 成功 | Intel Arc Graphics | 成功 / 成功 |
| app-sandbox | 全部 0xe00002e2 | 0xe00002e2 | 0xe00002e2 / 失败 | nil | 拒绝 / blocked by sandbox |
| webkit-gpu-like（NO） | 全部 0 | 0xe00002e2 | 0 / 成功 | nil | 成功 / sandbox blocked mmap() |

三档均匹配 NMXAccel，IOMatchCategory 为 IOAccelerator。普通进程 Metal registryID
与该服务一致，实际加载了 NVMTLDriver 和 libvulkan_intel.dylib。这是现役旧栈的结果。
以 IOServiceOpen 的 kr、API 返回值和 dlerror 为准。errno 为调用前清零后的即时快照，
成功时也可能非零。属性为 null 只表示未取到。脚本成功表示采集完成，无法据此签收原生图形栈。

2026-12-27 在 25G342 重测。type 5（Device）、6（Shared）、8（CommandQueue）
各自独立打开并立即关闭，成功项的 close_kr 均为 0。IOAccelerator 的 registryID
为 4294968690。WebKit-like 的 YES 分支在 sandbox_apply 阶段返回 71
（Operation not permitted），表中数据来自 NO 分支。未发送资源创建或命令提交消息，
连接成功无法证明现役服务实现了对应的原生 UserClient 协议。
