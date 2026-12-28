# SPDX-License-Identifier: MIT
"""Offline Xe-LPG source checks. Never produce an executable command buffer."""
import re
from pathlib import Path


def require(condition, message):
    if not condition:
        raise SystemExit("AVC policy mismatch: " + message)


def check(media, gmm, global_words, packed):
    lib = Path(gmm) / "Source/GmmLib"
    policy = lib / "CachePolicy/GmmXe_LPGCachePolicy"
    header = policy.with_suffix(".h").read_text()
    impl = policy.with_suffix(".cpp").read_text()
    info = (lib / "GlobalInfo/GmmInfo.cpp").read_text()
    require("new GmmLib::GmmXe_LPGCachePolicy(" in
            info.split("else if((ProductFamily == IGFX_METEORLAKE)", 1)[1].split("}", 1)[0]
            and "for(j = 1; j <= CurrentMaxMocsIndex; j++)" in impl
            and "MemoryObjectOverride.XE_LPG.Index = CPTblIdx;" in impl, "MTL policy selection")
    # GMM selects the first matching nonzero index. 8 and 15 alias.
    table = {}
    for row in re.findall(r"GMM_DEFINE_MOCS\(\s*(\d+\s*,[^)]+)\)", impl):
        i, lookup, go, l3, l4, ignore = map(str.strip, row.split(","))
        if int(i) and ignore == "1":
            table[int(i)] = (int(lookup), int(go), l3, l4)
    indices = {}
    for name, expected in (("OUTPUT_PICTURE", 3), ("INPUT_REFERENCE", 8),
                           ("INPUT_BITSTREAM", 9), ("INTERNAL_READ_WRITE_CACHE", 9),
                           ("INTERNAL_READ_WRITE_NOCACHE", 9)):
        rows = re.findall(r"DEFINE_CACHE_ELEMENT\(GMM_RESOURCE_USAGE_DECODE_" + name +
                          r"\s*,([^)]+)\)", header)
        require(len(rows) == 1, name)
        l3, scc, go, lookup, _, _, l4, coherent = map(int, rows[0].split(","))
        require((l3, scc, coherent) == (0, 0, 0) and l4 in (0, 1), name)
        key = (lookup, go, "L3_UC", "L4_WB" if l4 else "L4_UC")
        index = min((i for i in table if table[i] == key), default=None)
        require(index == expected, f"{name} index {index}")
        local = (packed[index // 2] >> (16 * (index % 2))) & 0xffff
        require(local == (0x10 | go << 6 | lookup << 7) and
                global_words[index] == (0x100 if l4 else 0x10c), name + " GT1")
        indices[name] = index

    src = Path(media) / "media_softlet"
    common = src / "agnostic/common"
    avc = common / "codec/hal/dec/avc"
    picture = (avc / "packet/decode_avc_picture_packet.cpp").read_text()
    refs = (avc / "features/decode_avc_reference_frames.cpp").read_text()
    basic = (avc.parent / "shared/features/decode_basic_feature.cpp").read_text()
    require("m_resDataBuffer.OsResource, resourceInputBitstream" in basic and
            "m_destSurface.OsResource, resourceOutputPicture" in basic and
            "resRefPic, resourceInputReference" in refs, "decode resource usages")
    for name in ("Deblocking", "Mpc", "Intra", "Mpr"):
        require(re.search(f'"{name}ScratchBuffer",\\s*resourceInternalReadWriteCache', picture),
                name + " scratch usage")
    require("par.presReferences[i] = validRefPic;" in picture and
            "return &(m_basicFeature->m_destSurface.OsResource);" in refs, "IDR fallback")
    mos = (src / "linux/common/os/mos_interface.cpp").read_text()
    for legacy in ("REFERENCE_PICTURE_CODEC", "PRE_DEBLOCKING_CODEC", "POST_DEBLOCKING_CODEC"):
        usage = "GMM_RESOURCE_USAGE_" + legacy
        require(usage in mos and usage not in header, legacy)
    require("return GetDefaultCachePolicyMemoryObject(gmmClientContext);" in mos and
            "CachePolicyGetMemoryObject(nullptr, GMM_RESOURCE_USAGE_DECODE_INTERNAL_READ_WRITE_NOCACHE)" in mos,
            "Linux fallback")
    hw = src / "agnostic/Xe_M_plus/Xe_LPM_plus/hw/vdbox"
    pipe = (hw / "mhw_vdbox_mfx_impl_xe_lpm_plus.h").read_text()
    loop = pipe.index("PMOS_RESOURCE *references")
    init = pipe.index("InitMocsParams(resourceParams, &cmd.DW51.Value, 1, 6);")
    require(re.findall(r"InitMocsParams\(resourceParams, &cmd.DW(\d+).Value, 1, 6\);",
                       pipe[:loop])[-2:] == ["15", "18"], "external scratch patch targets")
    require(loop < init and "InitMocsParams" not in pipe[loop:init] and
            "AddResourceToCmd(" in pipe[loop:init] and
            "resourceParams.dwSharedMocsOffset = 51 - resourceParams.dwLocationInCmd;" in pipe[loop:init],
            "reference patch order")
    assignment = re.sub(r"//[^\n]*", "", pipe[init:]).split(";", 2)[1].strip()
    require(assignment ==
        "cmd.DW51.ReferncePictureMemoryObjectControlState = m_referncePictureMemoryObjectControlStateCtrl.Gen12_7.Index",
        "DW51 assignment")
    util = (common / "hw/mhw_utilities_next.cpp").read_text()
    require(util.count("Mhw_SetMocsTableIndex(pOsInterface, pParams->presResource, pParams->mocsParams);") == 2,
            "address and patch-list MOCS updates")
    require("*data = value | (memObjCtrlStateValue << bitFieldLow);" in util and
            "value = value & mask;" in util, "MOCS patch")
    # The patch takes the resource's cached value, with a distinct DDI
    # conversion path. A usage-table lookup alone cannot prove the final word.
    params = (common / "hw/mhw_utilities_next.h").read_text()
    gpu = (src / "linux/common/os/mos_gpucontext_specific_next.cpp").read_text()
    require("hwResourceParam.mocsParams.mocsTableIndex = addr;" in params
            and "streamState->osCpInterface->IsHMEnabled()" in gpu
            and gpu.count("params->forceDwordOffset") == 1
            and "PatchEntryParams.forceDwordOffset = pParams->dwSharedMocsOffset;" in util,
            "shared offset vs MOCS pointer")
    os = (common / "os/mos_os.cpp").read_text()
    require("memObjCtrlState = resource->memObjCtrlState;" in os and
            "resource->bConvertedFromDDIResource" in os and
            "osInterface->pfnGetResourceCachePolicyMemoryObject(osInterface, resource)" in util,
            "resource policy origin")
    mv = (avc / "features/decode_avc_mv_buffers.cpp").read_text()
    mfx = (common / "hw/vdbox/mhw_vdbox_mfx_impl.h").read_text()
    require('"AvcMvBuffer", resourceInternalReadWriteCache' in mv, "DMV usage")
    for obj in ("DirectMvBufferForWrite", "DirectMvBuffer", "MfxIndirectBitstreamObject"):
        require(f"InitMocsParams(resourceParams, &cmd.{obj}Attributes.DW0.Value, 1, 6);" in mfx,
                obj + " attribute patch")
    require("resourceParams.dwSharedMocsOffset = 33 - resourceParams.dwLocationInCmd;" in mfx,
            "DMV read attribute")
    # The legacy selector returns a packed GMM DWORD. Extraction loses
    # bit 0, and the final assignment to the seven-bit field is unshifted.
    ext = (lib / "inc/External/Common/GmmCachePolicyExt.h").read_text()
    linux = (Path(media) / "media_driver/linux/common/os/mos_os_specific.c").read_text()
    require(re.search(r"EncryptedData\s*:\s*1;\s*uint32_t Index\s*:\s*6;[^}]+} Gen9,[^;]+XE_LPG", ext)
            and re.search(r"uint32_t\s*:\s*1;\s*uint32_t\s+Index\s*:\s*6;[^}]+} Gen9,[^;]+Gen12_7", params)
            and "indexBitFieldLow      = 1;" in util and "indexMask             = 0x3F;" in util,
            "GMM and MHW index [6:1]")
    require(re.search(r"m_referncePictureMemoryObjectControlStateCtrl.Value\s*=\s*"
                      r"m_osItf->pfnCachePolicyGetMemoryObject\(\s*MOS_CODEC_RESOURCE_USAGE_REFERENCE_PICTURE_CODEC,", mfx)
            and "MosInterface::GetCachePolicyMemoryObject(pGmmClientContext, MosUsage)" in linux
            and "usage = GmmResourceUsage[mosUsage]" in mos
            and "GetCachePolicyElement(gmmUsage).Initialized" in mos
            and pipe.count("cmd.DW51.") == 2, "DW51 legacy selector and last write")
    legacy_word = indices["INTERNAL_READ_WRITE_NOCACHE"] << 1
    fallback = (legacy_word >> 1) & 63
    require(fallback == 9, "DW51 source value")
    output = indices["OUTPUT_PICTURE"] << 1
    print("Xe-LPG source MOCS", indices)
    print(f"Conditional Linux model: pre/post low7={fallback & 1 | output:#04x}, "
          f"DW51 low7={fallback:#04x}, external DW18 after IDR repatch={output:#04x}")

    sku = (src / "linux/Xe_M_plus/ddi/media_sysinfo_mtl.cpp").read_text()
    ddi = (src / "linux/common/ddi/media_libva_util_next.cpp").read_text()
    nv12 = ddi.split("case Media_Format_NV12:", 1)[1].split("break;", 1)[0]
    require("params.alignedHeight = MOS_ALIGN_CEIL(params.height, 32);" in nv12 and
            "tileFormat = TILING_Y;" in nv12, "NV12 DDI alignment")
    tiles = (lib / "Resource/GmmResourceInfoCommonEx.cpp").read_text()
    platform = (lib / "Platform/GmmGen12Platform.cpp").read_text()
    require("RegisterDevice(0X7D55, &mtlInfo)" in sku and "skuTable->FtrTileY = 0;" in sku
            and "IsYUVSurface || IsYCrCbSurface" in tiles, "MTL planar tiling")
    require(re.search(r"SET_TILE_MODE_INFO\(TILE4,\s*128,\s*32,", platform)
            and "params.psSurface->dwPitch - 1" in picture
            and "UPlaneOffset.iSurfaceOffset" in picture, "Tile4 geometry")
    texture = (lib / "Texture/GmmXe_LPGTexture.cpp").read_text()
    util = (lib / "Utility/GmmUtility.cpp").read_text()
    const = (lib / "inc/External/Common/GmmConst.h").read_text()
    require("VHeight = GFX_CEIL_DIV(YHeight, 2)" in texture and
            "VPlaneOffset.iSurfaceOffset" in picture and "RenderOffset.YUV.V.YOffset" in picture
            and "*pUOffsetY = *pVOffsetY = YHeight;" in texture
            and "*pVOffsetY = UVPacked ?" in texture
            and "gmmParams.BaseHeight        = params.alignedHeight;" in ddi
            and "details.dwHeight        = gmmResourceInfo->GetBaseHeight();" in mos,
            "NV12 DDI/plane offsets")
    require("waTable->WaAlignYUVResourceToLCU = 1;" in sku
            and "case GMM_FORMAT_NV12:" in util.split("bool GMM_STDCALL GmmIsYUVFormatLCUAligned", 1)[1].split("default:", 1)[0]
            and re.search(r"#define GMM_MAX_LCU_SIZE\s+64\b", const)
            and "AdjustedVHeight = GFX_ALIGN(VHeight, GMM_SCANLINES(GMM_MAX_LCU_SIZE));" in texture
            and "GFX_ALIGN(YHeight, TileHeight) + (UVPacked ? GFX_ALIGN(AdjustedVHeight, TileHeight)" in texture,
            "MTL last-plane padding")
    print("MTL non-CCS Tile4 at pitch 128: 16x16 UV=4096 span=12288, 64x64 UV=8192 span=16384")
