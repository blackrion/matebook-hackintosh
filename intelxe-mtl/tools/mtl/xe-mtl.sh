#!/bin/bash
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd -P)
monorepo=$(cd "$repo/.." && pwd -P)
default_bundle() {
    local root=$monorepo/.devtools/ci-bundle latest=
    if [[ -s $root/SHA256SUMS.txt ]]; then
        printf '%s\n' "$root"
        return
    fi
    if [[ -d $root ]]; then
        latest=$(ls -1dt "$root"/run-* 2>/dev/null | head -n 1 || true)
        if [[ -n $latest && -d $latest ]]; then
            printf '%s\n' "$latest"
            return
        fi
    fi
    printf '%s\n' "$root"
}
bundle=${XE_MTL_BUNDLE_DIR:-$(default_bundle)}
effective= root=/ efi= backup= out= apply=0 skip=0 stage=
die() { echo "$*" >&2; exit 1; }
usage() {
    cat <<EOF
xe-mtl.sh status | check | verify stage1|stage2|stage3 | report [--out DIR]
xe-mtl.sh stage1|stage2|stage3 --efi-dir DIR [--apply]
xe-mtl.sh rollback [--efi-dir DIR] [--backup DIR] [--apply]
Options: --bundle-dir DIR, --root DIR (offline), --skip-auxkc (offline or preview)
Stage 1 saves backups on EFI. Full stages use /Library/Application Support/intelxe-mtl-backups.
Use --backup for an EFI-only rollback without --efi-dir. Reboot before verify.
EOF
}
cmd=${1:-help}
case $cmd in
    help|-h|--help) usage; exit ;;
    status|check|report|stage[123]|rollback|verify) shift ;;
    *) usage >&2; exit 2 ;;
esac
if [[ $cmd == verify ]]; then
    stage=${1:-}
    [[ $stage == stage[123] ]] || die "Expected stage1, stage2 or stage3"
    shift
fi
while (($#)); do
    case $1 in
        --apply) apply=1 ;;
        --skip-auxkc) skip=1 ;;
        --root|--efi-dir|--bundle-dir|--out|--backup)
            [[ -n ${2:-} && $2 != --* ]] || die "Missing value for $1"
            case $1 in
                --root) root=$2 ;;
                --efi-dir) efi=$2 ;;
                --bundle-dir) bundle=$2 ;;
                --out) out=$2 ;;
                --backup) [[ $cmd == rollback ]] || die "--backup requires rollback"; backup=$2 ;;
            esac
            shift ;;
        *) die "Unknown option $1" ;;
    esac
    shift
