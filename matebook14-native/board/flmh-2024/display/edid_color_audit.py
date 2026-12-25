"""Read the built-in display, or use --edid FILE offline. JSON output.
--write-icc NEW_FILE creates a nominal EDID profile, never installs it.
Delta E76 compares identical encoded RGB inputs in D50 Lab, without a CMM,
gamut mapping or measurements. No instrument calibration is implied.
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


def guard_icc_output(target: Path, *, root: Path = MONOREPO_ROOT) -> Path:
    return guard_output(
        target,
        root,
        "--write-icc output",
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


def fixed(values):
    return struct.pack(">"+str(len(values))+"i", *(round(v*65536) for v in values))


def make_icc(edid):
    gamma = edid["gamma"]
    if gamma is None:
        raise ValueError("undefined EDID gamma")
    desc = ("EDID nominal "+edid["sha256"]+"\0").encode()
    tags = {b"desc": b"desc"+bytes(4)+struct.pack(">I", len(desc))+desc+bytes(78),
            b"cprt": b"text"+bytes(4)+b"EDID nominal, no instrument calibration\0",
            b"wtpt": b"XYZ "+bytes(4)+fixed(D50),
            b"vcgt": b"vcgt"+bytes(4)+struct.pack(">I", 1)+fixed([1, 0, 1]*3),
            b"ndin": b"ndin"+bytes(4)+struct.pack(">I", 54)+fixed(edid["rgbw"]+[gamma]*3)+bytes(6)}
    for channel, xyz in zip((b"r", b"g", b"b"), colorants(edid["rgbw"])):
        tags[channel+b"XYZ"] = b"XYZ "+bytes(4)+fixed(xyz)
        tags[channel+b"TRC"] = b"curv"+bytes(4)+struct.pack(">IH", 1, round(gamma*256))
    # Fixed creation epoch for byte-reproducible v2 profiles.
    buf = bytearray(132+12*len(tags))
    struct.pack_into(">I12s6H4s", buf, 8, 0x02400000, b"mntrRGB XYZ ", 2000, 1, 1, 0, 0, 0, b"acsp")
    buf[68:80] = fixed(D50)
    struct.pack_into(">I", buf, 128, len(tags))
    for i, (name, data) in enumerate(tags.items()):
        struct.pack_into(">4sII", buf, 132+i*12, name, len(buf), len(data))
        buf.extend(data+bytes(-len(data) % 4))
    struct.pack_into(">I", buf, 0, len(buf))
    return bytes(buf)


def curve(data):
    if data[:4] == b"curv":
        n, = struct.unpack_from(">I", data, 8)
        if not n:
            return 1., lambda x: x
        if n == 1:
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
        kind, = struct.unpack_from(">H", data, 8)
        if kind <= 4:
            n = (1, 3, 4, 5, 7)[kind]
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


def profile(raw, edid):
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
    result = dict(sha256=hashlib.sha256(raw).hexdigest(), ndin=None, device_match=None)
    if b"mmod" in tags:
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
        if data[:4] != b"XYZ ":
            raise ValueError("missing "+name)
        result[name] = [v/65536 for v in struct.unpack_from(">3i", data, 8)]
    gamma, curves = zip(*(curve(tags.get(k, b"")) for k in (b"rTRC", b"gTRC", b"bTRC")))
    result["trc_gamma"] = gamma
    result["trc_type"] = [tags[k][:4].decode("ascii") for k in (b"rTRC", b"gTRC", b"bTRC")]
    nominal = colorants(edid["rgbw"])
    result["max_matrix_error_vs_edid"] = max(
        abs(a-b) for key, col in zip(("rXYZ", "gXYZ", "bXYZ"), nominal)
        for a, b in zip(result[key], col))
    observed = samples([result[k] for k in ("rXYZ", "gXYZ", "bXYZ")], curves)
    result["delta_e76"] = {}
    def linear(x):
        return x/12.92 if x <= .04045 else ((x+.055)/1.055)**2.4
    for label, primaries in (("sRGB", [.64, .33, .30, .60, .15, .06]),
                             ("Display P3", [.68, .32, .265, .69, .15, .06])):
        ref = samples(colorants(primaries+[.3127, .329]), [linear]*3)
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--edid", type=Path, help="binary EDID, skip live display queries")
    parser.add_argument("--icc", type=Path, action="append", help="additional ICC to inspect")
    parser.add_argument("--write-icc", type=Path, help="new file only, outside protected/system/repo paths")
    args = parser.parse_args()
    edid = decode(args.edid.read_bytes() if args.edid else local_edid())
    report = dict(edid=edid, profiles={}, note="Nominal EDID only, no instrument calibration. "
                  "Delta E76 uses identical RGB code values, not measured display errors.")
    paths = args.icc or []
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
    for path in paths:
        report["profiles"][str(path)] = profile(path.read_bytes(), edid)
    if args.write_icc:
        path = guard_icc_output(args.write_icc)
        raw = make_icc(edid)
        report["generated"] = profile(raw, edid)
        with path.open("xb") as f:
            f.write(raw)
    print(json.dumps(report, indent=2, allow_nan=False))


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, struct.error, subprocess.SubprocessError) as exc:
        raise SystemExit(str(exc))
