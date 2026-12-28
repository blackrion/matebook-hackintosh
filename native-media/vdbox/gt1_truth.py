# SPDX-License-Identifier: MIT
"""Read-only MTL table and optional Xe_LPM+ field checks. Never opens a device."""
from pathlib import Path
import re
import sys

kernel = Path(__file__).resolve().parents[2] / "intelxe-mtl/kernel/IntelXe"
source = (kernel / "xe_m1a.h").read_text()


def table(name):
    body = re.search(rf"\b{name}\[\]\s*=\s*\{{([^}}]+)\}}", source)
    if not body:
        sys.exit(f"Missing {name}")
    return [int(word, 0) for word in body[1].split(",") if word.strip()]


# Linux xe_mocs.c mtl_mocs_desc, expanded by index, including unused -> 1.
global_words = table("xeMtlGlobal")
packed = table("xeMtlL3")
if len(global_words) != 16 or len(packed) != 8:
    sys.exit("Unexpected MTL table size")
for i, control in enumerate(global_words):
    l3 = (packed[i // 2] >> (16 * (i % 2))) & 0xffff
    expected = 0 if i == 0 else 0x104 if i == 14 else 0x10c if i in (3, 5, 7, 9) else 0x100
    if i in (0, 1, 10, 11, 12, 13, 14):
        expected_l3 = 0xb0  # lookup + WB
    else:
        expected_l3 = 0x10 | (0x80 if i < 6 else 0) | (0x40 if i in (4, 5, 8, 9, 15) else 0)
    if (control, l3) != (expected, expected_l3):
        sys.exit(f"MTL MOCS[{i}] mismatch GLOBAL={control:#x} L3={l3:#x}")
print("MTL source table PASS 16/16, cached=1 UC/NoLKUP/GO:Mem=9 (no MMIO readback)")

if len(sys.argv) > 3:
    sys.exit("usage: gt1_truth.py [media-driver [gmmlib]]")
if len(sys.argv) >= 2:
    base = Path(sys.argv[1]) / "media_softlet/agnostic/Xe_M_plus"
    mfx = (base / "Xe_LPM_plus/hw/vdbox/mhw_vdbox_mfx_hwcmd_xe_lpm_plus.h").read_text()
    mi = (base / "Xe_LPM_plus_base/hw/mhw_mi_hwcmd_xe_lpm_plus_base_next.h").read_text()

    def field(header, name, lo, hi):
        if not re.search(rf"\b{name}\s*:\s*__CODEGEN_BITFIELD\({lo},\s*{hi}\)", header):
            sys.exit(f"Unexpected Intel field {name} [{hi}:{lo}]")

    for prefix in ("PreDeblocking", "PostDeblocking", "IntraRowStoreScratchBuffer",
                   "DeblockingFilterRowStoreScratch", "ReferncePicture"):  # Intel spelling
        field(mfx, prefix + "MemoryObjectControlState", 0, 6)
    for prefix in ("BaseAddress", "BsdMpcRowStoreScratchBuffer", "MprRowStoreScratchBuffer"):
        field(mfx, prefix + "IndexToMemoryObjectControlStateMocsTables", 1, 6)
    for prefix in ("Intra", "DeblockingFilter", "BsdMpc", "Mpr"):
        field(mfx, prefix + "RowStoreScratchBufferCacheSelect", 12, 12)
    for name in ("IntraRowStoreScratchBufferBaseAddress", "DeblockingFilterRowStoreScratchBaseAddress",
                 "BsdMpcRowStoreScratchBufferBaseAddressReadWrite",
                 "MprRowStoreScratchBufferBaseAddressReadWriteDecoderOnly"):
        field(mfx, name, 6, 31)
    common = (base.parent / "common/hw/vdbox/mhw_vdbox_mfx_impl.h").read_text()
    shared = (Path(sys.argv[1]) / "media_common/agnostic/common/hw/vdbox/mhw_vdbox.h").read_text()
    for name, value in (("BSDMPCROWSTORE", 0), ("AVC_MPR_ROWSTORE", 256),
                        ("AVC_IP_ROWSTORE", 512), ("AVC_VLF_ROWSTORE", 768)):
        if not re.search(rf"#define\s+{name}_BASEADDRESS\s+{value}\b", common + shared):
            sys.exit(f"Unexpected Intel cache base {name}")
    surface = mfx.split("struct MFX_SURFACE_STATE_CMD", 1)[1].split("dwSize", 1)[0]
    for name, lo, hi in (("Tilemode", 0, 1), ("SurfacePitch", 3, 19),
                         ("YOffsetForUCb", 0, 14), ("YOffsetForVCr", 0, 15)):
        field(surface, name, lo, hi)
    field(mfx, "PreDeblockingDestinationAddress", 6, 31)
    field(mfx, "PreDeblockingMemoryCompressionEnable", 9, 9)
    field(mi, "MfxSyncControlFlag", 8, 8)
    flush = mi.split("struct MI_FLUSH_DW_CMD", 1)[1].split("dwSize", 1)[0]
    field(flush, "VideoPipelineCacheInvalidate", 7, 7)
    field(flush, "PostSyncOperation", 14, 15)
    print("Xe_LPM+ field positions PASS 25/25, cache bases 4/4")
if len(sys.argv) == 3:
    from avc_policy import check
    check(sys.argv[1], sys.argv[2], global_words, packed)
else:
    print("Stage 2f policy source checks SKIPPED (need media-driver and gmmlib)")
print("Level B BLOCKED: DW51 hardware interpretation unverified (raw legacy index vs packed MOCS)")
