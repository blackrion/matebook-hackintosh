# SPDX-License-Identifier: MIT
"""Validate identifiers and exact dependencies of the copied artifacts."""
from pathlib import Path
import hashlib
import plistlib
import re
import subprocess
import sys

ext = Path(sys.argv[1]) / "System/Library/Extensions"
stage = Path(sys.argv[2])
mode = {"0": False, "1": True}[sys.argv[3]]


def info(directory):
    path = directory / "Contents/Info.plist"
    if not path.exists():
        path = directory / "Info.plist"
    return plistlib.loads(path.read_bytes())


def verify_collections(bundle, binary):
    root = Path("/System/Library/KernelCollections")
    boot = root / "BootKernelExtensions.kc"
    system = root / "SystemKernelExtensions.kc"
    report = subprocess.check_output(
        ["kmutil", "libraries", "--boot-path", boot, "--bundle-path", bundle.resolve(),
         "--unsupported"], text=True)
    imports = set(subprocess.check_output(["nm", "-ju", binary], text=True).split())
    libraries = info(bundle)["OSBundleLibraries"]
    owners = {
        "com.apple.iokit.IOPCIFamily": boot,
        "com.apple.iokit.IOSurface": boot,
        "com.apple.kpi.iokit": boot,
        "com.apple.kpi.libkern": boot,
        "com.apple.kpi.mach": boot,
        "com.apple.iokit.IOGraphicsFamily": system,
        "com.apple.iokit.IOAcceleratorFamily2": system,
        "com.apple.AppleGraphicsDeviceControl": system,
    }
    resolved = {}
    for symbol, path, provider, version in re.findall(
            r"^\s*(\S+) in (\S+): (\S+) \(([^)]+)\)", report, re.M):
        if symbol not in imports:
            continue
        if (symbol in resolved or owners.get(provider) != Path(path)
                or libraries.get(provider) != version):
            sys.exit(f"{binary.name} ambiguous or unexpected import: {symbol} {path} {provider} {version}")
        resolved[symbol] = ("BootKC" if Path(path) == boot else "SystemKC", provider, version)
    missing = imports - resolved.keys()
    if missing:
        sys.exit(f"{binary.name} incomplete kernel collection resolution: {sorted(missing)}")
    required = ({"com.apple.iokit.IOAcceleratorFamily2", "com.apple.iokit.IOSurface"}
                if binary.name == "XeGraphics" else
                {"com.apple.iokit.IOGraphicsFamily", "com.apple.AppleGraphicsDeviceControl"})
    required.add("com.apple.iokit.IOPCIFamily")
    if not required.issubset({v[1] for v in resolved.values()}) or "OSBundleRequired" in info(bundle):
        sys.exit(f"{binary.name} invalid 25G342 provider set or early boot declaration")
    rows = ["collection\tprovider\tversion\tsymbol"]
    rows.extend("\t".join((*resolved[key], key)) for key in sorted(resolved))
    path = stage / (binary.name + ".imports.tsv")
    table = "\n".join(rows) + "\n"
    if sys.argv[4:] == ["--read-only"]:
        if path.read_text() != table:
            sys.exit(f"{binary.name} stale import manifest")
    else:
        path.write_text(table)
    early = sum(v[0] == "BootKC" for v in resolved.values())
    print(f"{binary.name} BootKC={early} SystemKC={len(imports)-early} total={len(imports)} "
          "BootKC-only=NO")


shared = ["IOGraphicsFamily", "IOPCIFamily"] + [
    "System.kext/PlugIns/" + n for n in ("Mach", "IOKit", "Libkern")]
