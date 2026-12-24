# 无线网卡集成（AX201 CNVi `8086:7E40` / API 83）

本目录管理 MateBook 14 2024（`FLMH-XX-PCB`，Intel AX201 `ma-b0-hr-b0`）在 macOS Tahoe 26 上的 `AirportItlwm` 源码补丁、API 83 固件完整性校验与实机验收基线，仓库内**不入库**任何固件或 `.kext` 二进制。

## 上游基线与补丁队列

锁定源码基线见 [dependencies.lock.json](../dependencies.lock.json) 的 `AirportItlwm` 条目（`VedCloud/Meteor-Lake-Xe-LPG-Metal-Graphics` @ `62de794b8a810c51369901a5b98579a4dfb17db9`）。两份补丁按以下顺序均可无冲突应用（且互不重叠）：

1. [`laobamac-upstream.patch`](laobamac-upstream.patch)（`Upstream-Status: Backport`）：回移纯原生 macOS 仓库 `laobamac/itlwm` 四项关键修复：
   - **PR #36 (`7204c69`)**：WPA2/WPA3 过渡模式关联（识别 AKM 6 `PSK-SHA256` 与 AKM 24 `SAE-EXT-KEY`、转换时剥离 RSNXE IE 244、`ieee80211_choose_rsnparams` 仅在支持 MFP 时优先 SHA-256 AKMP）。
   - **PR #32 (`94f9007`)**：VHT 160MHz/80MHz 与 HT40 非法信道定义前置校验与逐级退避，防止固件调谐断言。
   - **PR #34 (`f9a3e48`)**：VT-d RX bounce buffer 仅拷贝固件实际写入字节并清零尾部（`bus_dmamap_rx_data` / `bus_dmamap_read_used` / `iwx_rx_buf_used`），以及 `iwx_poll_bit` 过滤 PCIe 唤醒过渡期 `0xffffffff` 全 1 读数。
   - **PR #33 (`1dd7ce2`)**：关联态扫描时序（默认整段 120 TU 驻留避免被动信道默认分片，正确传递 `suspendTU`）。
2. [`api83.patch`](api83.patch)（`Upstream-Status: Inappropriate`）：MateBook 14 `ma-b0-hr-b0-83` 板级适配与 Gen3 TVQM 队列上限清理：
   - HR-B0 无外部 PNVM 启动路径、`flmh_links` 原子链路槽、9 项 `sc_tid_data` 越界防护（`static_assert(kTidTableCount == 9)`）、关联态 beacon filter 与 MFP 密钥标志、默认启用 `itlwm_mtl_internal_aux`（显式传 `=0` 可关闭）、静默 `0xf8` 100 TU 通知刷屏。
   - **移除 `AIRPORT_VTD` 256 帧临时上限**：在 `iwx_tvqm_alloc_txq` 中对启用 VT-d 预分配 `ItlDmaArena`（32 MiB）的 Gen3 设备（`sc_device_family >= IWX_DEVICE_FAMILY_AX210`）解除 `#ifdef notyet` 限制，起始申请 `IWX_MIN_256_BA_QUEUE_SIZE_GEN3`（1024 TFD，支持完整 256 帧 A-MPDU 聚合）；同步修复 `iwx_tvqm_enable_txq` 将 `bus_dmamap_create` 的 `ENOMEM` 误转 `-EIO` 的缺陷，使多 TID 触发 32 MiB arena 压力时可按 `1024 → 512 → 256` 自动安全降级。非 VT-d 传统路径保持 256 TFD。

应用校验（离线）：

```sh
git -C /path/to/VedCloud-checkout apply --check \
  matebook14-native/drivers/integrations/wireless/laobamac-upstream.patch \
  matebook14-native/drivers/integrations/wireless/api83.patch
```

## API 83 固件校验

将目标固件放置在本地临时目录后，使用 [`check.py`](check.py) 对照 [dependencies.lock.json](../dependencies.lock.json) 中的锁定摘要校验：

```sh
python3 -B matebook14-native/drivers/integrations/wireless/check.py /path/to/iwlwifi-ma-b0-hr-b0-83.ucode
```

预期输出 `API83 SHA256 OK`（对应 SHA-256 `03b67d28b4916634c544e057abdc46b15b636a85064df993ca431fd92fe4a835`）。

## 离线验证与实机签收清单

**已离线验证**：
- `git apply --stat` 与锁定上游源码（`62de794b`）`git apply --check`（单补丁与双向叠加均干净通过）。
- [`test_wireless.py`](../../../tests/test_wireless.py) 覆盖 `check.py` 校验逻辑、两份补丁关键不变量及依赖锁一致性。

**待下一批实机编译重启签收（无实机数据前不得标记完成）**：
- [ ] **高聚合 TX**：802.11ax 160MHz/80MHz 环境下连续大流量上传（如 `iperf3 -P 4 -t 60`），确认 `iwx_tvqm_alloc_txq` 成功启用 >256 TFD 队列（或压力下正常 `-ENOMEM` 退避），无系统卡顿、无固件 assert。
- [ ] **WPA2/WPA3 过渡与扫描**：连接 WPA2/WPA3-Personal 过渡模式 AP 与 160MHz 路由器无关联失败；关联状态下触发 Wi-Fi 扫描不出现秒级断流。
- [ ] **AWDL 与 AirDrop**：确认 `awdl0` 启用且与主 AP 共存不断流；与 iPhone/Mac 完成双向 AirDrop 文件传输（小图与 ≥100 MB 文件各一次）。
- [ ] **Handoff 与通用剪贴板**：在同一 Apple ID 下完成至少一条双向 Handoff 接力与跨设备通用剪贴板粘贴。
- [ ] **睡眠/唤醒恢复**：至少连续 3 轮合盖/睡眠唤醒后，Wi-Fi（含 `0xffffffff` PCIe 恢复轮询）与蓝牙外设均自动重连，无内核日志刷屏或手动开关网卡需求。
