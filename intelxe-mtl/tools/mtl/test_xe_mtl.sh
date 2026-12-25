#!/bin/bash
set -euo pipefail
temp=$(mktemp -d "${TMPDIR:-/tmp}/xe-mtl.XXXXXX")
trap 'rm -rf "$temp"' EXIT
source_cli=$(cd "$(dirname "$0")" && pwd)/xe-mtl.sh
sed -n "/<<'GUARD'$/,/^GUARD$/p" "$(dirname "$source_cli")/../../release/install.sh" | sed '1d;$d' > "$temp/expected-guard"

# Prepare a single shared read-only fixture template once, then clone per parallel sandbox.
tpl=$temp/tpl
mkdir -p "$tpl"/tools/{mtl,report} "$tpl"/bin "$tpl"/root "$tpl"/efi/EFI/OC/Kexts "$tpl"/artifacts/{tests,kexts,GPUBundles/nvmtl}
cp "$source_cli" "$tpl/tools/mtl/"
cp "$temp/expected-guard" "$tpl/expected-guard"
mkdir "$tpl/efi/EFI/OC/Kexts/UEFIGraphicsFB.kext"

cat > "$tpl/bin/mock" <<'MOCK'
#!/bin/sh
cmd=${0##*/}
case "$cmd" in
    kmutil)
        case "$1" in
            showloaded) echo "${MODULES:-}" ;;
            create)
                while [ "$1" != -A ]; do shift; done
                echo "$2" > created_path
                echo created >> creates
                echo new > "$2" ;;
            inspect)
                [ $# -eq 7 ] && [ "$2" = -a ] && [ "$3" = x86_64 ] && [ "$4" = -A ] &&
                   { [ "$5" = "$(cat created_path 2>/dev/null || true)" ] || [ "${5##*/}" = AuxiliaryKernelExtensions.kc ]; } &&
                   [ -s "$5" ] && [ "$6" = --no-variant-extension ] && [ "$7" = -z ] || exit 1
                if [ -z "${ALLOW_CONFIG_DRIFT:-}" ]; then
                    cmp original "$config" || exit 1
                    [ ! -e efi/EFI/OC/Kexts/IntelXe.kext ] || exit 1
                fi
                echo inspected >> inspections
                [ -z "${FAIL_INSPECT:-}" ] || exit 1
                printf '\ncom.nullmoth.NMXAccel.extra com.nullmoth.NMXAccel\n'
                [ -n "${OMIT_ACCEL:-}" ] || printf 'com.nullmoth.NMXAccel\t1.0\n'
                echo 'io.github.yusufklncc.IntelXeFB 1.0'
                echo 'com.nullmoth.NMXAGDC 1.0' ;;
            *) exit 99 ;;
        esac ;;
    nvram) echo 'boot-args unrelated' ;;
    ioreg) cat registry ;;
    launchctl) touch launchctl-called; exit 1 ;;
    file)
        if [ "${2##*/}" = "${BAD_BINARY:-}" ]; then echo "${BAD_FORMAT:-}"
        else echo "Mach-O 64-bit dynamically linked shared library x86_64"; fi ;;
    codesign) [ "$1" = --verify ] && [ "$2" = --deep ] && [ "$3" = --strict ] && [ "${BAD_SIGNATURE:-}" != 1 ] && [ "${4##*/}" != "${BAD_SIGNATURE:-}" ] ;;
    csrutil|xattr) echo "$*" ;;
    sw_vers) echo 26.0 ;;
    uname) echo x86_64 ;;
    id) echo "${MOCK_UID:-501}" ;;
    sysctl)
        if [ "$*" = '-n kern.bootargs' ]; then echo "${ARGS:-}"
        elif [ "$1" = debug.intelxe.sensors ]; then echo "sensors: ${SENSORS:-42 C}"
        elif [ "$1" = debug.intelxe.state ]; then printf 'other state\nmedia GT1\nHuC ready\nVCS active\n'
        elif [ "$1" = debug.nmxaccel_heads ] && [ -n "${DENIED:-}" ]; then
            echo 'Operation not permitted' >&2; exit 1
        else echo "$*"; fi ;;
    mtl_smoke|mtl_cube_read) echo "$cmd" >> runs ;;
    *) exit 1 ;;
