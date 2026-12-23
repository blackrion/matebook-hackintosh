# 同机 A/B 实验

只用于同一台机器、同一负载和测试条件下的本地排查。不能用作白果签收，也不会改动现有门禁。

在工作区根目录运行。以下命令用固定数字验证 CLI，**没有测量硬件**。最后的 compare 应返回 1。

```sh
A='["printf","{\"ms\":0}"]'
B='["printf","{\"ms\":1}"]'
./hacktion experiment run --a "$A" --b "$B" --metric ms --unit ms --direction lower --pairs 6 |
  ./hacktion experiment compare -
python3 -B matebook14-native/tests/test_experiment.py -v
```

真实实验可将 A、B 换成两个已准备好的用户态探针。以下示例假定两份二进制分别放在 /tmp/A 和 /tmp/B，重定向由调用方管理。

```sh
./hacktion experiment run --metric copy_GBs --unit GB/s --direction higher \
  --a '["/tmp/A/cpu_mem_bw","--mb=128","--iters=4","--reps=5","--json"]' \
  --b '["/tmp/B/cpu_mem_bw","--mb=128","--iters=4","--reps=5","--json"]' > candidate.json
./hacktion experiment compare candidate.json
./hacktion experiment bisect earlier.json candidate.json
```

- 只有 run 执行显式提供的 argv。只传可信本地程序，进程继承调用者权限和环境，参数会原样写入 stdout，勿带密钥。没有 shell 展开或沙箱。探针退出码须为 0，stdout 仅输出一个 JSON 对象，指标是顶层有限数值字段，绝对值不超过 1e100。若包含 metric、unit、direction，必须与声明一致。缺省单位和方向由调用者保证。stderr 丢弃。
- 按 AB、BA 交替，默认 12 对，可选 1–100 对。--timeout 为每次执行上限，默认 10 秒，范围 0.01–300 秒。每次探针 stdout 和每份实验 JSON 各限 1 MiB。失败保留原因，整对排除，任一失败使结论不确定。compare 从文件或标准输入 `-` 重算，忽略原摘要，绝不执行证据中的命令。
- A、B 和退化量各报中位数、最近秩 P95/P99。lower 的退化量为 B−A，higher 为 A−B，正数表示变差。noise_mad 是退化量的中位绝对偏差。ci95 是按二项分布选取对称秩的非参数中位数置信区间，假设各对独立同分布。少于 6 对时无有限双侧区间。小样本尾部分位可能仅代表最大值。
- run 和 compare 的退出码为 1（区间下界大于零，回归）、0（上界不大于零）、2（跨零、样本不足、失败或输入无效）。不确定时请检查负载和温控后重新采样。
- bisect 按传入顺序扫描 2–100 份 run 原始结果，要求起始时间严格递增，机器环境、A 参数、指标、单位、方向、对数和超时一致。首次回归之前全部明确无回归才返回相邻文件区间和 1。全部无回归返回 0，无法界定或不可比返回 2。只定位观测区间，不检出代码，不调用 Git，不能认定致因提交。主机名摘要和字段校验无法认证来源、二进制版本、后台负载或伪造数值，须自行核对。
