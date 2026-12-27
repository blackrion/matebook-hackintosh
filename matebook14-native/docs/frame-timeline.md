# 120 Hz 急滚逐帧回放

在工作区根目录运行以下任一命令。参数可以是 live 输出目录或其中的 frames.json。

```sh
./hacktion bench startup --gui
./hacktion trace --capture --summary
./hacktion trace --capture --scene material --summary
./hacktion gate --live
./hacktion trace /tmp/hacktion-gate-示例 --summary
./hacktion trace /tmp/hacktion-gate-示例/frames.json
```

回放只读本地文件，无需窗口、Metal 或 Instruments。stdout 输出一个 JSON 对象。
退出码 0 表示已生成诊断报告，不代表门禁通过。文件不可读、结构损坏或帧键重复时返回 2 和 error。
live 在 xctrace 检查后另存同目录的 frame_timeline.json，诊断结果不参与评分。

前四条命令会显示测试窗口。仅测六轮急滚用 `trace --capture`，记录原始帧与内核快照，
不启动 Instruments，报告的 recording 给出临时目录。完整门禁用 `gate --live`。
后两条命令回放任一录制目录，回放时不启动窗口。
`--scene` 默认为 `desktop`。另有 `plain`、`text`、`scroll`、`material` 四种独立的 AppKit 背景。记录测试窗口的可见状态、实际移动量、持续时间和减弱透明度设置。该负载为脚本驱动，无法测量手指触碰到屏幕发光的总延迟。

`--summary` 给出各阶段有效样本数、中位数、P95、P99 和最大值。若有长间隔而 Instruments
未归属任何 hitch，`review_timing` 为真。两种统计口径应分别查看。
`main_to_first_presented_ms` 记录探针新进程从 main 入口到首个有效预热画面呈现的耗时。
初始画面被丢弃时才重试，最多提交 8 次，等待窗口为 1 秒，尝试次数单独报告。
它不包括进程创建、动态链接，也不保证文件缓存为空。旧记录或缺少有效呈现时间时返回 null。

## 原始录制

frames.json 保留 frames 的四元组 [轮次, 提交序号, 轮起点, presentedTime]、submitted 和 scale。
新录制增加 pid、clock 与 timeline，每次提交一条，用从零开始的 (round, index) 对齐回调。
所有探针时间以 CACurrentMediaTime 同域的秒表示。target 是事件泵截止时间，wake 是返回后读时钟的时间，
包含事件处理和线程调度影响，不能单独测量内核调度延迟。acquire/acquired 包围 nextDrawable，
commit/committed 包围 commit 调用。completed 为 null 表示截止时没收到完成回调，false 表示命令未成功。
gpu_start/gpu_end 来自完成回调中的 Metal 时间，零值视为不可用。

探针在六轮开始前读取图层的 maximum_drawable_count 和 display_sync_enabled，旧录制回放为 null。
前者是上限，不能据此推断实际轮换顺序。timeline 的 drawable_id 在同一 CAMetalLayer 内从 0 递增，
只标识一次 drawable，不能识别底层缓冲区。iosurface_id 来自纹理已有的 IOSurface，仅取数值，
不锁定或读回像素。不可用时原始 ID 为 null，回放帧省略相应字段。

探针预留 1536 个静态槽，超过容量时退出 8。每个回调只发布自己的字段，主线程在六轮结束后最多再等一秒，
仅序列化已发布的回调。丢失的 presented 回调不伪造四元组。presentedTime 为 0 表示 drawable 被丢弃。
presentedTime 是应用可见的呈现时间，不能证明面板实际扫描或像素发光。

## 报告 schema 1

- frames 按帧键排序。origin、presented 和 times_s 为秒。interval_ms 从本轮上一次有效呈现计起，
  previous_index 为 null 时从轮起点计起。每轮前三次有效呈现为 first，其余为 steady。
  `interval_kind=start_to_first` 表示从本轮开始到首张画面的等待，单列至 `start_to_first_ms`。只有相邻有效呈现之间的 `cadence` 才进入间隔分布和漏帧估算。回放旧录制时按帧键重新归类。
- long_frames 收录符合原门禁漏帧公式的完整记录。120 Hz 下间隔达到 12.5 ms 计为长间隔，
  missed 为按最近周期数估算的漏帧数。spans_gap 表示中间有丢弃、缺失或非法数据，不能把整个间隔归因于末帧。
- stages_ms 仅列可计算的阶段。wake_late、wake_to_draw、next_drawable、encode_and_prepare、
  commit_entry_to_gpu、gpu、gpu_end_to_presented 依次分解 target_to_presented。
  encode_and_prepare 包含命令编码、回调注册和安排呈现。commit_call 可与 GPU 执行重叠，不能再加一次。
  阶段耗时描述本次提交，和相邻两次呈现的间隔可能不同，不能据此直接认定根因。
- 同轮再次取得相同有效 iosurface_id 时，previous_surface_index 指向上次提交。
  surface_presented_to_acquired 是本次 acquired 减上次 presentedTime 的有符号毫秒差，
  单独汇总到 timing_ms，不计入阶段总和。上次未显示、序号断档或中间缺少 ID 时不推算。
  ID 相同只能辅助诊断复用，不能确定释放时刻或排除对象销毁后 ID 被重用。
- presented_callback 是进入呈现回调时读取的 CACurrentMediaTime。
  presented_to_callback 为回调到达时间减去 drawable 的 presentedTime。
  surface_callback_to_acquired 为本次 acquired 减上次同一 IOSurface 的回调到达时间。
  汇总中的 negative_count 保留顺序反转次数。窗口合成可以先于屏幕刷新完成，
  负差值本身无法证明显示错误、过早写入或驱动竞态。
- 顶层 issues 记录轮次和计数缺口，uncertain_frames 统计带 issues 的帧。
  旧录制仅回放呈现间隔，标记 legacy_no_timeline 和 missing_timeline。缺失或非法时间不补零。
- context 仅按同一目录关联整次采集，frame_join 恒为 false。kernel 复用 T0.json、T1.json
  的 epoch 检查与计数差分。xctrace 从 frames.xml、hitches.xml 读取帧覆盖和卡顿，
  有探针 PID 时复用原门禁归属与覆盖检查。旧录制无 PID 时只列未归属总量。
  快照与 XML 没有共同帧键，不按时间邻近或行号对齐。缺失或解析失败标记 UNVERIFIED。
- --summary 的 kernel_cadence 使用同次 T1−T0 差分。scan_n 为扫描数，flip_n 为翻页数，
  flip_dhw1、flip_dhw2、flip_dhw_gt2 分别统计间隔 1、2、超过 2 次刷新的翻页。
  double_refresh_ratio = flip_dhw2 / flip_n。缺计数、计数回退、epoch 缺失或变化、无扫描或翻页、
  三桶之和与翻页数不符时，status 为 unavailable，附 reason，比例为 null。
  available 仅表示该分布可计算。内核统计覆盖整个采集窗口，不能逐帧归属给探针，也不改变门禁结论。