esac
MOCK
chmod +x "$tpl/bin/mock"
for name in launchctl kmutil sysctl; do ln -s mock "$tpl/bin/$name"; done
if command -v cc >/dev/null 2>&1 && cc -O0 -x c - -o "$tpl/bin/fastmock" <<'CMOCK' 2>/dev/null
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *bname(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }
int main(int argc, char **argv) {
    const char *cmd = bname(argv[0]);
    if (!strcmp(cmd, "file")) {
        const char *bad = getenv("BAD_BINARY");
        if (bad && *bad && argc >= 3 && !strcmp(bname(argv[2]), bad)) {
            const char *fmt = getenv("BAD_FORMAT");
            puts(fmt ? fmt : "");
        } else {
            puts("Mach-O 64-bit dynamically linked shared library x86_64");
        }
        return 0;
    }
    if (!strcmp(cmd, "codesign")) {
        const char *bs = getenv("BAD_SIGNATURE");
        if (argc < 5 || strcmp(argv[1], "--verify") || strcmp(argv[2], "--deep") || strcmp(argv[3], "--strict")) return 1;
        if (bs && (!strcmp(bs, "1") || !strcmp(bname(argv[4]), bs))) return 1;
        return 0;
    }
    if (!strcmp(cmd, "sw_vers")) { puts("26.0"); return 0; }
    if (!strcmp(cmd, "uname")) { puts("x86_64"); return 0; }
    if (!strcmp(cmd, "id")) { const char *u = getenv("MOCK_UID"); puts((u && *u) ? u : "501"); return 0; }
    if (!strcmp(cmd, "nvram")) { puts("boot-args unrelated"); return 0; }
    if (!strcmp(cmd, "csrutil") || !strcmp(cmd, "xattr")) {
        for (int i = 1; i < argc; i++) printf("%s%s", i > 1 ? " " : "", argv[i]);
        putchar('\n');
        return 0;
    }
    if (!strcmp(cmd, "ioreg")) {
        FILE *f = fopen("registry", "rb");
        if (!f) return 1;
        char buf[4096]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) fwrite(buf, 1, n, stdout);
        fclose(f);
        return 0;
    }
    if (!strcmp(cmd, "mtl_smoke") || !strcmp(cmd, "mtl_cube_read")) {
        FILE *f = fopen("runs", "a");
        if (!f) return 1;
        fprintf(f, "%s\n", cmd);
        fclose(f);
        return 0;
    }
    return 1;
}
CMOCK
then
    for name in nvram ioreg file codesign csrutil id sw_vers uname xattr; do ln -s fastmock "$tpl/bin/$name"; done
    for name in mtl_smoke mtl_cube_read; do cp "$tpl/bin/fastmock" "$tpl/artifacts/tests/$name"; done
else
    for name in nvram ioreg file codesign csrutil id sw_vers uname xattr; do ln -s mock "$tpl/bin/$name"; done
    for name in mtl_smoke mtl_cube_read; do cp "$tpl/bin/mock" "$tpl/artifacts/tests/$name"; done
fi
echo 'touch "$3/collected"' > "$tpl/tools/report/collect-macos.sh"
for name in IntelXe IntelXeFB NMXAccel NMXAGDC NVMTLDriver; do
    path=$tpl/artifacts/kexts/$name.kext
    if [[ $name == NVMTLDriver ]]; then path=$tpl/artifacts/GPUBundles/$name.bundle; fi
    mkdir -p "$path/Contents/MacOS"
    echo '<plist version="1.0"><dict/></plist>' > "$path/Contents/Info.plist"
    echo "$name" > "$path/Contents/MacOS/$name"
done
video=(libintelxeav1dec.dylib libintelxevenc.dylib libavcodec.63.dylib libavutil.61.dylib)
for name in "${video[@]}"; do echo "$name" > "$tpl/artifacts/GPUBundles/nvmtl/$name"; done
echo anv > "$tpl/artifacts/GPUBundles/nvmtl/libvulkan_intel.dylib"
echo '{}' > "$tpl/artifacts/GPUBundles/nvmtl/intel_icd.json"
(cd "$tpl/artifacts" && find kexts GPUBundles -type f -exec shasum -a 256 {} + > SHA256SUMS.txt)

# Pre-generate initial config.plist, registry fixtures, and fixture.py in one Python invocation.
python3 - "$tpl" <<'PY'
import plistlib, sys
from pathlib import Path

tpl = Path(sys.argv[1])
guid = '7C436110-AB2A-4BBB-A880-FE41995C9F82'
base = 'keepsyms=1 amfi_get_out_of_my_way=0x1 itlwm_test=1'
args = (base + ' -b580off -b580nofb -b580fboff -b580noaccel -b580nometal '
        '-intelxe_noaccel -intelxe_nometal -intelxefb_off -intelxe_nofb '
        '-intelxe_allow_mtl xeprobe=7 -intelxefb_allow_mtl -intelxe_off')
cfg = tpl / 'efi/EFI/OC/config.plist'
data = plistlib.dumps(dict(
    Kernel=dict(Add=[dict(BundlePath='UEFIGraphicsFB.kext', Enabled=True)]),
    NVRAM=dict(Add={guid: {'boot-args': args}}, Delete={guid: ['other']}),
), fmt=plistlib.FMT_BINARY)
cfg.write_bytes(data)
(tpl / 'original').write_bytes(data)

for mode in ('matched', 'wrong', 'zero', 'accel'):
    gpu = {'vendor-id': bytes.fromhex('86800000'), 'device-id': bytes.fromhex('557d0000')}
    ready = dict(IntelXeReady=True, IORegistryEntryChildren=[dict(IOObjectClass='IntelXeFramebuffer')])
    if mode != 'wrong':
        gpu.update(ready)
    if mode == 'matched':
        gpu['gpu-core-count'] = 8
    elif mode == 'accel':
        gpu['IORegistryEntryChildren'].append({'IOClass': 'NMXAccel', 'gpu-core-count': 8})
    else:
        gpu['gpu-core-count'] = 0
    ready['gpu-core-count'] = 8
    (tpl / f'registry.{mode}').write_bytes(plistlib.dumps([gpu, ready]))
(tpl / 'registry').write_bytes((tpl / 'registry.matched').read_bytes())
PY

cat > "$tpl/fixture.py" <<'PY'
import os, plistlib, stat, sys
guid='7C436110-AB2A-4BBB-A880-FE41995C9F82'
stage=sys.argv[1]
path='efi/EFI/OC/config.plist'
base='keepsyms=1 amfi_get_out_of_my_way=0x1 itlwm_test=1'
with open(path,'rb') as f: p=plistlib.load(f)
fb,xe=p['Kernel']['Add']
assert fb==dict(BundlePath='UEFIGraphicsFB.kext', Enabled=stage!='stage3')
assert xe==dict(BundlePath='IntelXe.kext',Enabled=True,ExecutablePath='Contents/MacOS/IntelXe',
    PlistPath='Contents/Info.plist',Arch='x86_64',Comment='IntelXe MTL',MinKernel='',MaxKernel='')
