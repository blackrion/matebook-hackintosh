"""Read the built-in display, or use --edid FILE offline. JSON output.
--write-icc / --generate-icc NEW_FILE creates a nominal EDID ICC v2.4/v4.3
profile, never installs it. Delta E76 compares identical encoded RGB inputs
in D50 Lab, without a CMM, gamut mapping or measurements. No instrument
calibration is implied.
"""
import argparse
import base64
import hashlib
import json
import math
from pathlib import Path
import re
import struct
import subprocess
import sys

NATIVE_ROOT = Path(__file__).resolve().parents[3]
MONOREPO_ROOT = NATIVE_ROOT.parent
_TOOLS_DIR = str(NATIVE_ROOT / "tools")
if _TOOLS_DIR not in sys.path:
    sys.path.insert(0, _TOOLS_DIR)
from output_guard import guard_output


def guard_icc_output(
    target: Path,
    *,
    root: Path = MONOREPO_ROOT,
    label: str = "--write-icc output",
) -> Path:
    return guard_output(
        target,
        root,
        label,
        extra=(root / "intelxe-mtl", root / "matebook14-native", Path.home() / "Library"),
    )


def cta(data, out):
    while data:
        size = data[0] & 31
        block = data[1:1+size]
        if len(block) != size:
            raise ValueError("short CTA block")
        extended = data[0] >> 5 == 7
        data = data[1+size:]
        if not extended:
            continue
        if not block:
            raise ValueError("empty CTA extension")
        if block[0] == 5:
            if size < 3:
                raise ValueError("short colorimetry")
            out["bt2020"] = {name: bool(block[1] & bit) for name, bit in
                             (("RGB", 128), ("YCC", 64), ("cYCC", 32))}
        if block[0] == 6:
            if size < 3:
                raise ValueError("short HDR metadata")
            peak, avg, low = (block[3:6]+bytes(3))[:3]
            def luminance(code):
                return 50 * 2**(code/32) if code else None
            out["hdr"] = dict(type1=bool(block[2] & 1), pq=bool(block[1] & 4),
                              desired_max=luminance(peak), desired_avg=luminance(avg),
                              desired_min=luminance(peak)*(low/255)**2/100 if peak and low else None)


def displayid(ext, out):
    end = 5 + ext[2]
    if end > 126 or sum(ext[1:end+1]) % 256:
        raise ValueError("invalid DisplayID length/checksum")
    pos = 5
    while pos < end and any(ext[pos:end]):
        if pos+3 > end:
            raise ValueError("short DisplayID header")
        tag, rev, size = ext[pos:pos+3]
        pos += 3
        if pos+size > end:
            raise ValueError("short DisplayID payload")
        b = ext[pos:pos+size]
        pos += size
        if tag == 0x81:
            cta(b, out)
        elif tag == 0x21:
            if size != 29:
                raise ValueError("invalid panel parameters")
            w, h, x, y = struct.unpack_from("<4H", b)
            scale = 1 if rev & 128 else .1
            packed = int.from_bytes(b[9:21], "little")
            xy = [((packed >> (12*i)) & 4095)/4096 for i in range(8)]
            light = [v if math.isfinite(v) and v >= 0 and math.copysign(1, v) > 0 else None
                     for v in struct.unpack_from("<3e", b, 21)]
            out["displayid"] = dict(version=hex(ext[1]), size_mm=[w*scale, h*scale],
                                    pixels=[x, y], cie=1976 if b[8] & 64 else 1931,
                                    rgbw=xy, full_nits=light[0], peak10_nits=light[1],
                                    min_nits=light[2], technology=(b[27] >> 4) & 7,
                                    bpc=(None, 6, 8, 10, 12, 16, None, None)[b[27] & 7],
                                    gamma=None if b[28] == 255 else 1+b[28]/100)


