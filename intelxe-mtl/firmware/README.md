# Firmware

`IntelXe.kext` requires **four** pinned images (including Meteor Lake GuC and HuC even with `--no-probe-guc`):

| File | Platform / Engine | Version | Path (`linux-firmware`) | sha256 |
|---|---|---|---|---|
| `mtl_guc_70.bin` | Meteor Lake GT0 & GT1 | GuC 70.53.0 | `i915/mtl_guc_70.bin` | `7794f0b6abe5fcd9c6f47035dafe2199f30a6e7d230bd5a53fbf8005a60e5911` |
| `mtl_huc_gsc.bin` | Meteor Lake Media GT1 | HuC 8.5.4 (GSC CPD layout) | `i915/mtl_huc_gsc.bin` | `3ea23f39e946122d1446565d1a07c0866bf3e3c8819b43134925371d877ca4cd` |
| `bmg_guc_70.bin` | Battlemage (Arc B580/B570) | GuC 70.72.1 | `xe/bmg_guc_70.bin` | `de81c75f46a127c33cd59f604d800e9ffc7ed3495967ba0d8767cd6985ab398b` |
| `bmg_huc.bin` | Battlemage (Arc B580/B570) | HuC 8.2.10 (GSC CPD layout) | `xe/bmg_huc.bin` | `747452aa8c4ed7760c68a80f3d913eafde9304d6f4db481e3f2aebb0a818bf15` |

The two Battlemage images come from [linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware) (`xe/`) under `LICENSE.xe`, copied here unmodified from linux-firmware's `LICENSES/LICENSE.xe`.

The two Meteor Lake images (`mtl_guc_70.bin` and `mtl_huc_gsc.bin`) come from `i915/` under `LICENSE.i915`. XeProbe shares `mtl_guc_70.bin` with the opt-in `IntelXe-MTL` personality (`-intelxe_allow_mtl`), and `kernel/IntelXe/build.py` embeds both `mtl_guc_70.bin` and `mtl_huc_gsc.bin` unconditionally.

## Pending Meteor Lake firmware (not yet fetched or embedded)

`kernel/IntelXe/xe_platform.cpp` also declares two Meteor Lake images that are **not yet fetched by `fetch.sh` or embedded in `IntelXe.kext`**:

| Declared path (`xe_platform.cpp`) | Target | Status |
|---|---|---|
| `i915/mtl_gsc_1.bin` | Media GT1 GSC (102.1) | Pending (`xe_platform.cpp` notes `GSC pending`; HuC currently runs via clear-media / GuC path) |
| `i915/mtl_dmc.bin` | Display 14.00 DMC | Pending (not yet loaded by `IntelXeFB`; needed for full DC5/DC6 / S0ix power states) |

The blobs themselves are **not committed**. To get them, run:

```sh
firmware/fetch.sh                          # from linux-firmware tag 20261019
LINUX_FIRMWARE_REF=<tag> firmware/fetch.sh # from another tag or commit
```

The script checks the sha256 values above, and `kernel/IntelXe/build.py` checks them again. The default tag is pinned because linux-firmware `main` moved Battlemage to GuC 70.83.0 on 14 Nov 2026; a newer tag fails the check on purpose. Bring the kext up on the new version first, then change the tag and the sha256 values together.

The B580 has no GSC for HuC. The media GuC authenticates the HuC: HUC_KERNEL_LOAD_INFO reads `0x00500001` (running) after `AUTHENTICATE_HUC`.

## XeProbe's GuC images

XeProbe ([docs/PROBE-MODE.md](../docs/PROBE-MODE.md)) loads a GuC in stage 3 on Intel GPUs that IntelXe does not drive
yet. `build.py` builds in every `<stem>_guc_70.bin` it finds next to the Battlemage files. `probe-guc.sha256` pins one
image per family to linux-firmware tag `20261019`:

| File | linux-firmware | GuC | Families |
|---|---|---|---|
| `tgl_guc_70.bin` | `i915/` | 70.49.4 | TGL, RKL, ADL-S, RPL-S, ADL-N |
| `adlp_guc_70.bin` | `i915/` | 70.49.4 | ADL-P, RPL-U, RPL-P |
| `dg1_guc_70.bin` | `i915/` | 70.49.4 | DG1 |
| `dg2_guc_70.bin` | `i915/` | 70.53.0 | DG2, ATS-M (Arc Alchemist) |
| `mtl_guc_70.bin` | `i915/` | 70.53.0 | MTL, ARL |
| `lnl_guc_70.bin` | `xe/` | 70.72.1 | LNL |
| `ptl_guc_70.bin` | `xe/` | 70.72.1 | PTL, WCL |

```sh
firmware/fetch.sh --probe        # all seven (about 2.4 MB, all of it ends up in IntelXe.kext)
firmware/fetch.sh --probe lnl    # add Lunar Lake to the required images
```

`build.py` prints for each image whether it is the pinned one. For optional images it also accepts other releases. Stage 3
prints the version it loads, and `sysctl debug.xeprobe.info` lists every image built in.
`kernel/IntelXe/tests/probe_css_test.cpp` checks the header of each pinned image when given the directory.