flags=dict(stage1='-intelxe_off xeprobe=0x7d55',stage2='-intelxe_allow_mtl -intelxe_nofb',
           stage3='-intelxe_allow_mtl -intelxefb_allow_mtl')
assert p['NVRAM']['Add'][guid]['boot-args']==base+' '+flags[stage]
assert p['NVRAM']['Delete'][guid]==['other','boot-args']
if len(sys.argv) == 4:
    plist, script = sys.argv[2], sys.argv[3]
    assert stat.S_IMODE(os.stat(script).st_mode) == 0o755
    assert stat.S_IMODE(os.stat(plist).st_mode) == 0o644
    with open(plist, 'rb') as f:
        assert plistlib.load(f) == dict(Label='io.github.yusufklncc.intelxe.guard', RunAtLoad=True,
            ProgramArguments=['/bin/sh', '/Library/Application Support/intelxe-mtl/intelxe-guard.sh'])
PY

cat > "$tpl/helpers.sh" <<'HELPERS'
cli=$PWD/tools/mtl/xe-mtl.sh
export XE_MTL_BUNDLE_DIR=$PWD/artifacts PATH="$PWD/bin:$PATH"
oc=efi/EFI/OC
config=$oc/config.plist
ext=root/Library/Extensions
gpu=root/Library/GPUBundles
guard_plist=root/Library/LaunchDaemons/io.github.yusufklncc.intelxe.guard.plist
guard_sh='root/Library/Application Support/intelxe-mtl/intelxe-guard.sh'
store='root/Library/Application Support/intelxe-mtl-backups'
video=(libintelxeav1dec.dylib libintelxevenc.dylib libavcodec.63.dylib libavutil.61.dylib)
export config MOCK_UID=501 MODULES=org.IntelXe ARGS='-intelxe_off xeprobe=0x7d55'
run_cli() { "$cli" "$@" --root root --efi-dir efi --skip-auxkc; }
reject() { if "$@" >error.log 2>&1; then echo "Unexpected success $*"; exit 1; fi; }
registry() { cp "registry.$1" registry; }
preview() {
    cp -cR root before-root 2>/dev/null || cp -R root before-root
    cp -cR efi before-efi 2>/dev/null || cp -R efi before-efi
    run_cli "$@" > plan
    grep 'Dry run' plan
    diff -r before-root root
    diff -r before-efi efi
    rm -rf before-root before-efi
}
check_stage() {
    plutil -lint "$config" >/dev/null
    diff -r artifacts/kexts/IntelXe.kext "$oc/Kexts/IntelXe.kext"
    if [[ $1 != stage1 ]]; then
        diff -r artifacts/kexts/NMXAccel.kext "$ext/NMXAccel.kext"
        for name in NVMTLDriver.bundle nvmtl; do diff -r "artifacts/GPUBundles/$name" "$gpu/$name"; done
        for name in IntelXeFB NMXAGDC; do
            if [[ $1 == stage2 ]]; then [[ ! -e $ext/$name.kext ]]
            else diff -r "artifacts/kexts/$name.kext" "$ext/$name.kext"; fi
        done
        if [[ $1 == stage2 ]]; then
            python3 fixture.py "$1"
            [[ ! -e $guard_plist && ! -e $guard_sh ]]
            printf '%s\n' mtl_smoke mtl_cube_read xlate_check mtl_bind mtl_props mtl_f32filter mtl_timestamps mtl_gpu_icb mtl4_e2e > expected
        else
            plutil -lint "$guard_plist" >/dev/null
            cmp expected-guard "$guard_sh"
            [[ -x $guard_sh ]]
            python3 fixture.py "$1" "$guard_plist" "$guard_sh"
            printf '%s\n' mtl_smoke mtl_cube_read xlate_check '!WindowServer' '!*' > expected
        fi
        cmp expected "$gpu/nvmtl-allow.txt"
    else
        python3 fixture.py "$1"
    fi
}
rebind_snapshots() {
    local old_base=$1 new_base=$PWD p
    old_base=$(cd "$old_base" && pwd -P)
    new_base=$(pwd -P)
    while IFS= read -r p; do
        sed -i '' "s|$old_base|$new_base|g" "$p"
    done < <(find efi root -name snapshot.json -type f 2>/dev/null)
}
write_live_sitecustomize() {
    cat > sitecustomize.py <<'PY'
import os
from pathlib import Path
samefile, replace, exists = os.path.samefile, os.replace, Path.exists
if os.getenv('LIVE'):
    os.path.samefile = lambda a,b: True if b == '/Library' else samefile(a,b)
    Path.exists = lambda p: str(p)=='/System/Library/Extensions/NVMTLDriver.bundle' or exists(p)
def inject(src,dst):
    if os.getenv('UNDO_FAILURE'):
        if Path(dst).name=='config.plist' or (Path(src).name=='old' and Path(dst).name=='NMXAccel.kext'):
            raise OSError('injected failure')
    if os.getenv('FAIL_CONFIG') and Path(dst).name=='config.plist':
        raise OSError('injected config failure')
    replace(src,dst)
os.replace = inject
PY
}
HELPERS

GROUP_PIDS=()
GROUP_NAMES=()
GROUP_LOGS=()

