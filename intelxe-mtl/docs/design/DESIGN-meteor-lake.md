# Meteor Lake Xe-LPG on Tahoe

Target 8086:7D55, Core Ultra 5 125H, Tahoe 26.7.3 (25G342), internal 2880×1920 OLED at 120 Hz.
## Implementation status

The table supersedes the original planning language below. Bare kernel paths are relative to `kernel/IntelXe/`.
See the [platform guide](../platforms/mtl/README.md) for the current validation procedure.

| Stage | Code in tree | Still to verify on hardware |
|---|---|---|
| M0 | `xe_platform.cpp`, `xe_probe_ids.inc` | Stepping and firmware matrix |
| M1a/b | `IntelXe.cpp`, `xe_core.cpp` queue and system memory paths | Reset under pressure, CPU/GPU coherency |
| M2 | `mesa/intelxe.diff`, `nullmoth/plugin/nvmtl_vk.c` | ANV and Metal workload coverage |
| M3 | `../IntelXeFB/IntelXeFB.cpp`, `IntelXeFBPacing.h` | Sustained IRQ pacing and panel resume |
| M4 / Media GT1 | `IntelXe.cpp`, `xe_core.cpp` media engine paths | Codec coverage, power transitions and S0ix |
| Wave E1 | `uapi/intelxe_surfvram_kabi.h`, `xe_core.cpp`, `nvmtl_vk.c` | Cross-process Tile4 reuse and CPU readback |
| Wave E2-K2 | `../IntelXeFB/IntelXeFB.cpp`, `../IntelXeFB/IntelXeUma.h`, `nvrm-accel.cpp` | First-frame DPT latch, watermark and fault recovery under load |

The following sections preserve the original design rationale and proposed acceptance criteria.

## Platform boundary

`xe_probe_ids.inc:16` → `xe_platform.cpp:268` → `mtl(1270):119–143`. Compare `lnl():145`
and `bmg():174`. The table uses this tree's descriptors and the target display versions.

| Property | MTL | BMG G21 | LNL |
|---|---|---|---|
| Graphics / media / display | 12.70 / 13.00 / 14.00 | 20.01 / 13.01 / 14.01 | 20.04 / 20.00 / 20.00 |
| BAR2 | GSM then DSM | VRAM aperture | GSM then DSM |
| PPGTT highest level | 3 | 4 | 4 |
| Default WOPCM | 4 MiB | 8 MiB | 8 MiB |
| PAT entries / UC MOCS | 5 / 9 | 28 / 3 | 32 / 3 |
| Flat CCS | no | yes | yes |
| Wa_15015404425 | off | off | on |
| Wa_22019338487 | off | primary, 1100 writes | media, 63 writes |

MTL shares Display 14 with BMG. Reuse plane and timing code after checking port and panel differences.
LNL's display 20 AUX remap and MMIO flush workaround do not apply. MTL has two GTs per tile,
46-bit DMA and 48-bit virtual addresses. Compute engines (CCS) and Flat CCS compression are independent.

## M0 probe trace