def decode(raw):
    if (len(raw) < 128 or raw[:8] != bytes.fromhex("00ffffffffffff00")
            or len(raw) != (1+raw[126])*128):
        raise ValueError("invalid EDID header/length")
    if any(sum(raw[i:i+128]) % 256 for i in range(0, len(raw), 128)):
        raise ValueError("EDID checksum")
    xy = [(4*raw[27+i]+((raw[25+i//4] >> (6-2*(i%4))) & 3))/1024 for i in range(8)]
    out = dict(sha256=hashlib.sha256(raw).hexdigest(), rgbw=xy,
               vendor=int.from_bytes(raw[8:10], "big"), product=int.from_bytes(raw[10:12], "little"),
               serial=int.from_bytes(raw[12:16], "little"),
               gamma=None if raw[23] == 255 else 1+raw[23]/100,
               bpc=(None, 6, 8, 10, 12, 14, 16, None)[raw[20] >> 4 & 7]
               if raw[20] & 128 and raw[19] >= 4 else None)
    for i in range(54, 126, 18):
        if raw[i:i+4] == b"\0\0\0\xfd":
            flags = raw[i+4]
            out["range_hz"] = [raw[i+5]+255*(flags & 1), raw[i+6]+255*((flags >> 1) & 1)]
        elif raw[i:i+4] == b"\0\0\0\xfc":
            name = raw[i+5:i+18].split(b"\n", 1)[0].decode("ascii", "ignore").strip()
            if name:
                out["monitor_name"] = name
    for i in range(128, len(raw), 128):
        ext = raw[i:i+128]
        if ext[0] == 0x70 and ext[1] >> 4 == 2:
            displayid(ext, out)
        elif ext[0] == 2 and ext[2]:
            if not 4 <= ext[2] <= 127:
                raise ValueError("invalid CTA offset")
            cta(ext[4:ext[2]], out)
    return out


D50 = (.9642, 1., .8249)
D50_PCS = tuple(round(v * 65536) for v in D50)
BRADFORD = ((.8951, .2664, -.1614), (-.7502, 1.7135, .0367), (.0389, -.0685, 1.0296))


def mul(matrix, vector):
    return [sum(a*b for a, b in zip(row, vector)) for row in matrix]


def solve(matrix, vector):
    rows = [list(r)+[v] for r, v in zip(matrix, vector)]
    for i in range(3):
        j = max(range(i, 3), key=lambda j: abs(rows[j][i]))
        rows[i], rows[j] = rows[j], rows[i]
        if abs(rows[i][i]) < 1e-10:
            raise ValueError("singular primaries")
        rows[i] = [x/rows[i][i] for x in rows[i]]
        for j in range(3):
            if j != i:
                rows[j] = [a-rows[j][i]*b for a, b in zip(rows[j], rows[i])]
    return [row[-1] for row in rows]


def colorants(xy):
    if any(y <= 0 or x+y > 1.001 for x, y in zip(xy[::2], xy[1::2])):
        raise ValueError("invalid chromaticity")
    r, g, b, white = [[x/y, 1, (1-x-y)/y] for x, y in zip(xy[::2], xy[1::2])]
    gains = solve(zip(r, g, b), white)
    if min(gains) <= 0:
        raise ValueError("white outside gamut")
    ratios = [a/b for a, b in zip(mul(BRADFORD, D50), mul(BRADFORD, white))]
    return [solve(BRADFORD, [x*k*gain for x, k in zip(mul(BRADFORD, p), ratios)])
            for p, gain in zip((r, g, b), gains)]


def chad_matrix(xy):
    if len(xy) < 8 or any(y <= 0 or x+y > 1.001 for x, y in zip(xy[::2], xy[1::2])):
        raise ValueError("invalid chromaticity")
    wx, wy = xy[6], xy[7]
    white = [wx/wy, 1.0, (1.0-wx-wy)/wy]
    ratios = [a/b for a, b in zip(mul(BRADFORD, D50), mul(BRADFORD, white))]
    cols = []
    for i in range(3):
        basis = [1.0 if j == i else 0.0 for j in range(3)]
        cols.append(solve(BRADFORD, [x*k for x, k in zip(mul(BRADFORD, basis), ratios)]))
    return [cols[c][r] for r in range(3) for c in range(3)]


def fixed(values):
    return struct.pack(">"+str(len(values))+"i", *(round(v*65536) for v in values))


def _pcs_axis(values, total):
    """Euclidean projection onto the nonnegative simplex, in s15Fixed16 units."""
    scaled = [v * 65536 for v in values]
    descending = sorted(scaled, reverse=True)
    for n in range(1, len(scaled) + 1):
        shift = (sum(descending[:n]) - total) / n
        if n == len(scaled) or descending[n] <= shift:
            break
    projected = [max(0., v - shift) for v in scaled]
    # Largest remainders minimize squared rounding error at the exact PCS sum.
    units = [math.floor(v) for v in projected]
    order = sorted(range(len(units)), key=lambda i: units[i] - projected[i])
    for i in order[:total - sum(units)]:
        units[i] += 1
    return projected, units


def _pcs_fit(columns):
    axes = [_pcs_axis(axis, total) for axis, total in zip(zip(*columns), D50_PCS)]
    projected, units = zip(*axes)
    return list(zip(*projected)), list(zip(*units))


def _check_xyz(tags):
    # chad is a signed sf32 matrix, never an XYZType.
    xyz = {}
    for name, data in tags.items():
        if data[:4] != b"XYZ ":
            continue
        if len(data) != 20:
            raise ValueError(f"invalid XYZType size for {name!r}")
        xyz[name] = struct.unpack_from(">3i", data, 8)
        if min(xyz[name]) < 0:
            raise ValueError(f"negative XYZType component in {name!r}")
    if (xyz.get(b"wtpt") != D50_PCS or not all(k in xyz for k in (b"rXYZ", b"gXYZ", b"bXYZ"))
            or tuple(map(sum, zip(xyz[b"rXYZ"], xyz[b"gXYZ"], xyz[b"bXYZ"]))) != D50_PCS):
        raise ValueError("XYZType colorants do not sum to D50 PCS")


def icc_profile_id(raw):
    if len(raw) < 128:
        raise ValueError("short ICC header")
    buf = bytearray(raw)
    buf[44:48] = bytes(4)
    buf[64:68] = bytes(4)
    buf[84:100] = bytes(16)
    return hashlib.md5(buf).digest()


def _mluc(text):
    utf16 = text.encode("utf-16-be")
    return b"mluc"+bytes(4)+struct.pack(">II2s2sII", 1, 12, b"en", b"US", len(utf16), 28)+utf16


def _srgb_lut_curv(entries=1024):
    vals = []
    for i in range(entries):
        x = i / (entries - 1)
        y = x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4
        vals.append(round(y * 65535))
    return b"curv"+bytes(4)+struct.pack(f">I{entries}H", entries, *vals)


def _trc_tag(gamma, *, version, trc):
    if trc == "curv":
        return b"curv"+bytes(4)+struct.pack(">IH", 1, round(gamma*256))
    if trc in ("gamma22", "edid"):
        target = 2.2 if trc == "gamma22" else gamma
        if version == 4:
            return b"para"+bytes(4)+struct.pack(">HH", 0, 0)+fixed([target])
        return b"curv"+bytes(4)+struct.pack(">IH", 1, round(target*256))
    if trc == "srgb":
        if version == 4:
            return b"para"+bytes(4)+struct.pack(">HH", 3, 0)+fixed([2.4, 1/1.055, 0.055/1.055, 1/12.92, 0.04045])
        return _srgb_lut_curv(1024)
    raise ValueError(f"unsupported trc mode: {trc}")


def make_icc(edid, *, version=2, trc="curv", name=None):
    if version not in (2, 4):
        raise ValueError(f"unsupported ICC version: {version}")
    gamma = edid["gamma"]
    if gamma is None:
        raise ValueError("undefined EDID gamma")
    trc_bytes = _trc_tag(gamma, version=version, trc=trc)
    panel_label = edid.get("monitor_name") or "EDID"
    if version == 4:
        if name is None:
            if trc == "srgb":
                trc_label = "sRGB TRC"
            elif trc == "gamma22":
                trc_label = "Gamma 2.2"
            else:
                trc_label = f"Gamma {gamma:g}"
            name = f"{panel_label} Native (EDID {trc_label})"
        desc_tag = _mluc(name)
        cprt_tag = _mluc(f"EDID nominal {edid['sha256']}, no instrument calibration")
        header_version = 0x04300000
    else:
        desc_text = (name if name is not None else "EDID nominal "+edid["sha256"])+"\0"
        try:
            desc = desc_text.encode("ascii")
        except UnicodeEncodeError as exc:
            raise ValueError("ICC v2 profile name must be ASCII") from exc
        desc_tag = b"desc"+bytes(4)+struct.pack(">I", len(desc))+desc+bytes(78)
        cprt_tag = b"text"+bytes(4)+b"EDID nominal, no instrument calibration\0"
        header_version = 0x02400000

    tags = [
        (b"desc", desc_tag),
        (b"cprt", cprt_tag),
        (b"wtpt", b"XYZ "+bytes(4)+fixed(D50)),
        (b"chad", b"sf32"+bytes(4)+fixed(chad_matrix(edid["rgbw"]))),
        (b"mmod", b"mmod"+bytes(4)+struct.pack(">3I", edid["vendor"], edid["product"], edid["serial"])+bytes(20)),
        (b"vcgt", b"vcgt"+bytes(4)+struct.pack(">I", 1)+fixed([1, 0, 1]*3)),
        (b"ndin", b"ndin"+bytes(4)+struct.pack(">I", 54)+fixed(edid["rgbw"]+[gamma]*3)+bytes(6)),
    ]
    columns = colorants(edid["rgbw"])
    if version == 4:
        _, units = _pcs_fit(columns)
        encoded = [struct.pack(">3i", *xyz) for xyz in units]
    else:
        encoded = [fixed(xyz) for xyz in columns]
    for channel, xyz in zip((b"r", b"g", b"b"), encoded):
        tags.append((channel+b"XYZ", b"XYZ "+bytes(4)+xyz))
    for channel in (b"r", b"g", b"b"):
        tags.append((channel+b"TRC", trc_bytes))
    # Fixed creation epoch for byte-reproducible v2.4 / v4.3 profiles.
    buf = bytearray(132+12*len(tags))
    struct.pack_into(">4sI12s6H4s4s", buf, 4, b"appl", header_version, b"mntrRGB XYZ ", 2000, 1, 1, 0, 0, 0, b"acsp", b"APPL")
    buf[68:80] = fixed(D50)
    struct.pack_into(">I", buf, 128, len(tags))
    seen = {}
    for i, (tag_name, data) in enumerate(tags):
        if data in seen:
            offset, size = seen[data]
        else:
            offset, size = len(buf), len(data)
            seen[data] = (offset, size)
            buf.extend(data+bytes(-len(data) % 4))
        struct.pack_into(">4sII", buf, 132+i*12, tag_name, offset, size)
    struct.pack_into(">I", buf, 0, len(buf))
    if version == 4:
        buf[84:100] = icc_profile_id(buf)
        _check_xyz(dict(tags))
    return bytes(buf)


def curve(data):
    if data[:4] == b"curv":
        if len(data) < 12:
            raise ValueError("short TRC")
        n, = struct.unpack_from(">I", data, 8)
        if not n:
            return 1., lambda x: x
        if n == 1:
            if len(data) < 14:
                raise ValueError("short TRC")
            gamma = struct.unpack_from(">H", data, 12)[0]/256
            return gamma, lambda x: x**gamma
        if n > (len(data)-12)//2:
            raise ValueError("short TRC")
        lut = struct.unpack_from(f">{n}H", data, 12)
        def interpolate(x):
            t = x*(n-1)
            i = min(int(t), n-2)
            return (lut[i]+(t-i)*(lut[i+1]-lut[i]))/65535
        return None, interpolate
    if data[:4] == b"para":
        if len(data) < 12:
            raise ValueError("short TRC")
        kind, = struct.unpack_from(">H", data, 8)
        if kind <= 4:
            n = (1, 3, 4, 5, 7)[kind]
            if len(data) < 12+4*n:
                raise ValueError("short TRC")
            params = [v/65536 for v in struct.unpack_from(f">{n}i", data, 12)]
            if not kind:
                return params[0], lambda x: x**params[0]
            g, a, b, c, d, e, f = (params+[0]*7)[:7]
            if kind < 3:
                return g, lambda x: max(0, a*x+b)**g+c
            return g, lambda x: (a*x+b)**g+e if x >= d else c*x+f
    raise ValueError("unsupported TRC")


def lab(xyz):
    x, y, z = [v**(1/3) if v > (6/29)**3 else v*841/108+4/29
               for v in (a/b for a, b in zip(xyz, D50))]
    return [116*y-16, 500*(x-y), 200*(y-z)]


def samples(columns, curves):
    matrix = list(zip(*columns))
    tests = dict(red=(1, 0, 0), green=(0, 1, 0), blue=(0, 0, 1),
                 gray=(.5, .5, .5), orange=(1, .5, .1), white=(1, 1, 1))
    return {name: lab(mul(matrix, [fn(x) for fn, x in zip(curves, rgb)]))
            for name, rgb in tests.items()}


def profile(raw, edid, *, strict_xyz=False):
    if (len(raw) < 132 or raw[36:40] != b"acsp" or raw[16:24] != b"RGB XYZ "
            or int.from_bytes(raw[:4], "big") != len(raw)):
        raise ValueError("invalid RGB ICC")
    count, = struct.unpack_from(">I", raw, 128)
    if 132+12*count > len(raw):
        raise ValueError("short ICC table")
    tags = {}
    for i in range(count):
        key, start, size = struct.unpack_from(">4sII", raw, 132+12*i)
        if start < 132+12*count or start+size > len(raw) or key in tags:
            raise ValueError("invalid ICC tag")
        tags[key] = raw[start:start+size]
    if strict_xyz:
        _check_xyz(tags)
    ver_major, ver_minor = raw[8], raw[9]
    raw_pid = raw[84:100]
    has_pid = any(raw_pid)
    result = dict(
        sha256=hashlib.sha256(raw).hexdigest(),
        icc_version=f"{ver_major}.{ver_minor >> 4}.{ver_minor & 0xF}",
        profile_id=raw_pid.hex() if has_pid else None,
        profile_id_valid=(raw_pid == icc_profile_id(raw)) if has_pid else None,
        chad=None,
        ndin=None,
        device_match=None,
    )
    if b"chad" in tags:
        ch = tags[b"chad"]
        if ch[:4] != b"sf32" or len(ch) < 44:
            raise ValueError("invalid chad")
        result["chad"] = [v/65536 for v in struct.unpack_from(">9i", ch, 8)]
    if b"mmod" in tags:
        if len(tags[b"mmod"]) < 20:
            raise ValueError("invalid mmod")
        result["device_match"] = struct.unpack_from(">3I", tags[b"mmod"], 8) == (
            edid["vendor"], edid["product"], edid["serial"])
    if b"ndin" in tags:
        nd = tags[b"ndin"]
        if nd[:4] != b"ndin" or len(nd) < 56:
            raise ValueError("invalid ndin")
        values = [v/65536 for v in struct.unpack_from(">11i", nd, 12)]
        error = max(abs(a-b) for a, b in zip(values, edid["rgbw"]))
        result["ndin"] = dict(rgbw=values[:8], gamma=values[8:], max_xy_error=error,
                              matches=error <= 1/65536 and edid["gamma"] is not None and
                              all(abs(g-edid["gamma"]) <= 1/65536 for g in values[8:]))
    for name in ("rXYZ", "gXYZ", "bXYZ", "wtpt"):
        data = tags.get(name.encode(), b"")
        if data[:4] != b"XYZ " or len(data) < 20:
            raise ValueError("missing "+name)
        result[name] = [v/65536 for v in struct.unpack_from(">3i", data, 8)]
    gamma, curves = zip(*(curve(tags.get(k, b"")) for k in (b"rTRC", b"gTRC", b"bTRC")))
    result["trc_gamma"] = gamma
    result["trc_type"] = [tags[k][:4].decode("ascii") for k in (b"rTRC", b"gTRC", b"bTRC")]
    nominal = colorants(edid["rgbw"])
    if ver_major == 4:
        encoded = [tuple(round(v * 65536) for v in result[key])
                   for key in ("rXYZ", "gXYZ", "bXYZ", "wtpt")]
        projected, units = _pcs_fit(nominal)
        result["matches_pcs_fit"] = encoded == [*units, D50_PCS]
        result["max_matrix_error_vs_projection"] = max(
            abs(a - b / 65536) for key, col in zip(("rXYZ", "gXYZ", "bXYZ"), projected)
            for a, b in zip(result[key], col))
    result["max_matrix_error_vs_edid"] = max(
        abs(a-b) for key, col in zip(("rXYZ", "gXYZ", "bXYZ"), nominal)
        for a, b in zip(result[key], col))
    observed = samples([result[k] for k in ("rXYZ", "gXYZ", "bXYZ")], curves)
    result["delta_e76"] = {}
    def linear(x):
        return x/12.92 if x <= .04045 else ((x+.055)/1.055)**2.4
    for label, primaries in (("sRGB", [.64, .33, .30, .60, .15, .06]),
                             ("Display P3", [.68, .32, .265, .69, .15, .06])):
        reference = colorants(primaries+[.3127, .329])
        if label == "Display P3" and ver_major == 4:
            # Preserve nominal Delta E while recognizing the legal v4 encoding.
            result["matches_p3_pcs_fit"] = encoded == [*_pcs_fit(reference)[1], D50_PCS]
        ref = samples(reference, [linear]*3)
        result["delta_e76"][label] = {k: round(math.dist(ref[k], v), 4)
                                      for k, v in observed.items()}
    return result


def local_edid():
    text = subprocess.check_output(["ioreg", "-lw0"], text=True)
    panels = {bytes.fromhex(s) for s in re.findall(r'"IODisplayEDID" = <([0-9a-fA-F]+)>', text)
              if s[16:24].lower() == "148f4201"}
    if len(panels) != 1:
        raise ValueError("expected one EDO142, supply --edid")
    return panels.pop()


def active():
    script = """
    ObjC.import("AppKit")
    ObjC.import("CoreGraphics")
    function run() {
        const screens = $.NSScreen.screens
        for (let i = 0; i < screens.count; i++) {
            const s = screens.objectAtIndex(i)
            const id = s.deviceDescription.objectForKey("NSScreenNumber").unsignedIntValue
            if (!$.CGDisplayIsBuiltin(id)) continue
            const cg = $.NSColorSpace.alloc.initWithCGColorSpace($.CGDisplayCopyColorSpace(id))
            function encode(cs) { return ObjC.unwrap(cs.ICCProfileData.base64EncodedStringWithOptions(0)) }
            return JSON.stringify({NSScreen: encode(s.colorSpace), CGDisplayCopyColorSpace: encode(cg)})
        }
        throw Error("no built-in screen")
    }
    """
    data = subprocess.check_output(["osascript", "-l", "JavaScript", "-e", script])
    return {k: base64.b64decode(v, validate=True) for k, v in json.loads(data).items()}


def _parse_int_field(kv, key):
    val = kv.get(key)
    if val is None:
        return None
    if not re.fullmatch(r"-?\d+", val):
        raise ValueError(f"invalid integer field {key}={val!r}")
    return int(val)


def _parse_bool_field(kv, key):
    val = _parse_int_field(kv, key)
    return None if val is None else bool(val)


def parse_panel_snapshot(raw):
    kv = {}
    for token in (raw or "").strip().split():
        if "=" in token:
            k, v = token.split("=", 1)
            if k:
                kv[k] = v
    if not kv:
        raise ValueError("empty or invalid panel snapshot")

    internal = _parse_bool_field(kv, "internal")
    pipe = _parse_int_field(kv, "pipe")
    live = _parse_bool_field(kv, "live")
    bpc = _parse_int_field(kv, "bpc")
    lanes = _parse_int_field(kv, "lanes")
    dither = _parse_bool_field(kv, "dither")
    ten = _parse_bool_field(kv, "ten")
    plane10 = _parse_bool_field(kv, "plane10")
    bpc10_active = _parse_bool_field(kv, "bpc10_active")
    ctm_allowed = _parse_bool_field(kv, "ctm_allowed")
    ctm_active = _parse_bool_field(kv, "ctm_active")
    hdr_optin = _parse_bool_field(kv, "hdr_optin")
    hdr_ready = _parse_bool_field(kv, "hdr_ready")
    hdr_active = _parse_bool_field(kv, "hdr_active")
    degamma = _parse_bool_field(kv, "degamma")
    ctm_v2 = _parse_bool_field(kv, "ctm_v2")
    sdp = _parse_bool_field(kv, "sdp")
    aux_hdr = _parse_bool_field(kv, "aux_hdr")
    dsc = _parse_bool_field(kv, "dsc")
    psr = _parse_bool_field(kv, "psr")
    psr2 = _parse_bool_field(kv, "psr2")
    fbc = _parse_bool_field(kv, "fbc")

    true_10bit_direct = False
    pseudo_10bit_dithered = False
    if internal is False or live is False:
        output_mode = "inactive"
        verdict = "internal panel link inactive or non-internal"
    elif bpc == 10 and dither is False and plane10 is True and bpc10_active is False:
        output_mode = "link_10bit_mismatch"
        verdict = "10-bit registers active but bpc10_active=0 (bpc=10, dither=0, plane10=1, bpc10_active=0)"
    elif bpc == 10 and dither is False and plane10 is True:
        output_mode = "true_10bit_direct"
        true_10bit_direct = True
        verdict = "true 10-bit undithered direct (bpc=10, dither=0, plane10=1)"
    elif bpc == 10 and dither is False and plane10 is False:
        output_mode = "link_10bit_plane_8bit"
        verdict = "10-bit undithered link active, plane still 8-bit (bpc=10, dither=0, plane10=0)"
    elif bpc == 10 and dither is True:
        output_mode = "link_10bit_dithered"
        verdict = "10-bit link with dithering enabled (bpc=10, dither=1)"
    elif bpc == 8 and dither is True:
        output_mode = "pseudo_10bit_8bit_dithered"
        pseudo_10bit_dithered = True
        verdict = "pseudo 10-bit via 8-bit dither (bpc=8, dither=1)"
    elif bpc == 8 and dither is False:
        output_mode = "native_8bit"
        verdict = "native 8-bit undithered (bpc=8, dither=0)"
    else:
        output_mode = f"bpc_{bpc}" if bpc is not None else "unknown"
        verdict = f"unclassified link state (bpc={bpc}, dither={dither}, plane10={plane10})"

    bpc10_fields = {k: v for k, v in kv.items() if k.startswith("bpc10_")}
    out = dict(
        available=True,
        source="debug.intelxefb_panel_snapshot",
        internal=internal,
        pipe=pipe,
        live=live,
        bpc=bpc,
        lanes=lanes,
        dither=dither,
        ten=ten,
        plane10=plane10,
        bpc10_active=bpc10_active,
        ctm_allowed=ctm_allowed,
        ctm_active=ctm_active,
        hdr_optin=hdr_optin,
        hdr_ready=hdr_ready,
        hdr_active=hdr_active,
        degamma=degamma,
        ctm_v2=ctm_v2,
        sdp=sdp,
        aux_hdr=aux_hdr,
        dsc=dsc,
        psr=psr,
        psr2=psr2,
        fbc=fbc,
        output_mode=output_mode,
        true_10bit_direct=true_10bit_direct,
        pseudo_10bit_dithered=pseudo_10bit_dithered,
        verdict=verdict,
    )
    for reg in ("ddi", "msa", "pipe_misc", "plane", "data_mn", "link_mn", "rate"):
        if reg in kv:
            out[reg] = kv[reg]
    if bpc10_fields:
        out["bpc10_fields"] = bpc10_fields
    return out


def local_panel_snapshot():
    res = subprocess.run(
        ["sysctl", "-n", "debug.intelxefb_panel_snapshot"],
        capture_output=True,
        text=True,
        check=False,
    )
    text = (res.stdout or "").strip()
    if res.returncode != 0 or not text:
        return None
    return text


def summarize_color_alignment(profiles):
    active_prof = profiles.get("NSScreen") or profiles.get("CGDisplayCopyColorSpace")
    if not active_prof:
        return None
    disk_edid = [
        p for p, item in profiles.items()
        if p.startswith("/") and item.get("device_match") and (item.get("ndin") or {}).get("matches")
    ]
    p3_de = (active_prof.get("delta_e76") or {}).get("Display P3") or {}
    err = active_prof.get("max_matrix_error_vs_edid")
    exact = bool(active_prof.get("panel_icc_exact_match"))
    suspected_p3 = (
        not exact
        and err is not None
        and err > 0.01
        and (active_prof.get("matches_p3_pcs_fit", False)
             or all(p3_de.get(c, 99.0) < 0.1 for c in ("red", "green", "blue")))
    )
    matches = active_prof.get("matches_pcs_fit", err is not None and err < 0.001)
    return dict(
        active_matches_edid=bool(exact and matches),
        active_panel_icc_exact_match=exact,
        active_max_matrix_error_vs_edid=err,
        active_trc_gamma=list(active_prof.get("trc_gamma") or ()),
        active_trc_type=list(active_prof.get("trc_type") or ()),
        suspected_generic_p3_mismatch=suspected_p3,
        available_edid_disk_profiles=disk_edid,
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--edid", type=Path, help="binary EDID, skip live display queries")
    parser.add_argument("--icc", type=Path, action="append", help="additional ICC to inspect")
    parser.add_argument("--panel-snapshot", help="raw debug.intelxefb_panel_snapshot string for offline 10-bit link audit")
    out_group = parser.add_mutually_exclusive_group()
    out_group.add_argument("--write-icc", type=Path, help="new ICC v2.4 file only, outside protected/system/repo paths")
    out_group.add_argument("--generate-icc", type=Path, help="new ICC v4.3 EDID-matched panel profile (gamma 2.2 + Bradford chad), never installs")
    parser.add_argument("--icc-version", type=int, choices=(2, 4), help="ICC specification major version (default: 4 for --generate-icc, 2 for --write-icc)")
    parser.add_argument("--trc", choices=("gamma22", "edid", "srgb", "curv"), help="TRC curve mode (default: gamma22 for --generate-icc, curv for --write-icc)")
    parser.add_argument("--icc-name", help="optional profile description name for generated ICC")
    args = parser.parse_args()
    edid = decode(args.edid.read_bytes() if args.edid else local_edid())
    report = dict(edid=edid, profiles={}, note="Nominal EDID only, no instrument calibration. "
                  "Delta E76 uses identical RGB code values, not measured display errors.")
    paths = args.icc or []
    if args.panel_snapshot is not None:
        report["panel_link"] = parse_panel_snapshot(args.panel_snapshot)
    elif not args.edid:
        snap = local_panel_snapshot()
        report["panel_link"] = (
            parse_panel_snapshot(snap)
            if snap is not None
            else dict(available=False, source="debug.intelxefb_panel_snapshot")
        )
    if not args.edid:
        folder = Path("/Library/ColorSync/Profiles/Displays")
        disk = {str(p): p.read_bytes() for p in sorted(folder.glob("Built-In Retina OLED Display-*.icc"))}
        profiles = report["profiles"]
        for name, raw in disk.items():
            profiles[name] = profile(raw, edid)
        for name, raw in active().items():
            item = profiles[name] = profile(raw, edid)
            item["panel_icc_paths"] = [p for p, b in disk.items() if b == raw and
                                       profiles[p]["device_match"] and (profiles[p]["ndin"] or {}).get("matches")]
            item["panel_icc_exact_match"] = bool(item["panel_icc_paths"])
        alignment = summarize_color_alignment(profiles)
        if alignment is not None:
            report["color_alignment"] = alignment
    for path in paths:
        report["profiles"][str(path)] = profile(path.read_bytes(), edid)
    out_target = args.generate_icc or args.write_icc
    if out_target:
        is_generate = args.generate_icc is not None
        label = "--generate-icc output" if is_generate else "--write-icc output"
        version = args.icc_version if args.icc_version is not None else (4 if is_generate else 2)
        trc = args.trc if args.trc is not None else ("gamma22" if is_generate else "curv")
        path = guard_icc_output(out_target, label=label)
        raw = make_icc(edid, version=version, trc=trc, name=args.icc_name)
        report["generated"] = profile(raw, edid, strict_xyz=version == 4)
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as f:
            f.write(raw)
    print(json.dumps(report, indent=2, allow_nan=False))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, struct.error, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