spawn_from() {
    local base=$1 name=$2 fn=$3 rebind=${4:-0} box=$temp/box-$2 log=$temp/log-$2
    (
        set -euo pipefail
        cp -cR "$base" "$box" 2>/dev/null || cp -R "$base" "$box"
        cd "$box"
        source ./helpers.sh
        if [[ $rebind == 1 ]]; then rebind_snapshots "$base"; fi
        "$fn"
    ) >"$log" 2>&1 &
    GROUP_PIDS+=($!)
    GROUP_NAMES+=("$name")
    GROUP_LOGS+=("$log")
}

spawn_group() {
    spawn_from "$tpl" "$1" "$2" 0
}

# --- Phase 1 groups (all start immediately at t=0) ---

group_status_report() {
    (
        mkdir status-bin
        export PATH="$PWD/status-bin:$PATH" XE_MTL_BUNDLE_DIR="$PWD/missing"
        printf '%s\n' '#!/bin/bash' 'echo com.example.IntelXeFB "(1)" 11111111-1111-1111-1111-111111111111' > status-bin/kmutil
        printf '%s\n' '#!/bin/bash' 'echo UUID: 22222222-2222-2222-2222-222222222222 "(x86_64)"' > status-bin/dwarfdump
        printf '%s\n' '#!/bin/bash' 'echo "\"IntelXeFBTile4Scanout\" = No"' > status-bin/ioreg
        printf '%s\n' '#!/bin/bash' '[[ $1 != *=* && $1 != debug.nmxaccel_present_window ]] || exit 1' 'echo "$1: fixture"' > status-bin/sysctl
        chmod +x status-bin/*
        bash "$cli" status --root root > status.txt
        grep -q '^IntelXeFB .*WARNING DRIFT' status.txt
        grep -q '^IntelXe loaded=unavailable .*UNKNOWN' status.txt
        grep -q 'IntelXeFBTile4Scanout.*No' status.txt
        grep -q 'debug.nmxaccel_present_window unavailable' status.txt
        grep -q 'debug.intelxe.surfvram_stats: fixture' status.txt
        grep -q 'debug.nmxaccel_vbl_nophase: fixture' status.txt
        printf '%s\n' '#!/bin/bash' '[[ $1 != -n ]] || exit 1' > status-bin/sysctl
        bash "$cli" status --root root > old.txt
        grep -q 'FrameTrace unavailable' old.txt
        printf '%s\n' '#!/bin/bash' '[[ $1 == -n && $2 == debug.intelxefb_frame_trace_summary ]] || exit 1' 'echo "r_scan_permille=1000 r_flip_permille=0"' > status-bin/sysctl
        bash "$cli" status --root root > trace.txt
        grep -q 'R_scan / R_flip .*r_scan_permille=1000 r_flip_permille=0' trace.txt
    )
    run_cli report --out reports
    for name in boot sip loaded gfx debug; do test -s reports/*/"$name.txt"; done
    test -f reports/*/collected
}

group_bundle_dylibs() {
    run_cli check > checks
    local pids=()
    for name in "${video[@]}" libvulkan_intel.dylib; do
        (
            set -euo pipefail
            sub="$PWD/sub-$name"
            mkdir -p "$sub"
            BAD_BINARY=$name BAD_FORMAT="Mach-O arm64" "$cli" check --root root --efi-dir efi --skip-auxkc >"$sub/e1" 2>&1 && exit 1 || true
            grep -F "Expected x86_64 Mach-O:" "$sub/e1"
            BAD_BINARY=$name BAD_FORMAT="ASCII x86_64" "$cli" stage2 --apply --root root --efi-dir efi --skip-auxkc >"$sub/e2" 2>&1 && exit 1 || true
            BAD_SIGNATURE=$name "$cli" stage3 --apply --root root --efi-dir efi --skip-auxkc >"$sub/e3" 2>&1 && exit 1 || true
        ) &
        pids+=($!)
    done
    for p in "${pids[@]}"; do wait "$p"; done
}

group_bundle_misc() {
    (
        mkdir -p mono/intelxe-mtl/tools/mtl mono/.devtools/ci-bundle
        cp "$cli" mono/intelxe-mtl/tools/mtl/xe-mtl.sh
        cp -R artifacts mono/.devtools/ci-bundle/run-999
        unset XE_MTL_BUNDLE_DIR
        mono/intelxe-mtl/tools/mtl/xe-mtl.sh check --root root > ci-bundle-check.txt
        grep -q 'Mach-O' ci-bundle-check.txt
    )
    echo bad >> artifacts/GPUBundles/nvmtl/intel_icd.json
    reject run_cli check
    reject run_cli stage2 --apply
    echo '{}' > artifacts/GPUBundles/nvmtl/intel_icd.json
    reject "$cli" stage1 --apply --root root
    BAD_SIGNATURE=1 reject run_cli stage3 --apply
    [[ ! -e efi/intelxe-mtl-backups && ! -e root/Library ]]
}

group_oc_vault() {
    echo bad > "$config"
    reject run_cli stage1 --apply
    [[ ! -e efi/intelxe-mtl-backups && ! -e root/Library ]]
    cp original "$config"
    for vault in vault.plist vault.sig; do
        touch "$oc/$vault"
        reject run_cli stage1 --apply
        grep Vault error.log
        rm "$oc/$vault"
    done
    python3 - "$config" <<'PY'
import plistlib,sys
p=plistlib.load(open(sys.argv[1],'rb'))
p['Misc']=dict(Security=dict(Vault='Secure'))
plistlib.dump(p,open(sys.argv[1],'wb'))
PY
    reject run_cli stage2 --apply
    grep Vault error.log
}

group_oc_kexts() {
    mv "$oc/Kexts" real-kexts
    ln -s "$PWD/real-kexts" "$oc/Kexts"
    reject run_cli stage1 --apply
    rm "$oc/Kexts"
    mv real-kexts "$oc/Kexts"
    rmdir "$oc/Kexts/UEFIGraphicsFB.kext"
    for stage in stage1 stage2; do reject run_cli "$stage" --apply; done
}

group_oc_plist_flock() {
    python3 - "$config" <<'PY'
import plistlib,sys
p=plistlib.load(open(sys.argv[1],'rb'))
p['Kernel']['Add']=[]
plistlib.dump(p,open(sys.argv[1],'wb'))
PY
    for stage in stage1 stage2; do reject run_cli "$stage" --apply; done
    cp original "$config"
    python3 - "$cli" <<'PY'
import fcntl, subprocess, sys
with open('efi/.xe-mtl.lock','a') as lock:
    fcntl.flock(lock,fcntl.LOCK_EX)
    result = subprocess.run([sys.argv[1],'stage1','--root','root','--efi-dir','efi','--apply'],
                            capture_output=True)
    assert result.returncode and b'BlockingIOError' in result.stderr
PY
}

group_previews() {
    preview stage1
    preview stage2
    preview stage3
}

group_live_guards_a() {
    mkdir -p "$ext/IntelXeFB.kext" "$ext/NMXAGDC.kext" "$gpu/nvmtl"
    write_live_sitecustomize
    export PYTHONPATH="$PWD" LIVE=1
    reject run_cli stage1 --apply
    grep 'Cannot skip' error.log
    live_cli() { "$cli" "${1:-stage3}" --root root --efi-dir efi --apply; }
    reject live_cli
    grep sudo error.log
    MOCK_UID=0
    echo '<plist version="1.0"><array/></plist>' > registry
    reject live_cli
    grep 'PCI 8086:7D55 missing' error.log
}

group_live_fail_inspect() {
    mkdir -p "$ext/IntelXeFB.kext" "$ext/NMXAGDC.kext" "$gpu/nvmtl"
    write_live_sitecustomize
    export PYTHONPATH="$PWD" LIVE=1 MOCK_UID=0
    ARGS='firmware=1 keepsyms=0 -b580off xeprobe=7'
    FAIL_INSPECT=1 reject "$cli" stage3 --root root --efi-dir efi --apply
    grep inspected inspections
}

group_live_omit_accel() {
    mkdir -p "$ext/IntelXeFB.kext" "$ext/NMXAGDC.kext" "$gpu/nvmtl"
    write_live_sitecustomize
    export PYTHONPATH="$PWD" LIVE=1 MOCK_UID=0
    ARGS='firmware=1 keepsyms=0 -b580off xeprobe=7'
    OMIT_ACCEL=1 reject "$cli" stage3 --root root --efi-dir efi --apply
    grep -F 'Missing AuxKC bundle: com.nullmoth.NMXAccel' error.log
}

group_live_guards_b2() {
    mkdir -p "$ext/IntelXeFB.kext" "$ext/NMXAGDC.kext" "$gpu/nvmtl"
    mkdir "$gpu/NVMTLDriverLib.bundle"
    echo marker > "$gpu/NVMTLDriver.use-library"
    echo previous > "$gpu/nvmtl/old"
    echo custom > "$gpu/nvmtl-allow.txt"
    cp -cR root/Library baseline 2>/dev/null || cp -R root/Library baseline
    write_live_sitecustomize
    export PYTHONPATH="$PWD" LIVE=1 MOCK_UID=0
    ARGS='firmware=1 keepsyms=0 -b580off xeprobe=7'
    live_cli() { "$cli" "${1:-stage3}" --root root --efi-dir efi --apply; }
    reject live_cli stage2
    grep -F 'Unexpected AuxKC bundle: io.github.yusufklncc.IntelXeFB' error.log
    test ! -e root/Library/KernelCollections/AuxiliaryKernelExtensions.kc
    cmp original "$config"
    diff -r baseline/Extensions "$ext"
}

group_live_success_undo() {
    mkdir -p "$ext/IntelXeFB.kext" "$ext/NMXAGDC.kext" "$gpu/nvmtl"
    mkdir "$gpu/NVMTLDriverLib.bundle"
    echo marker > "$gpu/NVMTLDriver.use-library"
    echo previous > "$gpu/nvmtl/old"
    echo custom > "$gpu/nvmtl-allow.txt"
    write_live_sitecustomize
    export PYTHONPATH="$PWD" LIVE=1 MOCK_UID=0
    ARGS='firmware=1 keepsyms=0 -b580off xeprobe=7'
    "$cli" stage3 --root root --efi-dir efi --apply > log
    test -f "$gpu/NVMTLDriver.use-library"
    test -s root/Library/KernelCollections/AuxiliaryKernelExtensions.kc
    python3 - "$store/$(cat "$store/latest")" <<'PY'
import json, os, plistlib, sys
args=next(iter(plistlib.load(open(os.environ['config'],'rb'))['NVRAM']['Add'].values()))['boot-args']
assert 'firmware=1' in args and 'keepsyms=0' not in args and 'xeprobe' not in args
assert json.load(open(sys.argv[1]+'/snapshot.json'))['kern.bootargs']==os.environ['ARGS']
PY
    unset LIVE
    echo original > "$ext/NMXAccel.kext/sentinel"
    UNDO_FAILURE=1 reject run_cli stage2 --apply
    grep 'Original retained at' error.log
    test -f "$ext"/*/old/sentinel
    test -d "$ext/IntelXeFB.kext"
    test -d "$ext/NMXAGDC.kext"
    [[ ! -e launchctl-called ]]
}

group_shader_caches_deploy() {
    write_live_sitecustomize
    mkdir -p "$gpu/nvmtl/spvcache" "$gpu/nvmtl/aircache" "$gpu/nvmtl/vkpcache"
    echo 'spv-blob' > "$gpu/nvmtl/spvcache/s1.spv"
    echo 'air-blob' > "$gpu/nvmtl/aircache/a1.air"
    echo 'vkp-blob' > "$gpu/nvmtl/vkpcache/v1.bin"

    run_cli stage3 --apply > log1
    [[ $(cat "$gpu/nvmtl/spvcache/s1.spv") == 'spv-blob' ]]
    [[ $(cat "$gpu/nvmtl/aircache/a1.air") == 'air-blob' ]]
    [[ $(cat "$gpu/nvmtl/vkpcache/v1.bin") == 'vkp-blob' ]]
    snap1=$store/$(cat "$store/latest")
    [[ ! -e "$snap1/nvmtl/spvcache" && ! -e "$snap1/nvmtl/aircache" && ! -e "$snap1/nvmtl/vkpcache" ]]

    # Simulated failure during config.plist commit must leave caches intact.
    PYTHONPATH="$PWD" FAIL_CONFIG=1 reject run_cli stage2 --apply
    [[ $(cat "$gpu/nvmtl/spvcache/s1.spv") == 'spv-blob' ]]
    [[ $(cat "$gpu/nvmtl/aircache/a1.air") == 'air-blob' ]]
    [[ $(cat "$gpu/nvmtl/vkpcache/v1.bin") == 'vkp-blob' ]]
}

# Build staged stage1->baseline->stage2->stage3 state in background immediately alongside Phase-1 groups.
s3tpl=$temp/s3tpl
(
    set -euo pipefail
    cp -cR "$tpl" "$s3tpl" 2>/dev/null || cp -R "$tpl" "$s3tpl"
    cd "$s3tpl"
    source ./helpers.sh
    # Fail if any EFI copy asks msdosfs to preserve permissions; Library copies must preserve permissions (-pR or -cpR).
    cat > bin/cp <<'MOCK'
#!/bin/sh
case "$2:$3" in
    */efi/*) [ "$1" = -R ] || exit 91 ;;
    */Library/*) [ "$1" = -pR ] || [ "$1" = -cpR ] || exit 92 ;;
esac
exec /bin/cp "$@"
MOCK
    chmod +x bin/cp

    run_cli stage1 --apply > log
    echo "efi/intelxe-mtl-backups/$(cat efi/intelxe-mtl-backups/latest)" > first.ref
    [[ ! -e root/Library && -f efi/.xe-mtl.lock ]]
    mkdir -p "$ext/IntelXeFB.kext" "$ext/NMXAGDC.kext" "$gpu/nvmtl"
    mkdir "$gpu/NVMTLDriverLib.bundle"
    echo marker > "$gpu/NVMTLDriver.use-library"
    echo previous > "$gpu/nvmtl/old"
    echo custom > "$gpu/nvmtl-allow.txt"
    cp -cR root/Library baseline 2>/dev/null || cp -R root/Library baseline
    echo custom > "$oc/Kexts/IntelXe.kext/old"

    run_cli stage2 --apply > log
    [[ ! -e $gpu/NVMTLDriverLib.bundle && ! -e $gpu/NVMTLDriver.use-library ]]
    [[ ! -x $ext/NMXAccel.kext/Contents/Info.plist ]]
    echo "$store/$(cat "$store/latest")" > second.ref
    cp "$config" second.plist

    run_cli stage3 --apply > log
    echo "$store/$(cat "$store/latest")" > third.ref
    cp "$config" third.plist
    rm bin/cp
) >"$temp/log-s3setup" 2>&1 &
s3setup_pid=$!

# Launch all independent Phase-1 groups immediately alongside s3setup.
group_verify_pos_and_s12() {
    mkdir -p "$gpu/nvmtl" "$(dirname "$guard_plist")"
    cp artifacts/GPUBundles/nvmtl/*.dylib "$gpu/nvmtl/"
    touch "$guard_plist"
    ARGS=wrong reject run_cli verify stage1
    run_cli verify stage1 > verify1.log 2>verify1.err
    MODULES='org.IntelXe org.NMXAccel'
    ARGS='-intelxe_allow_mtl -intelxe_nofb'
    MODULES="$MODULES org.IntelXeFB" reject run_cli verify stage2
    registry wrong
    reject run_cli verify stage2
    registry matched
    run_cli verify stage2 > verify2.log 2>verify2.err
    MODULES="$MODULES org.IntelXeFB org.NMXAGDC"
    ARGS='-intelxe_allow_mtl -intelxefb_allow_mtl'
    export DENIED=1
    run_cli verify stage3 > verify3.log 2>verify3.err
    grep Warning verify3.err
    for line in "gpu-core-count: 8" "sensors: 42 C" "media GT1" "HuC ready" "VCS active" "${video[@]}"; do
        grep -Fx "$line" verify3.log
    done
    printf '%s\n' mtl_smoke mtl_cube_read mtl_smoke > expected
    cmp expected runs
}

group_verify_s3_neg() {
    mkdir -p "$gpu/nvmtl" "$(dirname "$guard_plist")"
    cp artifacts/GPUBundles/nvmtl/*.dylib "$gpu/nvmtl/"
    touch "$guard_plist"
    MODULES='org.IntelXe org.NMXAccel org.IntelXeFB org.NMXAGDC'
    ARGS='-intelxe_allow_mtl -intelxe_nofb'
    reject run_cli verify stage3
    ARGS='-intelxe_allow_mtl -intelxefb_allow_mtl'
    registry zero
    reject run_cli verify stage3
    grep gpu-core-count error.log
    registry accel
    SENSORS=unavailable reject run_cli verify stage3
    grep unavailable error.log
    mv "$guard_plist" hidden
    reject run_cli verify stage3
    grep 'Missing intelxe-guard' error.log
    mv hidden "$guard_plist"
    export DENIED=1
    MOCK_UID=0 reject run_cli verify stage3
}

spawn_group status_report group_status_report
spawn_group bundle_dylibs group_bundle_dylibs
spawn_group bundle_misc group_bundle_misc
spawn_group oc_vault group_oc_vault
spawn_group oc_kexts group_oc_kexts
spawn_group oc_plist_flock group_oc_plist_flock
spawn_group previews group_previews
spawn_group verify_pos_s12 group_verify_pos_and_s12
spawn_group verify_s3_neg group_verify_s3_neg
spawn_group live_guards_a group_live_guards_a
spawn_group live_fail_inspect group_live_fail_inspect
spawn_group live_omit_accel group_live_omit_accel
spawn_group live_guards_b2 group_live_guards_b2
spawn_group live_success_undo group_live_success_undo
spawn_group shader_caches_deploy group_shader_caches_deploy

if ! wait "$s3setup_pid"; then
    echo "=== FAILED group: s3setup ===" >&2
    cat "$temp/log-s3setup" >&2
    exit 1
fi

# --- Phase 2 groups cloned from s3tpl (all run in parallel) ---

group_inc_auxkc_repeat() {
    write_live_sitecustomize
    export PYTHONPATH="$PWD" LIVE=1 MOCK_UID=0 ALLOW_CONFIG_DRIFT=1
    ARGS='-intelxe_allow_mtl -intelxefb_allow_mtl'
    # First live deploy after offline --skip-auxkc has no AuxKC yet -> MUST build AuxKC once.
    "$cli" stage3 --root root --efi-dir efi --apply > log0
    [[ $(wc -l < creates) -eq 1 ]]
    grep -q 'Rebuild AuxKC' log0
    rm -f creates
    # Repeat identical stage3 deploy with verified AuxKC present -> must NOT run kmutil create.
    "$cli" stage3 --root root --efi-dir efi --apply > log1
    [[ ! -e creates ]]
    ! grep -q 'Rebuild AuxKC' log1
    # If existing AuxKC fails bundle inspection (e.g. missing NMXAccel), MUST rebuild AuxKC.
    OMIT_ACCEL=1 reject "$cli" stage3 --root root --efi-dir efi --apply
}

group_inc_auxkc_bundle_only() {
    write_live_sitecustomize
    export PYTHONPATH="$PWD" LIVE=1 MOCK_UID=0 ALLOW_CONFIG_DRIFT=1
    ARGS='-intelxe_allow_mtl -intelxefb_allow_mtl'
    mkdir -p root/Library/KernelCollections
    sleep 0.02
    echo 'current-auxkc' > root/Library/KernelCollections/AuxiliaryKernelExtensions.kc
    # Update only NVMTLDriver.bundle: kexts unchanged & AuxKC verified -> must NOT run kmutil create.
    echo 'NVMTLDriver-v2' > artifacts/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver
    (cd artifacts && find kexts GPUBundles -type f -exec shasum -a 256 {} + > SHA256SUMS.txt)
    "$cli" stage3 --root root --efi-dir efi --apply > log2
    [[ $(cat "$gpu/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver") == 'NVMTLDriver-v2' ]]
    [[ ! -e creates ]]
}

group_inc_auxkc_kext_change() {
    write_live_sitecustomize
    export PYTHONPATH="$PWD" LIVE=1 MOCK_UID=0 ALLOW_CONFIG_DRIFT=1
    ARGS='-intelxe_allow_mtl -intelxefb_allow_mtl'
    mkdir -p root/Library/KernelCollections
    sleep 0.02
    echo 'current-auxkc' > root/Library/KernelCollections/AuxiliaryKernelExtensions.kc
    # Modify IntelXeFB.kext bytes: kext hash changed -> MUST trigger kmutil create once.
    echo 'IntelXeFB-v2' > artifacts/kexts/IntelXeFB.kext/Contents/MacOS/IntelXeFB
    (cd artifacts && find kexts GPUBundles -type f -exec shasum -a 256 {} + > SHA256SUMS.txt)
    "$cli" stage3 --root root --efi-dir efi --apply > log1
    [[ $(cat "$ext/IntelXeFB.kext/Contents/MacOS/IntelXeFB") == 'IntelXeFB-v2' ]]
    [[ $(wc -l < creates) -eq 1 ]]
}

group_shader_caches_rb() {
    mkdir -p "$gpu/nvmtl/spvcache" "$gpu/nvmtl/aircache" "$gpu/nvmtl/vkpcache"
    echo 'spv-blob' > "$gpu/nvmtl/spvcache/s1.spv"
    echo 'air-blob' > "$gpu/nvmtl/aircache/a1.air"
    echo 'vkp-blob' > "$gpu/nvmtl/vkpcache/v1.bin"

    run_cli stage2 --apply > log1
    [[ $(cat "$gpu/nvmtl/spvcache/s1.spv") == 'spv-blob' ]]
    [[ $(cat "$gpu/nvmtl/aircache/a1.air") == 'air-blob' ]]
    [[ $(cat "$gpu/nvmtl/vkpcache/v1.bin") == 'vkp-blob' ]]
    snap2=$store/$(cat "$store/latest")
    [[ ! -e "$snap2/nvmtl/spvcache" && ! -e "$snap2/nvmtl/aircache" && ! -e "$snap2/nvmtl/vkpcache" ]]

    run_cli rollback --apply > log2
    [[ $(cat "$gpu/nvmtl/spvcache/s1.spv") == 'spv-blob' ]]
    [[ $(cat "$gpu/nvmtl/aircache/a1.air") == 'air-blob' ]]
    [[ $(cat "$gpu/nvmtl/vkpcache/v1.bin") == 'vkp-blob' ]]
}

group_rb_vault_restore() {
    run_cli stage1 --apply > log
    check_stage stage1
    touch "$oc/vault.sig"
    reject run_cli rollback --apply
    grep Vault error.log
    rm "$oc/vault.sig"
    run_cli rollback --apply > log
    check_stage stage3
}

group_rb_corrupt() {
    third=$(cat third.ref)
    echo corrupt >> "$third/nvmtl-allow.txt"
    reject run_cli rollback --backup "$third" --apply
    grep 'checksum mismatch' error.log
    sed '$d' "$third/nvmtl-allow.txt" > clean
    mv clean "$third/nvmtl-allow.txt"
    check_stage stage3
}

group_rb_copy_fail() {
    third=$(cat third.ref)
    cp -cR root/Library/Extensions saved-ext 2>/dev/null || cp -R root/Library/Extensions saved-ext
    cp -cR root/Library/GPUBundles saved-gpu 2>/dev/null || cp -R root/Library/GPUBundles saved-gpu
    cp -cR "$oc" saved-oc 2>/dev/null || cp -R "$oc" saved-oc
    cat > bin/cp <<'MOCK'
#!/bin/bash
case $2 in */artifacts/GPUBundles/nvmtl) echo "simulated copy failure" >&2; exit 1 ;; esac
exec /bin/cp "$@"
MOCK
    chmod +x bin/cp
    reject run_cli stage2 --apply
    [[ $store/$(cat "$store/latest") == "$third" ]]
    rm bin/cp
    grep 'simulated copy failure' error.log
    diff -r saved-ext "$ext"
    diff -r saved-gpu "$gpu"
    diff -r saved-oc "$oc"
    check_stage stage3
}

