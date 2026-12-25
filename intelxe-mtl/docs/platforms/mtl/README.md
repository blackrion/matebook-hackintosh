# Meteor Lake Xe-LPG on macOS Tahoe

The development machine is a Core Ultra 5 125H (8086:7D55) driving a 2880 × 1920 internal eDP OLED at 120 Hz. Graphics 12.70, Media 13.00 and Display 14.00 have separate responsibilities. The BMG-G21 baseline uses discrete VRAM and different engine versions. Keep command encoding, cache policy and display capability checks platform-specific.

[Design and milestones](../../design/DESIGN-meteor-lake.md) · [Frame path and validation](120hz-and-zerocopy.md) · [Development tools](../../../tools/README.md)

## From PCI discovery to display

| Milestone | Implemented path | Open acceptance work |
|---|---|---|
| M0 | `kernel/IntelXe/xe_platform.cpp` selects the device descriptor. Probe and firmware checks precede queue setup. | Compare cold boots and firmware revisions. |
| M1 | `IntelXe.cpp` and `xe_core.cpp` manage GPU mappings, GuC queues, per-channel wait wakeup (`xe_waitchan.h`) and direct submission. UMA uses system pages with explicit CPU/GPU ownership. | Root-cause `fallback wakeups` / missed IRQs (`irq_wake`/IRQ filter); qualify and enable `tlb_inring`, `bind_async` and `ANV_UFENCE`; exercise eviction/reset under pressure. |
| M2 | `user/xemac`, patched ANV and `nullmoth/plugin` connect Vulkan resources to Metal objects. Lazy pipeline/translator init cut `MTLCreateSystemDefaultDevice()` to ~31 ms and first-frame cold start to ~243 ms; shared Tile4 IOSurface carries cross-process layout/sync. | Add system read-only prewarmed `seed.nvpc`/shader cache, out-of-process compiler service (`MTLCompilerService`-style) and direct Rust AIR bitcode decoding to drop the `libLLVM` `.ll` text roundtrip. |
| M3 | `IntelXeFB` publishes the 2880×1920@120 Hz panel with DPCD backlight, DMC v2.23, HDR readiness, VRAM pool shutdown-stall mitigation, and opt-in 10-bpc eDP direct output (`IntelXeBpc10`). `NMXAccel` submits presents and receives flip completions. | Qualify `nmxaccel_depth=2` to eliminate real-desktop `vbl_miss`, implement `plane_gamma`/CTM (`color_unhandled` → 0), fix VRR TG watermarks, enable PSR2/FBC/DC5-6 for `PC3–PC10`, and replace contiguous `VramPool` with scatter-gather GGTT pages. |
| M4 | Media GT1 runs hardware H.264/HEVC/AV1 decode and encode via VideoToolbox (`20/20` 1080p AV1 pass, `-24~52%` decode CPU, zero `MESA: warning` stderr). | Validate sustained 4K/multi-stream playback, S0ix media resume, and system-wide cold VideoToolbox registration boundaries. |

## Read-only inspection

Run `bash tools/mtl/xe-mtl.sh status` from the repository root. It needs neither a build bundle nor root. Compare each loaded kernel UUID with its own installed x86_64 binary before attributing observations to a build. `UNKNOWN` means one side is missing or unreadable. `DRIFT` means both were read and differ. The user-space NVMTLDriver disk UUID alone cannot identify the image mapped by WindowServer.

Check the effective `surfvram` mode, import counters and framebuffer capability together. A panel running at 120 Hz can repeatedly scan the previous buffer. Measure fresh flip completions and display interrupts separately. Missing optional sysctls leave an evidence gap on older builds.

Offline host fixtures exercise encoding, layout, timing math and CLI behavior. They cannot establish panel behavior, BMG hardware parity or equivalence to an Apple GPU. Record OS build, driver UUIDs, display mode, power source, workload and sampling interval for each hardware comparison.
