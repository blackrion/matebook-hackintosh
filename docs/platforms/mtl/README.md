# Meteor Lake Xe-LPG on macOS Tahoe

The development machine is a Core Ultra 5 125H (8086:7D55) driving a 2880 × 1920 internal eDP OLED at 120 Hz. Graphics 12.70, Media 13.00 and Display 14.00 have separate responsibilities. The BMG-G21 baseline uses discrete VRAM and different engine versions. Keep command encoding, cache policy and display capability checks platform-specific.

[Design and milestones](../../design/DESIGN-meteor-lake.md) · [Frame path and validation](120hz-and-zerocopy.md) · [Development tools](../../../tools/README.md)

## From PCI discovery to display

| Milestone | Implemented path | Open acceptance work |
|---|---|---|
| M0 | `kernel/IntelXe/xe_platform.cpp` selects the device descriptor. Probe and firmware checks precede queue setup. | Compare cold boots and firmware revisions. |
| M1 | `IntelXe.cpp` and `xe_core.cpp` manage GPU mappings, GuC queues and completion. UMA uses system pages with explicit CPU/GPU ownership. | Exercise eviction, teardown, reset and delayed fences under memory pressure. |
| M2 | `user/xemac`, patched ANV and `nullmoth/plugin` connect Vulkan resources to Metal objects. The shared IOSurface path carries layout and synchronization across processes. | Validate CPU locks, alias lifetime, Metal applications and mixed graphics/compute. |
| M3 | `IntelXeFB` publishes the panel and supplies VBlank callbacks. NMXAccel submits presents and receives flip completion. | Prove interrupt-only pacing during animation, direct scanout and recovery after faults. |
| M4 | Media GT1 has its own engine and firmware state. Check `debug.intelxe.state` for HuC and VCS and inspect `debug.intelxe.media_slpc` separately from render frequency. | Validate hardware decode and encode per codec, first-frame latency and S0ix resume. |

## Read-only inspection

Run `bash tools/mtl/xe-mtl.sh status` from the repository root. It needs neither a build bundle nor root. Compare each loaded kernel UUID with its own installed x86_64 binary before attributing observations to a build. `UNKNOWN` means one side is missing or unreadable. `DRIFT` means both were read and differ. The user-space NVMTLDriver disk UUID alone cannot identify the image mapped by WindowServer.

Check the effective `surfvram` mode, import counters and framebuffer capability together. A panel running at 120 Hz can repeatedly scan the previous buffer. Measure fresh flip completions and display interrupts separately. Missing optional sysctls leave an evidence gap on older builds.

Offline host fixtures exercise encoding, layout, timing math and CLI behavior. They cannot establish panel behavior, BMG hardware parity or equivalence to an Apple GPU. Record OS build, driver UUIDs, display mode, power source, workload and sampling interval for each hardware comparison.
