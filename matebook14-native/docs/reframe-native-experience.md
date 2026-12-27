# 从“像 MacBook Pro”到可复核的日用体验

## 先把三个问题分开

| 问题 | 识别信号 | 本次在 MateBook 上看到的证据 |
|---|---|---|
| 验收有效性 | 正常使用会失败，测试却能通过 | 只测 Metal 先启动时，硬编门禁为绿。新进程直接创建硬编会话返回 `-12908`。旧的合成示例也曾被整机命令签收。 |
| 负载代表性 | 同一驱动换个日常场景，结果大幅变化 | 相同前景滚动，背景从静止文本换为有毛玻璃的滚动文档，长帧显著增多。 |
| 部署与运行状态漂移 | 编译的产物、磁盘文件、实际映射或运行参数不同 | 模式 3 实际只用了一个队列槽。发生队列超时后，三个加速开关从 1/2/1 退至 0/0/0。 |

优先处理验收有效性。编译、回调、像素正确、零拷贝、应用可用和整机对等回答的是不同问题。错误的成功判定会让后续优化追逐错误指标。

## 按对开发决策的影响排序

| 优先级 | 术语和直白含义 | 对应的日常需求 | 可以直接交给开发者的任务 |
|---|---|---|---|
| 1 | [黑盒监测与白盒监测](https://sre.google/sre-book/monitoring-distributed-systems/)分别从用户可见结果和系统内部状态观察同一次操作。 | 网页打开后能否画出内容 | 用原生 WKWebView 交替画两种颜色并回读像素，同时保存 GPU 进程的错误。 |
| 2 | [呈现时间 presentedTime](https://developer.apple.com/documentation/metal/mtldrawable/presentedtime)是 drawable 实际显示的主机时间，零值不能计作已显示。 | 拖动、滚动是否顺滑 | 同窗记录 AppKit 回调、Metal 呈现和面板翻页，按各自分母报告。 |
| 3 | [窗口遮挡状态 occlusionState](https://developer.apple.com/documentation/appkit/nswindow/occlusionstate-swift.property)说明窗口是否至少有一部分可见。 | 测试有没有真正跑到桌面上 | 用 AppKit 分发事件，记录窗口进入可见状态的时间、锁屏和显示器供电，保留中途遮挡。 |
| 4 | [卡顿率 hitch rate](https://developer.apple.com/documentation/xcode/understanding-hitches-in-your-app)衡量每秒动画中有多少毫秒的停顿。 | 持续交互中偶尔一卡 | 分开记录首张画面延迟、帧间隔估计和 Instruments 报告。来源冲突时保留双方证据。 |
| 5 | [尾延迟](https://sre.google/sre-book/service-level-objectives/)用高分位数描述少数很慢的操作。 | 大部分时候流畅，偶尔明显卡住 | 按场景报告 P95、P99、最大停顿和样本数，单独追查连续超期。 |
| 6 | [Metal 调度和完成](https://developer.apple.com/documentation/metal/mtlcommandbuffer/waituntilscheduled%28%29)是命令进入 GPU 调度和执行完毕两个不同时间点。 | 屏幕正常，截图或 CPU 读取却还是旧图 | 保留必要的读写同步，查清哪些表面还没有受内核栅栏保护。 |
| 7 | [跨进程 IOSurface 共享](https://developer.apple.com/documentation/iosurface/iosurfacecreatemachport%28_%3A%29)允许另一进程通过 Mach 端口引用同一表面。 | 避免每帧搬运整张图 | 让已绑定的第二进程在 CPU 回读前先验图，再核对设备缓存的导入和脏标记。 |
| 8 | [区组设计](https://www.itl.nist.gov/div898/handbook/pri/section3/pri332.htm)把不可忽略的干扰条件分组，再在组内比较改动。 | 为什么同一台电脑每次测出来差别很大 | 固定文档、分辨率、供电和背景，交错运行 A/B 并反转顺序，分开报告开发负载。 |
| 9 | [唤醒次数 wakeups](https://developer.apple.com/library/archive/documentation/Performance/Conceptual/power_efficiency_guidelines_osx/Timers.html)记录工作把处理器从空闲中叫醒的频率。 | 打字或看文档时风扇能否安静 | 同窗测 SoC 封装功耗、深度驻留、主要唤醒来源和风扇转速，分开开发期与静置期。 |
| 10 | [持续负载测试 soak testing](https://grafana.com/docs/k6/latest/testing-guides/test-types/soak-testing/)用长时间运行发现短测遗漏的退化。 | 工作一整天之后是否仍然可靠 | 保留所有窗口、采样空档、资源变化和首个故障，最后一轮正常不能抹掉早先故障。 |

## 从相邻领域借用什么

- **站点可靠性工程**。把用户完成的一次动作作为计量单位，同时收集白盒计数器。服务响应有明确的请求编号，桌面合成可能把多个应用合成一次翻页。没有唯一关联时，只报告同一窗口中发生过什么。
- **实验设计**。对照组能排除环境变化。幕后的文档和模糊效果改变了工作量，不能把纯色桌面跑得更快归因于驱动改进。交错试验也无法替代真实用户的手势。
- **媒体工程**。以[恒定码率](https://developer.apple.com/documentation/videotoolbox/kvtcompressionpropertykey_constantbitrate)为例，应用收到的样本和硬件产出的字节要分别核查。码率接近目标不证明画质正确，还要对照非填充单元、解码像素和时间戳。可变码率也不能套用恒定码率的判据。

## 容易漏掉的验收条件

自动采样本身会改变风扇、功耗和画面更新。先记录采样开销和桌面状态。登录后的第一个应用、已运行数小时的应用、从睡眠恢复的应用分别验收。必须保留原有画质与系统安全边界。物理 Mac 对照需要独立记录设备、负载和供电来源，模拟机型名称、虚拟机和手工布尔值都不足以证明对等。

## 改写后的开发任务

以当前运行的驱动为起点，在可见的 Retina 桌面上重放新进程启动、拖窗、双窗口滚动、网页绘制、视频导出、音频并发和长时间静置。用原生 API 检查用户看得到的结果，用同一测试窗口的系统计数器解释差异。优先修复会给出错误通过的测试，再修复实际失败的生产路径。每次改动都要有变更前反例、同负载复测、回退证据和未覆盖项。单列实体 Mac 的同协议对照，缺失时只报告本机结果。