done
root=$(cd -- "$root" && pwd -P)
[[ $bundle == /* ]] || bundle=$PWD/$bundle
loaded() { grep -Eiq "(^|[.[:space:]])$1([ (]|$)" <<<"$modules"; }

telemetry() {
    local key
    for key in "$@"; do sysctl "$key" 2>/dev/null || echo "$key unavailable"; done
}
tile4_status() {
    echo 'Wave E2 / Display 14 DPT'
    ioreg -r -c IntelXeFramebuffer -d 1 2>/dev/null | grep '"IntelXeFBTile4Scanout" =' || echo 'IntelXeFBTile4Scanout unavailable'
    telemetry debug.intelxefb_tile4_stats
}
disk_uuid() {
    dwarfdump --uuid "$1" 2>/dev/null | awk '$1 == "UUID:" && $3 == "(x86_64)" { print toupper($2) }' || true
}
show_status() {
    local modules name live disk state lib=${root%/}/Library
    modules=$(kmutil showloaded 2>/dev/null || true)
    for name in IntelXe IntelXeFB NMXAccel NMXAGDC; do
        live=$(awk -v name="$name" '{for(i=1;i<=NF;i++) if ($i ~ ("[.]" name "$") && length($(i+2)) == 36) print toupper($(i+2))}' <<<"$modules")
        disk=$(disk_uuid "$lib/Extensions/$name.kext/Contents/MacOS/$name")
        state=UNKNOWN
        if [[ -n $live && -n $disk ]]; then
            if [[ $live == "$disk" ]]; then state=MATCH; else state='WARNING DRIFT'; fi
        fi
        echo "$name loaded=${live:-unavailable} disk=${disk:-unavailable} $state"
    done
    disk=$(disk_uuid "$lib/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver")
    echo "NVMTLDriver disk=${disk:-unavailable} (user space, no kmutil UUID)"
    telemetry kern.bootargs
    echo 'Wave E1 / UMA'
    telemetry debug.intelxe.surfvram debug.intelxe.surfvram_stats
    tile4_status
    echo '120 Hz / present'
    local trace
    if trace=$(sysctl -n debug.intelxefb_frame_trace_summary 2>/dev/null); then
        echo "FrameTrace R_scan / R_flip (permille) $trace"
    else
        echo 'FrameTrace unavailable (pending IntelXeFB deployment or retry)'
    fi
    telemetry debug.intelxefb_pacing debug.nmxaccel_present_us debug.nmxaccel_present_window debug.nmxaccel_vbl_miss debug.nmxaccel_vbl_nophase
    echo SLPC
    telemetry debug.intelxe.sensors debug.intelxe.disp_boost_stats
}
if [[ $cmd == status ]]; then
    [[ $apply == 0 ]] || die 'status is read-only'
    show_status
    exit 0
fi

check_bundle() {
    local name path binary ftype names=IntelXe
    [[ -s $bundle/SHA256SUMS.txt ]] || die "Missing checksums"
    (cd "$bundle" && shasum -a 256 -c SHA256SUMS.txt)
    if [[ $cmd != stage1 ]]; then
        [[ -f $bundle/GPUBundles/nvmtl/intel_icd.json ]] || die "Missing ICD"
        names="$names NMXAccel NVMTLDriver"
        [[ -f $bundle/GPUBundles/nvmtl/libvulkan_intel.dylib ]] || die "Missing libvulkan_intel.dylib"
        for path in "$bundle"/GPUBundles/nvmtl/*.dylib; do
            [[ -f $path ]] || die "Expected x86_64 Mach-O: $path"
            ftype=$(file -b "$path")
            [[ $ftype == *Mach-O*x86_64* ]] || die "Expected x86_64 Mach-O: $path"
            echo "$ftype"
            codesign --verify --deep --strict "$path"
        done
        [[ $cmd == stage2 ]] || names="$names IntelXeFB NMXAGDC"
    fi
    local plists=()
    for name in $names; do
        case $name in
            NVMTLDriver) path=$bundle/GPUBundles/$name.bundle ;;
            *) path=$bundle/kexts/$name.kext ;;
        esac
        binary=$path/Contents/MacOS/$name
        plists+=("$path/Contents/Info.plist")
        [[ -f $binary ]] || die "Missing x86_64 binary $binary"
        ftype=$(file -b "$binary")
        [[ $ftype == *x86_64* ]] || die "Missing x86_64 binary $binary"
        echo "$ftype"
        [[ $name == IntelXe ]] || codesign --verify --deep --strict "$path"
    done
    plutil -lint "${plists[@]}"
}

check_host() {
    local name
    [[ $(sw_vers -productVersion) == 26.* && $(uname -m) == x86_64 ]] || die "Requires macOS 26 x86_64"
    csrutil status || echo "Warning: SIP status unavailable"
    effective=$(sysctl -n kern.bootargs)
    echo "${effective:-boot-args unavailable}"
    echo "Warning: SIP and AMFI may prevent loading third-party drivers. Check policy before reboot."
    modules=$(kmutil showloaded)
    for name in UEFIGraphicsFB IntelXe; do
        if loaded "$name"; then echo "$name loaded"; else echo "$name not loaded"; fi
    done
    check_pci host
}

check_pci() {
    ioreg -a -r -c IOPCIDevice | python3 -c '
import plistlib,sys
stage = sys.argv[1]
def matches(node):
    return (node.get("vendor-id") == bytes.fromhex("86800000") and
            node.get("device-id") == bytes.fromhex("557d0000"))
def walk(nodes):
    for node in nodes:
        yield node
        yield from walk(node.get("IORegistryEntryChildren", []))
devices = [n for n in walk(plistlib.loads(sys.stdin.buffer.read())) if matches(n)]
if not devices:
    sys.exit("PCI 8086:7D55 missing")
if stage == "stage2" and not any(n.get("IntelXeReady") for n in devices):
    sys.exit("IntelXeReady missing on 8086:7D55")
if stage == "stage3" and not any(
        "IntelXeFramebuffer" in (child.get("IOObjectClass"), child.get("IOClass"), child.get("IORegistryEntryName"))
        for n in devices for child in walk(n.get("IORegistryEntryChildren", []))):
    sys.exit("IntelXeFramebuffer missing on 8086:7D55")
if stage == "stage3":
    for node in walk(devices):
        if not matches(node) and "NMXAccel" not in (
                node.get("IOObjectClass"), node.get("IOClass"), node.get("IORegistryEntryName")):
            continue
        cores = node.get("gpu-core-count")
        if type(cores) is int and cores > 0:
            print("gpu-core-count:", cores)
            break
    else:
        sys.exit("Missing positive gpu-core-count on 8086:7D55 or NMXAccel")
print("Found PCI 8086:7D55")' "$1"
}

verify() {
    local name names=IntelXe args heads sensors state path
    args=$(sysctl -n kern.bootargs)
    check_pci "$stage"
    modules=$(kmutil showloaded)
    case $stage in
        stage2) names="IntelXe NMXAccel" ;;
        stage3) names="IntelXe NMXAccel IntelXeFB NMXAGDC" ;;
    esac
    for name in $names; do loaded "$name" || die "$name not loaded"; done
    case $stage in
        stage1)
            grep -E '(^|[[:space:]])xeprobe=0x7d55([[:space:]]|$)' <<<"$args" || die "Missing xeprobe=0x7d55"
            sysctl debug.xeprobe.info
            for name in 1 2 3 4 5 9; do echo "tools/report/xeprobe.sh $name"; done ;;
        stage2)
            if loaded IntelXeFB || loaded NMXAGDC; then die "Unexpected display driver in stage2"; fi
            [[ " $args " == *" -intelxe_allow_mtl "* && " $args " == *" -intelxe_nofb "* ]] || die "Wrong stage2 boot-args"
            sysctl debug.intelxe.stats
            "$bundle/tests/mtl_smoke"
            "$bundle/tests/mtl_cube_read" ;;
        stage3)
            [[ " $args " == *" -intelxe_allow_mtl "* && " $args " == *" -intelxefb_allow_mtl "* &&
               " $args " != *" -intelxe_nofb "* ]] || die "Wrong stage3 boot-args"
            sensors=$(sysctl debug.intelxe.sensors)
            echo "$sensors"
            [[ $sensors != *unavailable* ]] || die "IntelXe sensors unavailable"
            state=$(sysctl debug.intelxe.state)
            echo "Media GT1 status"
            grep -E 'media GT|HuC|VCS' <<<"$state" || echo "No media status reported"
            echo "Installed nvmtl dylibs"
            for path in "${root%/}"/Library/GPUBundles/nvmtl/*.dylib; do
                if [[ -f $path ]]; then echo "${path##*/}"; fi
            done
            [[ -f $root/Library/LaunchDaemons/io.github.yusufklncc.intelxe.guard.plist ]] || die "Missing intelxe-guard plist"
            tile4_status
            sysctl debug.intelxefb_pacing
            if heads=$(LC_ALL=C sysctl debug.nmxaccel_heads 2>&1); then
                echo "$heads"
            elif [[ $(id -u) != 0 && ( $heads == *"Operation not permitted"* || $heads == *EPERM* ) ]]; then
                echo "Warning: $heads" >&2
            else
                die "$heads"
            fi
            "$bundle/tests/mtl_smoke" ;;
    esac
}