group_rb_guards_to_s2() {
    third=$(cat third.ref)
    preview rollback --backup "$third"
    run_cli rollback --backup "$third" --apply > log
    check_stage stage2
    cmp second.plist "$config"
}

group_rb_guards_to_s3() {
    run_cli stage2 --apply > log
    check_stage stage2
    "$cli" rollback --apply --root root --skip-auxkc > log
    check_stage stage3
    cmp third.plist "$config"
}

group_rb_legacy_first() {
    first=$(cat first.ref)
    second=$(cat second.ref)
    python3 - "$second/snapshot.json" <<'PY'
import json, sys
from pathlib import Path
path = Path(sys.argv[1])
meta = json.loads(path.read_text())
for key in ('intelxe-guard.sh', 'intelxe-guard.plist'):
    assert meta['present'].pop(key) is False
Path('legacy.json').write_text(json.dumps(meta))
del meta['present']['nvmtl']
path.write_text(json.dumps(meta))
PY
    reject run_cli rollback --backup "$second" --apply
    grep 'Incomplete snapshot metadata' error.log
    mv legacy.json "$second/snapshot.json"
    echo independent-plist > independent.plist
    echo independent-script > independent.sh
    cp independent.plist "$guard_plist"
    cp independent.sh "$guard_sh"
    run_cli rollback --backup "$second" --apply > log
    cmp independent.plist "$guard_plist"
    cmp independent.sh "$guard_sh"
    plutil -lint "$config" >/dev/null
    python3 fixture.py stage1
    [[ -f $oc/Kexts/IntelXe.kext/old ]]
    diff -r baseline/Extensions "$ext"
    diff -r baseline/GPUBundles "$gpu"
    XE_MTL_BUNDLE_DIR=absent run_cli rollback --backup "$first" --apply > log
    plutil -lint "$config" >/dev/null
    cmp original "$config"
    [[ ! -e $oc/Kexts/IntelXe.kext ]]
}

