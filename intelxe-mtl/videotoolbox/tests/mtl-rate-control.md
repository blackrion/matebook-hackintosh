# HEVC rate control at the Vulkan Video boundary

Measured 2026-12-26 on Meteor Lake 8086:7D55, media 13.00, macOS 26.7.3 (25G342).
The [source-built stack](../README.md#source-built-stack) used the installed ANV ICD with SHA-256
`a7813ad128782a460fd0b246aae6e0dcacb44ab396f2a61ea85c1cacd3f55c00`. No system library was replaced.

## Where the excess bytes appear

The HEVC overshoot is already present in ANV's encode feedback. The trace records the query result
before FFmpeg assembles an AVPacket and before VideoToolbox converts Annex B to length-prefixed samples.
All 480 queries per mode reported completion and an offset of zero. The instrumented streams matched the
normal runs by the harness checksum over timing, payloads and format atoms.

1920×1080, 30 fps, 120 frames each of gradient, noise, text and scroll. Each target was 8 Mbit/s.
The last two columns are **four seconds of noise only**.

| Mode | ANV total kbit/s | VT total kbit/s | ANV noise bytes | VT noise bytes |
|---|---:|---:|---:|---:|
| HEVC Main VBR | 41,860.587 | 41,868.579 | 74,716,877 | 74,720,873 |
| HEVC Main CBR | 43,506.444 | 41,964.230 | 74,716,877 | 74,720,873 |
| HEVC Main10 VBR | 39,365.397 | 39,373.389 | 72,994,582 | 72,998,578 |
| HEVC Main10 CBR | 42,122.350 | 39,443.847 | 72,994,582 | 72,998,578 |
| H.264 High CBR | 8,043.581 | 3,907.150 | 4,837,050 | 4,841,028 |

In a separate packet accounting run, Main CBR noise had 74,720,973 AVPacket bytes, zero trailing
padding and 100 bytes removed at VT packaging. CBR undershoot on simple patterns is a different issue.
For example, the H.264 packets contained 8,288,774 trailing zero bytes across four patterns. The Annex B
splitter strips these before packaging. Counting those bytes as delivered video would inflate the VT rate.

## Recorded settings

* Both HEVC profiles reported `VkVideoEncodeCapabilitiesKHR` with flags 0, modes 0x7 (disabled, CBR, VBR),
  maxRateControlLayers 1, maxBitrate 160000000, maxQualityLevels 3, input granularity 32×32 and feedback 0x3.
  HEVC flags were 0x40, stdSyntaxFlags 0x402, QP range 10–51, P/B/L1 reference maxima 8/8/1,
  maxSubLayerCount 1 and requiresGopRemainingFrames false.
* After `avcodec_open2`, `hevc_vulkan` had profile 1 or 2, mode 4 (VBR) or 2 (CBR), bit_rate 8000000,
  rc_max_rate 0 or 8000000 respectively, rc_buffer_size 8000000, rc_initial_buffer_occupancy 6000000,
  qmin/qmax −1/−1, GOP 300, seven B frames, B depth 3, async depth 2 and quality level 1.
* FFmpeg 9.0.2 `libavcodec/vulkan_encode.c:init_pic_rc` substitutes the target for an unset maximum.
  `vulkan_encode_h265.c:init_pic_rc` supplies the HEVC chain. The first begin had no RC structure.
  One `vkCmdControlVideoCodingKHR` set flags 0x7 (reset, RC, quality), quality 1, mode 4 or 2, one layer,
  average/maximum 8000000/8000000 bit/s, frame rate 30/1, virtual buffer 1000 ms and initial occupancy 750 ms.
  `VkVideoEncodeH265RateControlInfoKHR` had flags 0xA (regular GOP, dyadic references), GOP and IDR periods
  300, consecutiveBFrameCount 7 and subLayerCount 1. Min/max QP and frame size limits were off. The next
  119 begins carried matching RC state. See the Vulkan definitions of
  [rate control](https://docs.vulkan.org/refpages/latest/refpages/source/VkVideoEncodeRateControlInfoKHR.html)
  and [begin coding](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdBeginVideoCodingKHR.html).
* The query reports 32-bit offset, bytes written and status. FFmpeg consumes these in
  `vulkan_encode.c` via `ff_vk_exec_get_query`. The trace does not change command arguments or results.

## Controls and limits

With Main CBR targets of 4, 8 and 16 Mbit/s, noise reached 137,234 / 149,442 / 134,755 kbit/s.
Disabling reordering gave 155,856 / 155,830 / 155,899 kbit/s with zero B frames and flat references.
An all-IDR diagnostic at 8 Mbit/s reached 379,031 kbit/s. H.264 noise responded to the same three
targets with 5,097 / 9,682 / 17,675 kbit/s. These diagnostics did not change production GOP settings.

For Main at 8 Mbit/s the CBR and VBR noise elementary streams both hashed to
`469b6dd8135538980da4dc2cb1f42b74030782e5f0e7fc0664edf614148a0c7b`.
The submitted HEVC slices had constantQp 0 and slice_qp_delta −26. A temporary FFmpeg build changing only
the latter to 0 under RC produced byte-identical output for Main CBR, Main VBR, Main CBR without reordering
and Main10 VBR. The diagnostic change was discarded. The emitted Main noise stream had PPS init_qp_minus26
and all 120 slice deltas at zero, with CU QP deltas enabled. This does not prove constant QP at CU level.

The next investigation belongs in ANV's MTL HEVC BRC path, including per-frame HuC decisions and the
programmed VDEnc commands. These observations cannot distinguish a driver programming error from firmware
behavior. There is no VT rate multiplier, forced QP or B580 policy change. AV1 separately advertised
modes 0x1 and maxBitrate 0 on both depths. AverageBitRate failed with −12900 and the diagnostic encode
used mode 1 (disabled), zero layers and CQP.

## Reproduce one trace

From `videotoolbox/`, with `OUT` pointing to a completed source build and `MESA_INCLUDE` to Vulkan-Headers/include.
The trace shim is for this single-device, sequential harness only. It forwards to the installed ICD in-process.

```sh
xcrun clang -arch x86_64 -mmacosx-version-min=15.0 -O2 -Wall -Wextra -Werror -dynamiclib \
    -I"$MESA_INCLUDE" tests/trace_rc.c -o "$OUT/tmp/trace_rc.dylib"
codesign -f -s - "$OUT/tmp/trace_rc.dylib"
TMPDIR="$OUT/tmp" DYLD_LIBRARY_PATH="$OUT" DYLD_PRINT_LIBRARIES=1 NVMTL_PROCESS_ENV=1 \
    INTELXE_ANV="$OUT/tmp/trace_rc.dylib" INTELXEVENC_TRACE_RC=1 \
    "$OUT/vtencq" --lib "$OUT/libintelxevenc.dylib" --codec hevc --bitrate 8000000 \
    --cbr --patterns noise --frames 120 --dump "$OUT/noise-cbr" 2>"$OUT/noise-cbr.trace"
grep -E '^(AVRC|VKCAP|VKRC control)' "$OUT/noise-cbr.trace" | sort -u
awk '/^VKBYTES / { if ($2 != "offset=0" || $4 != "status=1") bad++
                    split($3,a,"="); total += a[2]; n++ }
     END { print n, total; exit (bad || n != 120) }' "$OUT/noise-cbr.trace"
```

Omit `--cbr` for VBR, add `--10bit` for Main10 or `--noreorder` for the no-B control.