capture() {
    local dest=$1
    shift
    "$@" >"$out/$dest.txt" 2>&1 || echo "Warning: $dest incomplete" >&2
}
compute_live() {
    if [[ $root == / ]]; then
        live=1
    elif [[ -z ${PYTHONPATH:-} ]]; then
        if [[ -e $root/Library && $root/Library -ef /Library ]]; then live=1; else live=0; fi
    else
        live=$(python3 - "$root" <<'PY'
import os, sys
from pathlib import Path
root = Path(sys.argv[1])
lib = root / 'Library'
print(int(root == Path('/') or (lib.exists() and os.path.samefile(lib, '/Library'))))
PY
        )
    fi
}
live=auto
case $cmd in
    check)
        compute_live
        if [[ $live == 1 ]]; then check_host; else echo "Offline: skipping host checks"; fi
        check_bundle; exit ;;
    verify) verify; exit ;;
    report)
        umask 077
        out=${out:-$PWD}
        [[ $out == /* ]] || out=$PWD/$out
        mkdir -p "$out"
        out=$(mktemp -d "$out/xe-mtl.XXXXXXXX")
        echo "Private raw diagnostics in $out. Review before sharing."
        capture boot nvram boot-args
        capture sip csrutil status
        capture loaded kmutil showloaded
        capture gfx ioreg -r -n GFX0 -l
        capture debug sysctl debug.xeprobe.info debug.xeprobe.log debug.intelxe.stats debug.intelxefb_pacing debug.nmxaccel_heads
        if [[ -f $repo/tools/report/collect-macos.sh ]]; then
            sh "$repo/tools/report/collect-macos.sh" --no-mount --out "$out"
        fi
        exit ;;
esac
if [[ $apply == 1 ]]; then
    compute_live
    if [[ $live == 1 ]]; then
        [[ $skip == 0 ]] || die "Cannot skip live AuxKC rebuild"
        [[ $(id -u) == 0 ]] || die "Run with sudo"
        if [[ $cmd != rollback ]]; then check_host; fi
    fi
    if [[ $cmd != rollback ]]; then check_bundle; fi
fi

# Keep plist parsing, snapshot metadata and the filesystem transaction together.
python3 - "$cmd" "$root" "$efi" "$bundle" "$backup" "$apply" "$skip" "$live" "$effective" <<'PY'
import datetime, fcntl, hashlib, json, os, plistlib, shutil, stat, subprocess, sys, tempfile
from pathlib import Path

cmd, root, volume, bundle, backup, apply, skip, live, effective = sys.argv[1:]
root, bundle = Path(root).resolve(strict=True), Path(bundle).resolve()
lib = root / 'Library'
if live == 'auto':
    live = root == Path('/') or (lib.exists() and os.path.samefile(lib, '/Library'))
else:
    live = live == '1'
apply = apply == '1'
store = lib / 'Application Support/intelxe-mtl-backups'
guid = '7C436110-AB2A-4BBB-A880-FE41995C9F82'
flags = dict(stage1='-intelxe_off xeprobe=0x7d55',
             stage2='-intelxe_allow_mtl -intelxe_nofb',
             stage3='-intelxe_allow_mtl -intelxefb_allow_mtl')
conflicts = set(' '.join(flags.values()).split() + [
    '-intelxefb_off', '-intelxe_noaccel', '-intelxe_nometal', '-b580off',
    '-b580nofb', '-b580fboff', '-b580noaccel', '-b580nometal'])
run = subprocess.check_call

def require(ok, message):
    if not ok:
        sys.exit(str(message))

def edit(config):
    entries = config.setdefault('Kernel', {}).setdefault('Add', [])
    xe = None
    fallback = False
    for index in reversed(range(len(entries))):
        entry = entries[index]
        path = entry.get('BundlePath', '').lower()
        if path == 'intelxe.kext':
            if xe is not None:
                del entries[index]
            else:
                xe = entry
        elif path == 'uefigraphicsfb.kext':
            fallback = True
            entry['Enabled'] = cmd != 'stage3'
    if cmd != 'stage3':
        fb = oc / 'Kexts/UEFIGraphicsFB.kext'
        require(fallback and fb.is_dir() and not fb.is_symlink(), 'Missing UEFIGraphicsFB.kext fallback')
    if xe is None:
        xe = {}
        entries.append(xe)
    xe.update(Enabled=True, BundlePath='IntelXe.kext', ExecutablePath='Contents/MacOS/IntelXe',
              PlistPath='Contents/Info.plist', Arch='x86_64', Comment='IntelXe MTL',
              MinKernel='', MaxKernel='')
    nv = config.setdefault('NVRAM', {})
    add = nv.setdefault('Add', {}).setdefault(guid, {})
    args = [a for a in add.get('boot-args', '').split()
            if a not in conflicts and not a.startswith('xeprobe=')]
    delete = nv.setdefault('Delete', {}).setdefault(guid, [])
    if 'boot-args' not in delete:
        keys = {a.partition('=')[0] for a in args}
        for arg in effective.split():
            key = arg.partition('=')[0]
            if key not in keys and arg not in conflicts and key != 'xeprobe':
                args.append(arg)
                keys.add(key)
        delete.append('boot-args')
    add['boot-args'] = ' '.join(args + [flags[cmd]])
    print('Kernel/Add:', xe, 'UEFIGraphicsFB:', dict(stage1='enabled', stage2='enabled', stage3='disabled')[cmd])
    print('NVRAM Delete boot-args; set', add['boot-args'])
    return plistlib.dumps(config, sort_keys=False)

def lint(path):
    run(['plutil', '-lint', str(path)])

def safe_path(base, path):
    current = base
    for part in path.relative_to(base).parts:
        current /= part
        require(not current.is_symlink(), 'Unsafe link: ' + str(current))

def check_vault(data):
    security = plistlib.loads(data).get('Misc', {}).get('Security', {})
    require(security.get('Vault', 'Optional') == 'Optional' and
            not any(os.path.lexists(oc / name) for name in ('vault.plist', 'vault.sig')),
            'OpenCore Vault must be disabled')

def manifest(directory):
    hashes = {}
    for path in directory.rglob('*'):
        require(not path.is_symlink(), 'Unsafe snapshot link: ' + str(path))
        if path.is_dir() or path == directory / 'snapshot.json':
            continue
        require(path.is_file(), 'Invalid snapshot file: ' + str(path))
        digest = hashlib.sha256()
        with path.open('rb') as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b''):
                digest.update(chunk)
        hashes[str(path.relative_to(directory))] = digest.hexdigest()
    return hashes

def rebuild(temps, undo):
    kc = lib / 'KernelCollections/AuxiliaryKernelExtensions.kc'
    safe_path(root, kc)
    kc.parent.mkdir(parents=True, exist_ok=True)
    kernel = Path('/System/Library/Kernels/kernel')
    args = ['kmutil', 'create', '-n', 'aux', '--volume-root', '/', '--allow-missing-kdk']
    if kernel.is_file():
        args += ['--kernel', str(kernel)]
    temp = Path(tempfile.mkdtemp(dir=str(kc.parent)))
    temps.append(temp)
    new, old = temp / kc.name, temp / 'old'
    run(args + ['-B', '/System/Library/KernelCollections/BootKernelExtensions.kc',
                '-S', '/System/Library/KernelCollections/SystemKernelExtensions.kc',
                '--repository', '/Library/Extensions', '-A', str(new), '-z'])
    require(new.stat().st_size, 'Empty AuxKC')
    output = subprocess.check_output(
        ['kmutil', 'inspect', '-a', 'x86_64', '-A', str(new), '--no-variant-extension', '-z'],
        text=True)
    inspected = {line.split()[0] for line in output.splitlines() if line.strip()}
    for name, bid in (('NMXAccel.kext', 'com.nullmoth.NMXAccel'),
                      ('IntelXeFB.kext', 'io.github.yusufklncc.IntelXeFB'),
                      ('NMXAGDC.kext', 'com.nullmoth.NMXAGDC')):
        if sources[name] is not None:
            require(bid in inspected, f'Missing AuxKC bundle: {bid}')
        else:
            require(bid not in inspected, f'Unexpected AuxKC bundle: {bid}')
    if kc.exists():
        os.link(kc, old)
    undo.append((kc, old))
    os.replace(new, kc)

efi = Path(volume).resolve(strict=True) if volume else None
rollback = cmd == 'rollback'
if rollback:
    if backup:
        snap = Path(backup).resolve(strict=True)
    else:
        candidates = []
        for base in ([efi / 'intelxe-mtl-backups', store] if efi else [store]):
            latest = base / 'latest'
            if latest.is_file():
                candidate = base / latest.read_text().strip()
                require(candidate.parent == base and candidate.name != '..' and not candidate.is_symlink(), 'Invalid latest pointer')
                if not efi or json.loads((candidate / 'snapshot.json').read_text())['efi'] == str(efi):
                    candidates.append(candidate)
        require(candidates, 'No matching backup. Specify --backup DIR')
        snap = max(candidates, key=lambda p: p.name)
    meta = json.loads((snap / 'snapshot.json').read_text())
    efi = efi or Path(meta['efi']).resolve(strict=True)
    require(meta['efi'] == str(efi) and meta['root'] == str(root), 'Backup target mismatch')
    require(manifest(snap) == meta.get('sha256'), 'Snapshot checksum mismatch')
    stage = meta['stage']
    require(stage in flags, 'Unknown backup stage')
else:
    stage = cmd
require(efi, 'Specify --efi-dir DIR')
oc = efi / 'EFI/OC'
config = oc / 'config.plist'
require(config.is_file() and (oc / 'Kexts').is_dir(), 'Invalid OpenCore directory')
safe_path(efi, config)
original = config.read_bytes()
check_vault(original)
if apply:
    lock = open(efi / '.xe-mtl.lock', 'a', opener=lambda p, flags: os.open(p, flags | os.O_NOFOLLOW, 0o600))
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    require(config.read_bytes() == original, 'Config changed during preflight. Retry.')
    check_vault(original)
full = stage != 'stage1'
base = store if full else efi / 'intelxe-mtl-backups'
targets = {'config.plist': config, 'IntelXe.kext': oc / 'Kexts/IntelXe.kext'}
guard_label = 'io.github.yusufklncc.intelxe.guard'
guard_script = Path('Application Support/intelxe-mtl/intelxe-guard.sh')
guards = {'intelxe-guard.plist': lib / 'LaunchDaemons' / (guard_label + '.plist'),
          'intelxe-guard.sh': lib / guard_script}
if full:
    for name in ('IntelXeFB.kext', 'NMXAccel.kext', 'NMXAGDC.kext'):
        targets[name] = lib / 'Extensions' / name
    for name in ('NVMTLDriver.bundle', 'NVMTLDriverLib.bundle', 'NVMTLDriver.use-library',
                 'nvmtl', 'nvmtl-allow.txt'):
        targets[name] = lib / 'GPUBundles' / name
    targets.update(guards)
files = set(guards) | {'config.plist', 'nvmtl-allow.txt', 'NVMTLDriver.use-library'}
for name, path in list(targets.items()) + [('backup', base)]:
    safe_path(root if lib in path.parents else efi, path)
    if path.exists():
        require(path.is_file() if name in files else path.is_dir(), path)
print('Applying' if apply else 'Dry run:', cmd)
if rollback:
    if full:
        # Snapshots predating guard management have no guard entries.
        for name in guards:
            if name not in meta['present']:
                del targets[name]
    require(set(meta['present']) == set(targets), 'Incomplete snapshot metadata')
    print('Restore', snap)
    sources = {}
    for name in targets:
        src = snap / name
        require(not src.is_symlink() and src.exists() == meta['present'][name], 'Damaged backup: ' + name)
        sources[name] = src if src.exists() else None
    lint(snap / 'config.plist')
    sources['config.plist'] = (snap / 'config.plist').read_bytes()
    check_vault(sources['config.plist'])
else:
    lint(config)
    sources = {'config.plist': edit(plistlib.loads(original))}
    stamp = datetime.datetime.utcnow().strftime('%Y%m%dT%H%M%S%fZ')
    snap = base / (stamp + '-' + cmd)
    print('Backup to', snap, 'and update', base / 'latest')
    for name in targets:
        if name.endswith('.kext'):
            remove = cmd == 'stage2' and name in ('IntelXeFB.kext', 'NMXAGDC.kext')
            sources[name] = None if remove else bundle / 'kexts' / name
    if full:
        if stage == 'stage3':
            sources['intelxe-guard.plist'] = plistlib.dumps(dict(
                Label=guard_label, RunAtLoad=True,
                ProgramArguments=['/bin/sh', str(Path('/Library') / guard_script)]))
            sources['intelxe-guard.sh'] = br"""#!/bin/sh
# intel-gpu-macos-driver: writes the boot guard's "cleared" to NVRAM from userspace (see install.sh, guard_install)
i=0
while [ $i -lt 40 ]; do
    # a held boot on the firmware framebuffer (IntelXe.kext 0.1.5 and later): IntelXeFB does not start, nothing to clear;
    # the hold stays in intelxe-accel-off until it is cleared (IntelXe Manager, or nvram intelxe-accel-off=ok intelxe-guard=ok)
    if /usr/sbin/sysctl -n debug.intelxe.bootguard 2>/dev/null | /usr/bin/grep -qx 'display=firmware'; then
        /usr/bin/logger -t intelxe-guard "held boot on the firmware framebuffer: nothing to clear ($(/usr/sbin/sysctl -n debug.intelxe.bootguard 2>/dev/null | /usr/bin/grep -E '^(held_by|reason)=' | /usr/bin/tr '\n' ' '))"
        exit 0
    fi
    g=$(/usr/sbin/ioreg -rd1 -c IntelXeFramebuffer | /usr/bin/sed -n 's/.*"IntelXeFBGuard" = "\(.*\)"/\1/p' | /usr/bin/head -1)
    case "$g" in
        cleared*)
            /usr/sbin/nvram intelxe-guard=ok
            /usr/sbin/nvram intelxe-guard-cleared="$(/bin/date +%Y%m%d-%H%M%S)"   # a new value each boot, so a write happens
            /usr/bin/logger -t intelxe-guard "boot guard cleared in NVRAM ($g)"
            exit 0;;
    esac
    /bin/sleep 15
    i=$((i + 1))
done
/usr/bin/logger -t intelxe-guard "the boot guard did not clear within 10 minutes (IntelXeFBGuard: ${g:-none})"
"""
        else:
            sources.update(dict.fromkeys(guards))
        gpu = bundle / 'GPUBundles'
        sources['NVMTLDriverLib.bundle'] = None
        system_driver = Path('/System/Library/Extensions/NVMTLDriver.bundle')
        sources['NVMTLDriver.use-library'] = b'' if live and system_driver.exists() else None
        for name in ('NVMTLDriver.bundle', 'nvmtl'):
            sources[name] = gpu / name
        for name in ('libvulkan_intel.dylib', 'intel_icd.json'):
            require((gpu / 'nvmtl' / name).is_file(), 'Missing ' + name)
        allow = 'mtl_smoke mtl_cube_read xlate_check '
        allow += ('mtl_bind mtl_props mtl_f32filter mtl_timestamps mtl_gpu_icb mtl4_e2e'
                  if cmd == 'stage2' else '!WindowServer !*')
        sources['nvmtl-allow.txt'] = ('\n'.join(allow.split()) + '\n').encode()
for name, src in sources.items():
    if isinstance(src, Path):
        require(not src.is_symlink(), 'Unsafe source link: ' + str(src))
        require(src.is_file() if name in files else src.is_dir(), 'Missing or invalid ' + str(src))
    if name == 'config.plist':
        print('Replace', config)
    elif name in guards and isinstance(src, bytes):
        print('Install', targets[name])
    else:
        print(targets[name], '<-', src if src is not None else 'remove')
NVMTL_RUNTIME_CACHES = ('spvcache', 'aircache', 'vkpcache')

def tree_fingerprint(path):
    if path is None or not path.exists():
        return None
    if path.is_file():
        digest = hashlib.sha256()
        with path.open('rb') as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b''):
                digest.update(chunk)
        return {'.': 'F:' + digest.hexdigest()}
    entries = {}
    for item in sorted(path.rglob('*')):
        rel = str(item.relative_to(path))
        if item.is_symlink():
            entries[rel] = 'L:' + os.readlink(item)
        elif item.is_dir():
            entries[rel] = 'D'
        elif item.is_file():
            digest = hashlib.sha256()
            with item.open('rb') as stream:
                for chunk in iter(lambda: stream.read(1024 * 1024), b''):
                    digest.update(chunk)
            entries[rel] = 'F:' + digest.hexdigest()
    return entries

def latest_tree_mtime_ns(path):
    if path is None or not path.exists():
        return 0
    best = path.lstat().st_mtime_ns
    if path.is_dir() and not path.is_symlink():
        for item in path.rglob('*'):
            st = item.lstat()
            if st.st_mtime_ns > best:
                best = st.st_mtime_ns
    return best

def auxkc_bundles_valid(output):
    inspected = {line.split()[0] for line in output.splitlines() if line.strip()}
    for name, bid in (('NMXAccel.kext', 'com.nullmoth.NMXAccel'),
                      ('IntelXeFB.kext', 'io.github.yusufklncc.IntelXeFB'),
                      ('NMXAGDC.kext', 'com.nullmoth.NMXAGDC')):
        if sources[name] is not None:
            if bid not in inspected:
                return False
        else:
            if bid in inspected:
                return False
    return True

def auxkc_ready():
    kc = lib / 'KernelCollections/AuxiliaryKernelExtensions.kc'
    if not kc.is_file() or kc.is_symlink():
        return False
    st = kc.stat()
    if st.st_size <= 0:
        return False
    for name, path in targets.items():
        if path.parent == lib / 'Extensions' and sources[name] is not None:
            if not path.exists() or latest_tree_mtime_ns(path) > st.st_mtime_ns:
                return False
    try:
        out = subprocess.check_output(
            ['kmutil', 'inspect', '-a', 'x86_64', '-A', str(kc), '--no-variant-extension', '-z'],
            text=True, stderr=subprocess.DEVNULL)
    except (OSError, subprocess.SubprocessError):
        return False
    return auxkc_bundles_valid(out)

kexts_differ = full and any(
    tree_fingerprint(path) != tree_fingerprint(sources[name])
    for name, path in targets.items()
    if path.parent == lib / 'Extensions')
auxkc_missing_or_stale = full and live and skip == '0' and not auxkc_ready()
extensions_changed = kexts_differ or auxkc_missing_or_stale
if extensions_changed:
    if live and skip == '0':
        print('Rebuild AuxKC atomically with kmutil create -n aux')
    else:
        print('Skip AuxKC (offline or preview)')
if full and not rollback:
    print('Set driver permissions to a+rX,go-w and ownership to root:wheel when privileged')
if not apply:
    sys.exit(0)

def copy(src, dst, on_efi):
    if on_efi:
        run(['cp', '-R', str(src), str(dst)])
        return
    same_dev = False
    try:
        same_dev = os.stat(src).st_dev == os.stat(dst.parent).st_dev
    except OSError:
        same_dev = False
    if same_dev:
        res = subprocess.run(['cp', '-cpR', str(src), str(dst)], stderr=subprocess.DEVNULL)
        if res.returncode == 0:
            return
        if os.path.lexists(dst):
            if os.path.isdir(dst) and not os.path.islink(dst):
                shutil.rmtree(dst, ignore_errors=True)
            else:
                try:
                    os.unlink(dst)
                except OSError:
                    pass
    run(['cp', '-pR', str(src), str(dst)])

def copy_excluding_caches(src, dst, on_efi):
    dst.mkdir(parents=True, exist_ok=True)
    for child in sorted(src.iterdir()):
        if child.name in NVMTL_RUNTIME_CACHES:
            continue
        copy(child, dst / child.name, on_efi)

def snapshot():
    snap.mkdir(mode=0o700)
    present = {name: path.exists() for name, path in targets.items()}
    for name, path in targets.items():
        if present[name]:
            if name == 'nvmtl' and path.is_dir():
                copy_excluding_caches(path, snap / name, False)
            else:
                copy(path, snap / name, oc in path.parents)
    metadata = dict(stage=stage, root=str(root), efi=str(efi), present=present,
                    sha256=manifest(snap))
    if live:
        metadata['kern.bootargs'] = effective
    (snap / 'snapshot.json').write_text(json.dumps(metadata))

def strip_quarantine_and_chmod(target: Path):
    def _apply_one(p: Path):
        st = os.lstat(p)
        if stat.S_ISLNK(st.st_mode):
            return
        mode = stat.S_IMODE(st.st_mode)
        new_mode = (mode | 0o444) & ~0o022
        if stat.S_ISDIR(st.st_mode) or (mode & 0o111):
            new_mode |= 0o111
        if new_mode != mode:
            os.chmod(p, new_mode)
        try:
            if 'com.apple.quarantine' in os.listxattr(p, follow_symlinks=False):
                os.removexattr(p, 'com.apple.quarantine', follow_symlinks=False)
        except (AttributeError, OSError):
            pass
    _apply_one(target)
    if target.is_dir() and not target.is_symlink():
        for dirpath, dirnames, filenames in os.walk(target):
            dp = Path(dirpath)
            for d in dirnames:
                _apply_one(dp / d)
            for f in filenames:
                _apply_one(dp / f)

# Keep originals on their own volumes until config.plist commits.
def deploy():
    temps, undo, moved_caches = [], [], []
    committed = False
    library_items = [name for name, path in targets.items() if oc not in path.parents]
    try:
        for name in library_items + ['IntelXe.kext', 'config.plist']:
            if name == 'IntelXe.kext' and extensions_changed and live:
                rebuild(temps, undo)
            dst, src = targets[name], sources[name]
            on_efi = oc in dst.parents
            if src is None and not dst.exists():
                continue
            dst.parent.mkdir(parents=True, exist_ok=True)
            temp = Path(tempfile.mkdtemp(dir=str(dst.parent)))
            temps.append(temp)
            new, old = temp / name, temp / 'old'
            if isinstance(src, bytes):
                new.write_bytes(src)
                if not on_efi:
                    new.chmod(0o755 if name == 'intelxe-guard.sh' else 0o644)
                if name in ('config.plist', 'intelxe-guard.plist'):
                    lint(new)
            elif src:
                if name == 'nvmtl' and src.is_dir() and any(os.path.lexists(src / c) for c in NVMTL_RUNTIME_CACHES):
                    copy_excluding_caches(src, new, on_efi)
                else:
                    copy(src, new, on_efi)
            if src is not None and not on_efi and not rollback:
                if os.geteuid() == 0:
                    run(['chown', '-R', 'root:wheel', str(new)])
                strip_quarantine_and_chmod(new)
            if dst.exists():
                if name == 'config.plist':
                    copy(dst, old, True)
                else:
                    os.rename(dst, old)
            undo.append((dst, old))
            if name == 'nvmtl' and src is not None and old.is_dir():
                for cache_name in NVMTL_RUNTIME_CACHES:
                    old_cache = old / cache_name
                    new_cache = new / cache_name
                    if old_cache.is_dir() and not old_cache.is_symlink() and not os.path.lexists(new_cache):
                        os.rename(old_cache, new_cache)
                        moved_caches.append((cache_name, old, new, dst))
            if src is not None:
                os.replace(new, dst)
        committed = True
    except BaseException:
        for cache_name, old_dir, new_dir, target_dst in reversed(moved_caches):
            for cur_parent in (target_dst, new_dir):
                cur_cache = cur_parent / cache_name
                if cur_cache.is_dir() and not cur_cache.is_symlink() and not os.path.lexists(old_dir / cache_name):
                    try:
                        os.rename(cur_cache, old_dir / cache_name)
                        break
                    except BaseException as error:
                        print('Cache restore failed for', cur_cache, error, file=sys.stderr)
        for dst, old in reversed(undo):
            try:
                if dst.is_dir():
                    os.rename(dst, old.parent / 'failed')
                elif dst.exists() and not old.exists():
                    dst.unlink()
                if old.exists():
                    os.replace(old, dst)
            except BaseException as error:
                print('Restore failed for', dst, error, file=sys.stderr)
        raise
    finally:
        for temp in temps:
            if not committed and os.path.lexists(temp / 'old'):
                print('Original retained at', temp / 'old', file=sys.stderr)
            else:
                shutil.rmtree(temp, ignore_errors=True)

if not rollback:
    base.mkdir(parents=True, exist_ok=True, mode=0o700)
    snapshot()
deploy()
if not rollback:
    with tempfile.NamedTemporaryFile(dir=str(base), delete=False, mode='w') as pointer:
        pointer.write(snap.name + '\n')
    os.replace(pointer.name, base / 'latest')
PY