1. **Identity** — `xe_probe.cpp:493–629`. GMD_ID at 0xd8c, 0x380d8c and 0x510a0 gives
   architecture [31:22] × 100 + release [21:14]. The known descriptor overrides BAR2 presence.
   LMEM_INIT, PCODE_SCRATCH0 and tile-range reads stay in the discrete branch. Graphics ≥12.50
   uses 8 MiB of 8-byte GSM entries for 4 GiB at 4 KiB/page. Separately, `xe_memregion.h:70–123`
   requires GGMS 3, decodes GMS (0–4 in 32 MiB units or f0–fe in 4 MiB steps starting at 4 MiB),
   subtracts STOLEN_RESERVED[9:7]'s WOPCM allocation and checks BAR length. Wa_14019821291
   truncates the usable DSM at an in-range media GSCPSMI_BASE (0x38880c, low six bits cleared).
   Invalid sizing is diagnostic here. M1 must refuse stolen allocations on failure.
   Lit planes reserve estimated GGTT intervals regardless of DM. Stage 1 logs the first raw PTE.
   Only discrete DM runs influence the VRAM test. On MTL bit 1 may indicate stolen device memory
   ([xe_ggtt.c](https://codebrowser.dev/linux/linux/drivers/gpu/drm/xe/xe_ggtt.c.html#70)).
   A first PTE alone cannot establish framebuffer ownership.
2. **Forcewake** — `xe_probe.cpp:322–347,634–699`. Request GT 0xa188, poll 0xdfc, repeat
   with +0x380000 on GT1. Render 0xa278/0xd84 is primary only. Record raw EU 0x9134,
   geometry/compute DSS 0x913c/0x9144 and FUSE4[19:16] at 0x9114. Media 0x389140
   uses positive VDBOX[7:0] and VEBOX[19:16] masks. Compact logical indices preserve physical
   holes. Media engines are listed and excluded from primary submission. Verify actual masks on silicon.
3. **GuC** — `xe_probe.cpp:390–482,735–977`. The 64 MiB window [0xf6c00000,0xfac00000)
   lies below the 0xfec00000 ceiling. Refuse a lit overlap or nonuniform PTEs, save 16,384 entries.
   Use mapped 39-bit DMA addresses with PRESENT only and GUC_TLB_INV_CR. The [Linux rules](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/xe/xe_wa_oob.rules)
   and `xe_ggttwa.h:34` exclude 1270/1300 from Wa_22019338487.
   `build.py:71–88` checks the pinned 320,320-byte mtl_guc_70.bin 70.53.0.
   `xe_probe_css.h:21–37` checks CSS arithmetic and private area bounds. The DMA copies
   header plus microcode to WOPCM +0x2000. RSA-3072 uses the GGTT pointer after the upload.
   Wait for READY 0xf0, configure six CT KLVs, then enable CT. H2G is 4 KiB and G2H 64 KiB.
   CT enable alone does not prove a context ran.

   **P1 fixed.** Previously a locked size could pass despite an invalid base or end.
   [xe_wopcm.c](https://codebrowser.dev/linux/linux/drivers/gpu/drm/xe/xe_wopcm.c.html#89)
   allows BIOS layouts up to 8 MiB. Preserve both locked values, require 16 KiB below GuC
   with HuC absent, room for upload + 24 KiB and 36 KiB above. Unlocked MTL uses base
   0x4000 and size 0x3f3000. Verify size lock before writing offset. A partial lock fails closed.
4. **Store** — `xe_probe.cpp:1008–1086`, `xe_probe_lrc.inc:14,46,260,372`.
   **P1 fixed.** [Linux reg_offsets](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/xe/xe_lrc.c#L593)
   selects MTL RCS for render, Gen12 XCS for copy and DG2 XCS for compute. Compute previously
   inherited render LRIs. Bases start at 0x2000, 0x22000 and 0x1a000 respectively.
   RCS/CCS need 14 pages each including PPHWSP, BCS two. The ring adds four pages.
   MI_STORE_DATA_IMM selects GGTT, target + 4 × engine index, upper address zero.
   UC MOCS 9 belongs to MTL cache programming. The probe's Xe2-only shim field stays clear.
5. **Visibility** — `xe_probe.cpp:1065–1109`, `IntelXe.cpp:1850`. No shared LLC assumption.
   Flush the initialized target and image, clflush before each volatile poll and flush the whole
   target page again before checking engine signatures. flushRange ends with mfence. No extra WC
   mapping is needed for this test. Integrated readback returns before the BAR2 job.
9. **Release** — `xe_probe.cpp:1160–1198,1443`. **P0 fixed.** Previously a forcewake or
   reset failure could free memory still addressable by GuC. Require GDRST bit 3 clear and
   MIA reset status, reject all-ones reads, hold wake through PTE restore, posting read and
   invalidation, then drop DMA references. Retry stage 9 on failure. A failed final stop retains
   allocations until reboot. Re-entry cannot overwrite live contexts. No display writes or full
   GT reset. This restores the GGTT window only, without promising a full PCI/GT state rollback.

## M1a — kernel objects and the first primary queue

Implement in dependency order. Preserve the discrete branches and keep normal matching unchanged.

1. **Address ownership.** Split `xe_core.cpp:2014–2055 bringUp` before firstBatchSetupOnly.
   Replace the integrated refusal only after the system path exists. Skip vramUsableEnd (:1922),
   buddies and whole-BAR WC mapping. Build a page-aligned stolen range manager from
   xeStolenDecodeIgfx, exclude all GOP runs and firmware reservations, track intervals by offset,
   reject overflow and double allocation. Keep stolen private to display. Reserve live GGTT ranges
   before placing fixed bootstrap objects. Refuse collisions. In `IntelXe.cpp:1954,2043,2500`
   map ordinary objects through ggttMap with retained IOVAs, clear DM and replay after resume.
   Never feed system addresses to ggttMapVram.
2. **PPGTT.** At `xe_core.cpp:2854–2915`, give PtNode a mapped page owner, CPU pointer and
   DMA address. Branch ptPageAlloc/ptPageFree by region. Zero pages and use WC plus ordering
   or WB plus explicit flush before publishing parent entries and invalidating. Convert scratch
   setup, nullLeaf (:2936), ptReplace (:3045), splits and dumps away from vram64 on UMA.
   Clear PPGTT DM bit 11 throughout. Use vmMaxLevel in ptNodeNew (:3261) and all walkers.
   Level 3 means three directory levels **plus** the level-0 leaf, four 9-bit indices plus
   12 offset bits. Test the top of 48-bit VA, scratch holes, failed binds and deferred free
   after both job fences and TLB acknowledgement.
3. **Context capacity.** Reuse lrcAlloc's system branch (`xe_core.cpp:3470–3490`).
   The 0x8000 limit and stride (:3618–3627) reject a 0x12000 MTL render/compute allocation.
   Size slots by platform and recompute pool boundaries in `IntelXe.h:286–324`. With 4096
   slots at 0x12000 the pool starting at 0x02000000 ends at 0x14000000, overlapping today's
   media area. Relocate dependent ranges or allocate dynamically. Assert disjointness including
   the last slot. Share the class selector with :3656 and `IntelXe.cpp:3428,3612`, translating
   DRM to GuC classes first. Update ADS state sizes, golden buffers and context root descriptors.
4. **Firmware and UM.** Extend `build.py:63–88` with a shared pinned image lookup by stem,
   independent of optional probe packaging. In `IntelXe.cpp:1109,2690,2808–2824,2850` select
   image, length and CSS together. Require MTL GuC, defer MTL HuC checks to M4, preserve BMG
   validation. Apply the probe's layout checks and pre-Xe2 shim. When enabling UM, allocate
   one aligned contiguous power-of-two system block. Validate one continuous device address
   range, populate ADS queue bases by offset and map the same block UC via ggttMap.
   Keep it pinned through reset, unwind after quiescence. Leave UM disabled if unsupported.
5. **Platform gates.** In `IntelXe.cpp:503,1231,1618,1652` gate BMG telemetry, ReBAR,
   mailbox readiness and LMEM polling. Skip Xe2 CLOS, Wa_16023588340 and FF_MODE tuning
   at `xe_core.cpp:2042–2054`, VRAM snapshots (:9591–9691) and discrete L2 flush
   (`IntelXeClient.cpp:195`). Restore system mappings and program only applicable GT state.
6. **Tester last.** Model `build.py:38,117` on G31 with a separate 0x7d558086 personality.
   Scope `intelxe_allow_mtl` to 7D55 in `IntelXe.cpp:1098–1108`, since the MTL descriptor
   covers five IDs. Require the boot argument, expected GMD IDs and no competing probe.
   Keep FB inactive until M3. Add negative tests for missing argument, sibling IDs and missing
   firmware to platform_test and `tools/parity/devices.py`. Require a primary kernel store
   on each enabled class, reset and repeat before exposing clients.

## M1b — user buffers and cache policy

* `IntelXe.cpp:1831 programPatMocs` must dispatch before any production queue uses its
  indices. Port [xelpg_pat_table](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/xe/xe_pat.c#L103)
  (0 WB, 1 WT, 2 UC, 3 WB one-way, 4 WB two-way) and [mtl_mocs_desc](https://github.com/torvalds/linux/blob/master/drivers/gpu/drm/xe/xe_mocs.c#L424)
  including L3 controls and unused entries. Apply Linux GT, engine and context rules selected
  by IP, stepping and class on initial load and reset. Test register traces against matching
  xe rules. Replace Xe2 masks in `xe_core.cpp:8232 patCheck`. Userptr needs 3 or 4.
  GGTT has only two PAT bits. Reject unsupported compression and indices ≥5.
* `xe_core.cpp:11544–11608 GEM_CREATE` must accept only system placement, reject VRAM flags,
  preserve cpu_caching and allocate zeroed pages via allocSys. Propagate WC from xeClientMemory
  (:9189) through `IntelXeClient.cpp:179–182` and `user/xemac/xemac.c:1590`. Separate
  cache mode from the bit-63 BAR marker. Enforce one cache policy across aliases and imports.
* Replace migrateInit's identity map (:5995) and vramClearInit (:6063) with bounded source
  and destination PTE windows over pinned DMA runs. Invalidate after remapping, fence before
  recycling, clear before exposure. Omit Flat CCS operations. Test fragmented runs crossing a
  window, zero reuse, WB/WC CPU↔GPU round trips and allocation failure under pressure.

## M2 — ANV and Metal

* Check `xe_core.cpp:7495,7521,7538` against the real 7D55 query stream. Return system
  instance 0, near mask 1, no VRAM, 48-bit VA, actual topology and only usable queues.
  The repository carries patches (`mesa/intelxe.diff:2471`), not a full Mesa checkout.
  In the applied tree check iris_pci_ids.h, intel_device_info.c, anv_physical_device.c and
  xe/anv_device.c for MTL enumeration, one DEVICE_LOCAL system heap and WB/WC types.
  Trace GEM_CREATE → VM_BIND → EXEC → fence through xe/anv_kmd_backend.c.
* Cache Vulkan INTEGRATED_GPU per device. In `nullmoth/plugin/nvmtl_vk.c:1462,1721,2337,9633`
  select compatible HOST_VISIBLE | HOST_CACHED memory for Shared and Managed, prefer coherent,
  honor explicit flush/invalidate otherwise. Bypass the VRAM wall, spills and eviction while
  retaining system budget checks. In `NVMTLDevice.m:1198–1225,2819` use one mapped Managed
  allocation, keep synchronization semantics and return hasUnifiedMemory. Verify Vulkan
  compute and Metal Shared/Managed round trips without a shadow or SURFACE_VRAM.

## M3 — internal display

* In `kernel/IntelXeFB/IntelXeFB.cpp:4124–4156,4231 adoptFirmwareMode`, preserve firmware
  clocks, link, DSC and panel power. Walk every GGTT PTE of the linear GOP surface. Require
  PRESENT, consistent DM, contiguous addresses and bounds within decoded DSM for stolen adoption.
  Subtract gpuBase from the masked device address once. CPU address = BAR2 + 8 MiB + DSM offset.
  Refuse unknown system backing. Keep the original surface pinned for rollback.
* Replace `xe_core.cpp:9842 xeDispVramAlloc` on UMA with pinned system pages and contiguous
  GGTT space. Use the same lifetime for cursor storage at FB :3337/3368. Validate linear scanout
  first, then Tile4 stride, tile alignment and plane control. At :2114–2133 wait for rendering,
  arm the surface last and retire the old pin after latch. Check 8.33 ms vblank intervals,
  underruns and cursor motion at native 120 Hz before allowing mode changes.
* Use FB dpcd (:4587) on the detected eDP AUX channel (`IntelXeDisplayPlan.h:42`).
  Confirm the panel-specific 0x340 interface, transfer width, range and enable sequence from
  caps and known-good panel traces before writing. Preserve initial brightness, serialize AUX
  with power transitions and restore on wake. Disable control on unsupported panels or AUX failure.

## M4 — media and power

At `IntelXe.cpp:1783,3671,3694,3795` bring up GT1 at +0x380000 with independent wake,
WOPCM, ADS, CT, interrupts and reset. Use the actual media fuse mask and MTL XCS images
in mediaFirstBatch (:3980). Add pinned mtl_gsc_1.bin and mtl_huc_gsc.bin per
`xe_platform.cpp:136–140`. Implement GSC proxy and authenticated HuC sequencing at
hucUpload/hucAuth (:3836/3866) before advertising dependent codecs. Validate decode output
and fence ordering via `videotoolbox/vtdirect.c:99–124`, then encode and concurrent rendering.
Enable SLPC per GT (:3888/3932), validate idle and wake, reload display DMC as needed and
repeat suspend/resume with active video. A media failure must leave primary rendering and eDP usable.

## Evidence and remaining checks

Baseline 24 IntelXe and six FB host binaries passed. After M0 the additional
`tests/probe_mtl_test.cpp` covers layout boundaries, reset evidence and class selection.
`tests/probe_css_test.cpp` ran against the available pinned MTL image. Device parity and both
kext builds passed. Hardware-only dupimport and night scripts were excluded. On a tester,
capture stages 1–5 and 9, compare pre/post window contents and live plane registers, check
the image stays visible and repeat after release. Repeat on BMG before enabling any M1 match.
