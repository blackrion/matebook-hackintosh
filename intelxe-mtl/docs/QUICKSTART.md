# Quick Start

This fork maintains two tracks:

1. **Meteor Lake Xe-LPG (`8086:7D55`, active bring-up target)** on HUAWEI MateBook 14 2024 (Core Ultra 5 125H, UMA + 2880×1920 120 Hz internal eDP OLED) under macOS 26 Tahoe (`x86_64`, OpenCore).
2. **Discrete Arc BMG-G21 (`8086:E20B` / `8086:E20C`, upstream baseline)** preserved for bit-for-bit zero regression.

Upstream discrete B580 packaging artifacts (IntelXe Manager macOS/Windows apps, sample Z790 EFI, Zink OpenGL packaging, and `HybridPM.kext`) have been pruned from this fork.

## Before you start

- Keep a **bootable USB stick with a working OpenCore EFI** before changing kexts or boot-args.
- Relaxed macOS security (SIP / AMFI settings for unsigned kexts) is required for third-party driver bring-up.
- Never write NVRAM or modify `/Library` without offline verification and a tested rollback path.

## 1. Meteor Lake (`8086:7D55`) workflow

Start with the [Meteor Lake platform guide](platforms/mtl/README.md) and [120 Hz / zero-copy frame guide](platforms/mtl/120hz-and-zerocopy.md).

From the monorepo root:

```sh
./hacktion status                 # read-only UUID drift, UMA/Tile4, frame trace & SLPC snapshot
./hacktion check                  # offline verifiers + host unit tests
./hacktion pull-ci                # download & SHA-256 verify cloud-built CI bundles into .devtools/ci-bundle/
```

For staged EFI / `/Library` dry-run previews, verification, and rollback using a verified bundle (defaults to `.devtools/ci-bundle/`):

```sh
bash intelxe-mtl/tools/mtl/xe-mtl.sh status
bash intelxe-mtl/tools/mtl/xe-mtl.sh check --root /tmp/preview-root --efi-dir /path/to/efi
bash intelxe-mtl/tools/mtl/xe-mtl.sh stage3 --efi-dir /path/to/efi   # dry-run preview; pass --apply only after review
```

For zero-reboot `NVMTLDriver.bundle` plugin testing in a single process:

```sh
./hacktion run --plugin /path/to/NVMTLDriver.bundle -- <command>
```

## 2. Building from source (MTL & discrete BMG)

1. **Firmware:** `bash intelxe-mtl/firmware/fetch.sh` (fetches GuC/HuC blobs; not stored in git).
2. **Kernel kexts (`IntelXe.kext`, `IntelXeFB.kext`):** `python3 intelxe-mtl/kernel/IntelXe/build.py` (or `./hacktion build --only all` via cached `fastbuild`).
3. **Mesa ANV:** follow [`mesa/README.md`](../mesa/README.md).
4. **Userspace Metal plugin & NMX kexts:** `bash intelxe-mtl/nullmoth/build/build-intelxe.sh` (or `plugin-only` for fast Metal plugin iteration).
5. **VideoToolbox codecs:** follow [`videotoolbox/README.md`](../videotoolbox/README.md).

## 3. Rollback & recovery

If a test build fails to reach the desktop, boot from your rescue OpenCore USB stick or roll back the last staged snapshot:

```sh
bash intelxe-mtl/tools/mtl/xe-mtl.sh rollback --efi-dir /path/to/efi   # dry-run preview
```