for name, providers in {
    "XeGraphics": shared + ["IOAcceleratorFamily2", "IOSurface"],
    "XeFramebuffer": shared + ["AppleGraphicsControl.kext/Contents/PlugIns/AppleGraphicsDeviceControl"],
    "XeMTLDriver": [],
}.items():
    bundle = stage / (name + (".kext" if providers else ".bundle"))
    data = info(bundle)
    if (data != info(Path(name)) or data["CFBundleIdentifier"] != "org.hacktion." + name
            or data["CFBundleExecutable"] != name):
        sys.exit("Unexpected metadata for " + name)
    if name == "XeGraphics":
        personality = data["IOKitPersonalities"][name]
        probe = personality["XeAppleGVAProbe"]
        icl = info(ext / "AppleIntelICLGraphics.kext")["IOKitPersonalities"]
        generations = {entry.get("IOGVACodec") for entry in icl.values()}
        if ({"IODVDBundleName", "IOVARendererID", "IOGVACodec"} & personality.keys()
                or probe["DiscoveryTypes"] != {"IODVDBundleName": "OSString", "IOVARendererID": "OSNumber"} or probe["Verified"] is not False
                or probe["CandidateRendererID"] != 0x01080001
                or (probe["KE1Class"], probe["KE1Variant"]) != (4, 2)
                or probe["ICLReference"]["IOGVACodec"] not in generations):
            sys.exit("Unexpected AppleGVA probe metadata")
    expected = {}
    for provider in providers:
        p = info(ext / (provider + ".kext"))
        expected[p["CFBundleIdentifier"]] = p["CFBundleVersion"]
    if data.get("OSBundleLibraries", {}) != expected:
        sys.exit(f"{name} requires {expected}")
    binary = bundle / "Contents/MacOS" / name
    if providers and len(subprocess.check_output(["otool", "-L", binary]).splitlines()) != 1:
        sys.exit("Dynamic dependency in " + name)
    if providers:
        fields = ("dispatch_faults missed_irq fallback_wakeups tlb_rt_us rc6_transitions mc6_transitions hang reset banned_clients"
                  if name == "XeGraphics" else
                  "vbl_miss steady_miss late_prod psr2_entries fbc_active bpc10_active")
        image = binary.read_bytes()
        if name == "XeGraphics":
            if any(key in image for key in (b"XeBootLeaseMTL7D55V1", b"XePowerLeaseMTL7D55V1")):
                sys.exit("Unexpected external boot or power handoff")
            manifest = Path("../intelxe-mtl/firmware/probe-guc.sha256").read_text()
            css_digest, = [line.split()[0] for line in manifest.splitlines() if "i915/mtl_guc_70.bin" in line]
            header = bytes.fromhex("06000000e1000000")
            locations = (i for i in range(len(image)) if image.startswith(header, i))
            copies = sum(hashlib.sha256(image[i:i+320320]).hexdigest() == css_digest for i in locations)
            if copies != int(mode):
                sys.exit("GuC 70.53.0 CSS digest or START isolation mismatch")
        if any(field.encode() + b"\0" not in image for field in fields.split()):
            sys.exit("Missing XeCounters dictionary fields in " + name)
        if mode:
            first = (("XeGFX: irq begin", "XeGFX: device get_name", "XeGFX: pipe submit", "XeGFX: open type=6")
                     if name == "XeGraphics" else ("XeFB: VBL register", "XeFB: VBL deliver", "XeFB: power"))
            for key in ("XeConnectDisplayV4", *first):
                if key.encode() not in image:
                    sys.exit(f"{name} missing display contract or first-touch marker {key}")
            diag = ("compositor_faults compositor_recoveries compositor_rebuilds pci_command pci_pmcsr_before pci_pmcsr gmd_id fw_gt0_ok fw_gt1_ok "
                    "context_capacity contexts_active compositor_guc_id contexts_quarantined contexts_banned "
                    "contexts_restored contexts_refused context_submissions context_doorbells context_timeouts "
                    "ggtt_base ggtt_valid_present ggtt_invalid_high wopcm_size wopcm_offset guc_status "
                    "media_wopcm_size media_wopcm_offset media_guc_status irq_reg irq_value guc_stage ggtt_ok irq_mode wake_count" if name == "XeGraphics" else
                    "color_commits color_readback_failures color_rollbacks psr2_exit_timeouts fbc_blocks psr2_requested "
                    "graphics_bound gop_base_hi gop_base_lo gop_width gop_height gop_conf gop_ddi gop_ctl gop_misc gop_h gop_v gop_surf gop_live gop_stride gop_size gop_pos gop_offset gop_dpa gop_stride_raw gop_reject_reason "
                    "bpc mode_id depth_index pixel_format refresh_hz vbl_enabled pipe_active display_queued display_retired linear_retired "
                    "mode_switch_count mode_switch_ns mode_error brightness_1024 tile4_base edid_blocks agdc_selector agdc_result "
                    "agdc_stream_configured agdc_port link_bpc rgb444")
            for key in [name + "Diag", "step", "failure", *diag.split()]:
                if key.encode() + b"\0" not in image:
                    sys.exit(f"{name} missing diagnostic {key}")
        verify_collections(bundle, binary)
        # The registration code is compiled out of the guarded start path.
        serializer = b"__ZN12OSSerializer9forTarget" in subprocess.check_output(["nm", "-ju", binary])
        if serializer != mode or (b"XeCounters\0" in image) != mode:
            sys.exit("XeCounters registration disagrees with START in " + name)
    print(name, "verified", len(expected), "exact KDK dependencies")
