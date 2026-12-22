# Following a 120 Hz frame on Meteor Lake

At 120 Hz the interval between scan starts is 8.333 ms. A producer that finishes just after the latch deadline can miss a refresh even if its own execution took less than one interval. Keep the GPU completion, plane latch and transaction completion timestamps distinct.

## Hardware frame cadence and swap activity

`xe-mtl.sh status` reads `debug.intelxefb_frame_trace_summary` when available. Within one epoch, divide `scan_dhw1` by `max(1, scan_n - 1)` for R_scan and `flip_dhw1` by `max(1, flip_n - 1)` for R_flip. Both sysctl rates use integer per mille. Compare counter deltas within a sustained animation. A static desktop can scan continuously with no new picture. Immediate, aborted, timed-out and faulted flips are excluded. The p99 uses physical completions in the retained portion of the current epoch.

`debug.intelxefb_frame_trace` exports the active UMA pipe as a little-endian `xft::Snapshot` from `kernel/IntelXeFB/IntelXeFrameTrace.h`. Validate XFT1, version 1, record size and capacity. Sequence numbers begin at one, with slot `(seq - 1) % 256`. Scan and present events can update the same slot. Retry busy snapshots and restart differences at epoch changes. Totals span epochs. A period change or a scan jump over 1024 frames starts a fresh epoch.

On MTL, an accepted WindowServer pending mark on a scanout binding or a direct flip renews `debug.intelxe.disp_swap_hold_ms` (120 ms, 0 disables, maximum 1000). The initial `disp_swap_wake_ms` (45 ms, maximum 500) runs once per burst. `disp_swap_floor_mhz` and `disp_swap_wake_mhz` default to automatic and respect the SLPC ceiling. Other leases may keep the floor raised after expiry. Inspect `disp_boost_stats` for starts, renewals and expiries.

The `wait_src` suffix in `debug.nmxaccel_present_window` separates display waits from other surface waits. Maxima and pending deadline timeouts accumulate since reset, including failed transactions. The preceding mark, flip and total distributions retain their 256-completion window. A historical 77.1 ms peak alone cannot identify its caller.

## Wave E1 — shared rendering

The test configuration requires `intelxe_surfvram=2`. Check the effective value in `debug.intelxe.surfvram`. A boot argument alone cannot establish that the producer and WindowServer negotiated the same layout.

1. NVMTL and ANV request a shareable UMA backing for an eligible IOSurface. Version 2 conveys Tile4 layout support. Validate format, pitch, allocation extent and reader capability before sharing. Preserve linear handling for unsupported cases.
2. WindowServer tries to import the producer backing. The GPU producer publishes pending work and a matching ready sequence. Keep references until the relevant fence has completed, including during unbind or process teardown.
3. GPU consumers reuse the physical pages. A CPU reader needs current linear bytes. Resolve dirty tiles on demand using the Gen12.5 BCS path where eligible and synchronize CPU writes before subsequent GPU reads. Keep the BMG encoder covered by its independent golden vectors.

During repeated composition check `debug.intelxe.surfvram_stats` for successful imports, layout refusals, live Tile4 bytes and page transfers. Compare pixel content after CPU locks, partial writes and re-import. Expect no per-frame CPU readback for a GPU-only workload and bounded live memory after clients exit.

## Wave E2 — direct display

Display 14 uses a display page table (DPT) to describe system pages for a tiled plane. The GGTT mapping of the table and the pixel entries have distinct caching requirements. Retain both until the plane has stopped referencing them.

For frame zero, qualify the allocation before first use. Check `IntelXeFBTile4Scanout` and the NMXPresent capability reply. A legacy two-word reply cannot grant Tile4. Bind an eligible uncompressed surface, validate the alias and address against the scanout slot, and skip the scan copy only on a match. A copy into a dedicated tiled buffer still consumes bandwidth. Proving full zero-copy requires tracing the same backing through every stage.

Program Tile4 watermarks with the plane update before arming the surface. Check the live surface at VBlank before retiring the previous mapping. On a display fault, `serviceFault()` withdraws capability and returns to a safe path. Kernel validation remains authoritative during the NVMTL cache interval. Active callers refresh the property at most once per second of uptime, including after an initially absent service. This check does not force an in-flight buffer to rebind.

Validate the first latch, repeated flips, fault fallback and requalification independently. Inspect `debug.intelxefb_tile4_stats` when available. Require no unexpected faults, underruns, stale images, premature unpins or extra copies on the direct path.

## Measurement procedure

Capture `bash tools/mtl/xe-mtl.sh status` before and after identical drag and animation workloads. Separate cold start, steady motion and the first interaction after idle. Compare counter deltas within the same boot and wake epoch. Confirm the interrupt source, advancing pipe frames, callbacks and flips in `debug.intelxefb_pacing`. Target zero new polling fallbacks and late flips during sustained motion.

`debug.nmxaccel_present_us` retains cumulative count, average and maximum. `debug.nmxaccel_present_window` samples the last 256 completed transactions across heads, about 2.13 seconds at 120 completions/s. A privileged write of `0` clears only this window. The first completion afterward can belong to an already pending transaction. The status command never resets counters.

| Column | Interval measured |
|---|---|
| mark | Time inside `nvSurfWaitReadyDue` |
| flip | Arm to observed latch |
| total | Present to transaction finish |

Each column reports valid sample count, nearest-rank p50/p95/p99, maximum and counts strictly above 8,333 and 16,667 µs. Missing stages are omitted. The two counts overlap. A p99 latency describes the slow tail. Measuring 1% low FPS or actual dropped frames requires frame intervals and latch evidence. Preserve repeated snapshots for workloads longer than the window.

## Latency and recovery work still open

1. **Pending mark.** A 77 ms maximum localizes a long wait in `nmxPresent` to the producer-ready path. It cannot separate GPU execution from delayed user-space publication. Correlate submit, fence signal, ready notification and worker wake by sequence. Move toward kernel fence callbacks with generation checks, bounded failure handling and safe retention of the previous frame.
2. **VBlank phase.** Read FRMTMSTMP, TIMESTAMP_CTR and FRMTMSTMP again. If the stamp changed, resample the counter once. Unsigned subtraction handles wrap. Zero period or age beyond two frames yields unknown phase. During eDP PSR idle a stale stamp can be genuine. Compare `vbl_nophase` at wake with steady motion and correlate `vbl_miss` with pending work.
3. **SLPC.** Compare `disp_boost_stats` grants, step changes and expiry against sensor frequency and deadline misses. Evaluate a bounded pre-boost at submission for predicted heavy frames, with cancellation on completion or suspend. Measure idle cost and thermal behavior alongside latency.
4. **VideoToolbox.** Evaluate a separate Registrar for codec discovery so first display work does not wait on media initialization. Measure registration, first session and first decoded frame separately. Verify hardware selection and recovery from registrar failure.
5. **S0ix.** Quiesce submissions, drain flips and retain live mappings. On resume restore power and clocks, verify CDCLK and DMC readiness, retrain eDP as needed, rebuild DPT mappings and watermarks, then arm and verify the first live frame. Rebaseline timestamps and IRQ delivery before reopening presents. On timeout keep the safe surface and report the failing stage. Exercise repeated cycles with and without active media.
