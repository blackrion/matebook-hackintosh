# XeTier3 首启诊断

此目录仅提供模板。LaunchDaemon 以 root 运行一次，脚本位置由 plist 的
`ProgramArguments` 指定。脚本及父目录须由 root 控制。模板未安装，也没有安装命令。
采集目录为实验系统的 `/Users/Shared/tier3-diag`，首次创建为 root:admin 0750。
黑匣子和 M1 探针可复用同一启动 UUID 目录，已有目录必须由 root:admin 持有且权限为 0750。拒绝符号链接。每个采样子目录只创建一次，不覆盖历史输出。

完成四轮开机取样后，黑匣子每 3 秒检查一次控制台是否已有普通用户，最多 40 轮。若无人登录就退出，M1 和 Metal 探针无需登录。若检测到稳定登录，在同一启动 UUID 的 `desktop/` 下记录一次 2 秒的 WindowServer 调用栈，每 10 毫秒取样，并在前后记录 CPU 时间、XeGraphics 和 XeFramebuffer 计数。优先看 `sample.status` 和 `WindowServer.sample.txt`，权限拒绝或超时应保留错误，不能用旧启动的 CPU 数字填补。

`m1_probe/05_render.out` 的回读通过只能说明直接渲染命令完成。另查 `06_mtl_device.out` 和后续 Metal 各阶段。登录页能显示、显示模式为 120 Hz、单一测试进程能发现设备，都不能证明 WindowServer 已在硬件上合成桌面。

创建启动 UUID 目录后立即采集 t0s 并 sync。t0s 指守护进程首轮采集时间。首轮启动 3 秒后独立采集 t3s，只抓两个服务、GFX0、dmesg 和 kmutil，避免等待首轮慢探针。前两轮 dmesg 落盘后各自立即 sync。随后按 kern.boottime 计算第 15 秒和第 45 秒。启动过晚时立即补采，
每轮的 captured.txt 记录实际 Unix 时间。每个探针独立写入 .txt、.err、.status，
状态 124 表示 5 秒超时。每轮结束调用 sync。若系统在 launchd 启动前崩溃、
磁盘不可写或内核停滞，无法保证有快照。服务退出时优先检查 GFX0 的留存字典。
BAR0 来源是 assigned-addresses，地址分配不能证明 MMIO 读写成功。
计数器以原始 IORegistry 和 sysctl 输出为准。

Boot #7 后以 XeFramebuffer.txt 中的 `"XeFBServerOpened" = Yes` 确认本次加载至少
一次成功返回 type 0 客户端。早期快照可尚未打开，旧版驱动没有这个属性。
它不说明客户端仍然存活。结合后续快照检查 `framebuffer prepare ok=1`、两个 VBL
注册和实际帧计数。若出现 `open type=4`，检查同轮的 `opened type=4 result=0x0`。
这些日志每个位置只记录第一次，缺行可能是日志丢失。无目录时无法从本工具判断最后执行地址。

在主系统仓库根目录，以有权读取实验 Data 卷和崩溃报告的账号执行。
将下列预检文件名替换成与本次启动包对应的 preflight_tier3_volume.py 输出。

```sh
python3 -B native-kext/scripts/parse_tier3_diag.py --preflight B14.json
python3 -B native-kext/scripts/parse_tier3_diag.py --preflight B14.json --json
```

默认读取 `/Volumes/XeTier3 - Data/Users/Shared/tier3-diag`，可用位置参数指定其他采集根目录。
默认从同一 Data 卷推导 `Library/Logs/DiagnosticReports`，可用 `--reports` 覆盖。
省略预检文件会显示 UUID 未核验。JSON 包含四个时点的 XeGFX / XeFB 日志、字段、来源、缺项和加载 UUID。
中文结论以最后可用快照为准，最后阶段只表示最后一次发布的位置。
XeFramebufferDiag 的 `gop_stride_raw` 为 PLANE_STRIDE 原值，线性模式下
`gop_stride` 为字节数。首组寄存器和候选 `gop_dpa` 也在失败时保留。
`gop_reject_reason` 为 0 表示未报告接管拒绝。阶段 3 的 1、2、3 分别对应探测无效或不稳定、
线性扫描条件不符、固定刷新检查失败。阶段 4 的 4、5 分别对应 PTE 或 BAR2 范围无效、
验页后 SURF 或 LIVE 变化。缺少此字段的旧快照仍可显示原始值。
崩溃报告按文件修改时间筛选，需核对报告中的时间和启动标识。无启动时间时列出全部候选。
