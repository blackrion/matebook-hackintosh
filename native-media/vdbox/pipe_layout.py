# SPDX-License-Identifier: MIT
"""Source layout checks only. No addresses are submitted."""
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET

intel, xml = map(Path, sys.argv[1:])
cmd = "MFX_PIPE_BUF_ADDR_STATE"


def require(ok, label):
    if not ok:
        sys.exit(f"{cmd} layout changed: {label}")


def packet(path):
    body = path.read_text().split("struct " + cmd + "_CMD", 1)[1]
    require(re.search(r"dwSize\s*=\s*68;", body.split("byteSize", 1)[0]), path)
    return body.split("dwSize", 1)[0]


old = packet(intel / "media_driver/agnostic/gen11/hw/vdbox/mhw_vdbox_mfx_hwcmd_g11_X.h")
hw = intel / "media_softlet/agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox"
header = hw / "mhw_vdbox_mfx_hwcmd_xe_lpm_plus.h"
pipe = packet(header)
for body in (old, pipe):
    require("SlicesizeStreamoutDataDestinationBaseAddress" in body.split("} DW65;")[0]
            and "} DW67;" in body, "slice size tail")
words = {int(n): block for block, n in re.findall(r"union\s*\{(.*?)\}\s*DW(\d+);", pipe, re.S)}
require(list(words) == [*range(19), *range(51, 68)], "Intel union order")
require("SPLITBASEADDRESS64BYTEALIGNED_CMD Refpicbaseaddr[16]" in pipe.split("} DW18;")[1]
        .split("} DW51;")[0], "Intel references")
split = header.read_text().split("struct SPLITBASEADDRESS64BYTEALIGNED_CMD")[1].split("dwSize")[0]
require("BaseAddress : __CODEGEN_BITFIELD(6, 56)" in split, "reference address width")
for child, parent in (("xe2", "gen125"), ("gen125", "gen120"), ("gen120", "gen110")):
    root = ET.parse(xml / (child + ".xml")).getroot()
    require(root.find("import").get("name") == parent + ".xml" and
            root.find(f".//*[@name='{cmd}']") is None, child)
mesa = ET.parse(xml / "gen110.xml").find(f"instruction[@name='{cmd}']")
require(mesa.get("length") == "65" and mesa.get("bias") == "2", "Mesa header")
fields = {int(f.get("dword")): f for f in mesa.findall("field")}
require(set(fields) == {0, 51, *(i for n in (1,4,7,10,13,16,52,55,58,62) for i in (n,n+2))},
        "Mesa fields")
for n, label in [(1, "PreDeblocking"), (4, "PostDeblocking"), (7, "OriginalUncompressed"),
                 (10, "StreamoutData"), (13, "IntraRowStore"), (16, "DeblockingFilter"),
                 (52, "Macroblock"), (55, "MacroblockIldb"), (58, "SecondMacroblockIldb"),
                 (62, "ScaledReference"), (65, "SlicesizeStreamout")]:
    for index, suffix, bits in [(n, "Address", "6, 31"), (n+1, "AddressHigh", "0, 15"),
                                (n+2, "MemoryObjectControlState", "0, 6")]:
        require(f"{suffix} : __CODEGEN_BITFIELD({bits})" in words[index]
                and label in words[index], f"Intel DW{index}")
    if n < 65:
        require(fields[n].get("bits") == "47:6" and fields[n].get("type") == "address"
                and fields[n+2].get("type") == "MEMORYADDRESSATTRIBUTES", f"Mesa DW{n}")
refs, compression = mesa.findall("group")
for group, start, size in [(refs, "19", "64"), (compression, "61", "2")]:
    require(group.attrib == dict(dword=start, count="16", size=size), start)
require(refs.find("field").get("bits") == "63:0", "Mesa reference width")
require(fields[51].get("type") == "MEMORYADDRESSATTRIBUTES" and
        "ReferncePictureMemoryObjectControlState : __CODEGEN_BITFIELD(0, 6)" in words[51]
        and "Reserved1641 : __CODEGEN_BITFIELD(9, 31)" in words[51], "DW51")
for i in range(16):
    require(f"ReferencePicture{i}MemoryCompressionEnable : __CODEGEN_BITFIELD({2*i}, {2*i})"
            in words[61], f"DW61 reference {i}")
print("Intel 68 DW incl. Gen11 tail, Mesa 65 DW incl. Xe2 inheritance. NO EXEC.")