spawn_from "$s3tpl" inc_auxkc_repeat group_inc_auxkc_repeat 0
spawn_from "$s3tpl" inc_auxkc_bundle_only group_inc_auxkc_bundle_only 0
spawn_from "$s3tpl" inc_auxkc_kext_change group_inc_auxkc_kext_change 0
spawn_from "$s3tpl" shader_caches_rb group_shader_caches_rb 1
spawn_from "$s3tpl" rb_vault_restore group_rb_vault_restore 1
spawn_from "$s3tpl" rb_corrupt group_rb_corrupt 1
spawn_from "$s3tpl" rb_copy_fail group_rb_copy_fail 1
spawn_from "$s3tpl" rb_guards_to_s2 group_rb_guards_to_s2 1
spawn_from "$s3tpl" rb_guards_to_s3 group_rb_guards_to_s3 1
spawn_from "$s3tpl" rb_legacy_first group_rb_legacy_first 1

failed=0
for i in "${!GROUP_PIDS[@]}"; do
    if ! wait "${GROUP_PIDS[$i]}"; then
        echo "=== FAILED group: ${GROUP_NAMES[$i]} ===" >&2
        cat "${GROUP_LOGS[$i]}" >&2
        failed=1
    fi
done

if [[ $failed -ne 0 ]]; then
    exit 1
fi
echo 'All offline tests passed'
