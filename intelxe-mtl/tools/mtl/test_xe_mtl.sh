#!/bin/bash
set -euo pipefail
temp=$(mktemp -d "${TMPDIR:-/tmp}/xe-mtl.XXXXXX")
trap 'rm -rf "$temp"' EXIT
source_cli=$(cd "$(dirname "$0")" && pwd)/xe-mtl.sh
sed -n "/<<'GUARD'$/,/^GUARD$/p" "$(dirname "$source_cli")/../../release/install.sh" | sed '1d;$d' > "$temp/expected-guard"
cd "$temp"
mkdir -p tools/{mtl,report} bin root efi/EFI/OC/Kexts artifacts/{tests,kexts,GPUBundles/nvmtl}
cp "$source_cli" tools/mtl/
cli=$PWD/tools/mtl/xe-mtl.sh
export XE_MTL_BUNDLE_DIR=$PWD/artifacts PATH="$PWD/bin:$PATH"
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
oc=efi/EFI/OC
mkdir "$oc/Kexts/UEFIGraphicsFB.kext"
config=$oc/config.plist
ext=root/Library/Extensions
gpu=root/Library/GPUBundles
guard_plist=root/Library/LaunchDaemons/io.github.yusufklncc.intelxe.guard.plist
guard_sh='root/Library/Application Support/intelxe-mtl/intelxe-guard.sh'
store='root/Library/Application Support/intelxe-mtl-backups'
cat > bin/mock <<'MOCK'
#!/bin/bash
case ${0##*/} in
    kmutil)
        case $1 in
            showloaded) echo "$MODULES" ;;
            create)
                while [[ $1 != -A ]]; do shift; done
                echo "$2" > created_path
                echo new > "$2" ;;
            inspect)
                [[ $# == 7 && $2 == -a && $3 == x86_64 && $4 == -A &&
                   $5 == "$(cat created_path)" && -s $5 &&
                   $6 == --no-variant-extension && $7 == -z ]] || exit 1
                cmp original "$config" || exit 1
                [[ ! -e efi/EFI/OC/Kexts/IntelXe.kext ]] || exit 1
                echo inspected >> inspections
                [[ -z $FAIL_INSPECT ]] || exit 1
                printf '\ncom.nullmoth.NMXAccel.extra com.nullmoth.NMXAccel\n'
                [[ -n $OMIT_ACCEL ]] || printf 'com.nullmoth.NMXAccel\t1.0\n'
                echo 'io.github.yusufklncc.IntelXeFB 1.0'
                echo 'com.nullmoth.NMXAGDC 1.0' ;;
            *) exit 99 ;;
        esac ;;
    nvram) echo 'boot-args unrelated' ;;
    ioreg) cat registry ;;
    launchctl) touch launchctl-called; exit 1 ;;
    file)
        if [[ ${2##*/} == "$BAD_BINARY" ]]; then echo "$BAD_FORMAT"
        else echo "Mach-O 64-bit dynamically linked shared library x86_64"; fi ;;
    codesign) [[ $1 == --verify && $2 == --deep && $3 == --strict && $BAD_SIGNATURE != 1 && ${4##*/} != "$BAD_SIGNATURE" ]] ;;
    csrutil|xattr) echo "$*" ;;
    sw_vers) echo 26.0 ;;
    uname) echo x86_64 ;;
    id) echo "$MOCK_UID" ;;
    sysctl)
        if [[ $* == '-n kern.bootargs' ]]; then echo "$ARGS"
        elif [[ $1 == debug.intelxe.sensors ]]; then echo "sensors: ${SENSORS:-42 C}"
        elif [[ $1 == debug.intelxe.state ]]; then printf 'other state\nmedia GT1\nHuC ready\nVCS active\n'
        elif [[ $1 == debug.nmxaccel_heads && -n $DENIED ]]; then
            echo 'Operation not permitted' >&2; exit 1
        else echo "$*"; fi ;;
    mtl_smoke|mtl_cube_read) echo "${0##*/}" >> runs ;;
    *) exit 1 ;;
esac
MOCK
chmod +x bin/mock
for name in launchctl kmutil nvram ioreg file codesign csrutil sysctl id sw_vers uname xattr; do ln -s mock bin/$name; done
for name in mtl_smoke mtl_cube_read; do cp bin/mock artifacts/tests/$name; done
echo 'touch "$3/collected"' > tools/report/collect-macos.sh
for name in IntelXe IntelXeFB NMXAccel NMXAGDC NVMTLDriver; do
    path=artifacts/kexts/$name.kext
    if [[ $name == NVMTLDriver ]]; then path=artifacts/GPUBundles/$name.bundle; fi
    mkdir -p "$path/Contents/MacOS"
    echo '<plist version="1.0"><dict/></plist>' > "$path/Contents/Info.plist"
    echo "$name" > "$path/Contents/MacOS/$name"
done
video=(libintelxeav1dec.dylib libintelxevenc.dylib libavcodec.63.dylib libavutil.61.dylib)
for name in "${video[@]}"; do echo "$name" > "artifacts/GPUBundles/nvmtl/$name"; done
echo anv > artifacts/GPUBundles/nvmtl/libvulkan_intel.dylib
echo '{}' > artifacts/GPUBundles/nvmtl/intel_icd.json
(cd artifacts && find kexts GPUBundles -type f -exec shasum -a 256 {} + > SHA256SUMS.txt)
cat > fixture.py <<'PY'
import plistlib, sys
guid='7C436110-AB2A-4BBB-A880-FE41995C9F82'
stage=sys.argv[1]
path='efi/EFI/OC/config.plist'
base='keepsyms=1 amfi_get_out_of_my_way=0x1 itlwm_test=1'
if stage=='init':
    args=base+' -b580off -b580nofb -b580fboff -b580noaccel -b580nometal -intelxe_noaccel -intelxe_nometal -intelxefb_off -intelxe_nofb -intelxe_allow_mtl xeprobe=7 -intelxefb_allow_mtl -intelxe_off'
    with open(path,'wb') as f:
        plistlib.dump(dict(Kernel=dict(Add=[dict(BundlePath='UEFIGraphicsFB.kext',Enabled=True)]),
            NVRAM=dict(Add={guid:{'boot-args':args}},Delete={guid:['other']})),f,fmt=plistlib.FMT_BINARY)
else:
    with open(path,'rb') as f: p=plistlib.load(f)
    fb,xe=p['Kernel']['Add']
    assert fb==dict(BundlePath='UEFIGraphicsFB.kext', Enabled=stage!='stage3')
    assert xe==dict(BundlePath='IntelXe.kext',Enabled=True,ExecutablePath='Contents/MacOS/IntelXe',
        PlistPath='Contents/Info.plist',Arch='x86_64',Comment='IntelXe MTL',MinKernel='',MaxKernel='')
    flags=dict(stage1='-intelxe_off xeprobe=0x7d55',stage2='-intelxe_allow_mtl -intelxe_nofb',
               stage3='-intelxe_allow_mtl -intelxefb_allow_mtl')
    assert p['NVRAM']['Add'][guid]['boot-args']==base+' '+flags[stage]
    assert p['NVRAM']['Delete'][guid]==['other','boot-args']
PY
python3 fixture.py init
cp "$config" original
run_cli() { "$cli" "$@" --root root --efi-dir efi --skip-auxkc; }
reject() { if "$@" >error.log 2>&1; then echo "Unexpected success $*"; exit 1; fi; }
preview() {
    cp -R root before-root
    cp -R efi before-efi
    run_cli "$@" > plan
    grep 'Dry run' plan
    diff -r before-root root
    diff -r before-efi efi
    rm -rf before-root before-efi
}
check_stage() {
    plutil -lint "$config"
    python3 fixture.py "$1"
    diff -r artifacts/kexts/IntelXe.kext "$oc/Kexts/IntelXe.kext"
    if [[ $1 != stage1 ]]; then
        diff -r artifacts/kexts/NMXAccel.kext "$ext/NMXAccel.kext"
        for name in NVMTLDriver.bundle nvmtl; do diff -r "artifacts/GPUBundles/$name" "$gpu/$name"; done
        for name in IntelXeFB NMXAGDC; do
            if [[ $1 == stage2 ]]; then [[ ! -e $ext/$name.kext ]]
            else diff -r "artifacts/kexts/$name.kext" "$ext/$name.kext"; fi
        done
        if [[ $1 == stage2 ]]; then
            [[ ! -e $guard_plist && ! -e $guard_sh ]]
            printf '%s\n' mtl_smoke mtl_cube_read xlate_check mtl_bind mtl_props mtl_f32filter mtl_timestamps mtl_gpu_icb mtl4_e2e > expected
        else
            plutil -lint "$guard_plist"
            cmp expected-guard "$guard_sh"
            [[ -x $guard_sh ]]
            python3 - "$guard_plist" "$guard_sh" <<'PY'
import os, plistlib, stat, sys
plist, script = sys.argv[1:]
assert stat.S_IMODE(os.stat(script).st_mode) == 0o755
assert stat.S_IMODE(os.stat(plist).st_mode) == 0o644
with open(plist, 'rb') as f:
    assert plistlib.load(f) == dict(Label='io.github.yusufklncc.intelxe.guard', RunAtLoad=True,
        ProgramArguments=['/bin/sh', '/Library/Application Support/intelxe-mtl/intelxe-guard.sh'])
PY
            printf '%s\n' mtl_smoke mtl_cube_read xlate_check '!WindowServer' '!*' > expected
        fi
        cmp expected "$gpu/nvmtl-allow.txt"
    fi
}
export config MOCK_UID=501 MODULES=org.IntelXe ARGS='-intelxe_off xeprobe=0x7d55'
registry() {
    python3 - "$1" > registry <<'PY'
import plistlib, sys
gpu = {'vendor-id':bytes.fromhex('86800000'), 'device-id':bytes.fromhex('557d0000')}
ready = dict(IntelXeReady=True, IORegistryEntryChildren=[dict(IOObjectClass='IntelXeFramebuffer')])
if sys.argv[1]!='wrong':
    gpu.update(ready)
if sys.argv[1]=='matched':
    gpu['gpu-core-count']=8
elif sys.argv[1]=='accel':
    gpu['IORegistryEntryChildren'].append({'IOClass':'NMXAccel','gpu-core-count':8})
else:
    gpu['gpu-core-count']=0
ready['gpu-core-count']=8
plistlib.dump([gpu, ready],sys.stdout.buffer)
PY
}
registry matched
run_cli check > checks
for name in "${video[@]}" libvulkan_intel.dylib; do
    BAD_BINARY=$name BAD_FORMAT="Mach-O arm64" reject run_cli check
    grep -F "Expected x86_64 Mach-O:" error.log
    BAD_BINARY=$name BAD_FORMAT="ASCII x86_64" reject run_cli stage2 --apply
    BAD_SIGNATURE=$name reject run_cli stage3 --apply
done
echo bad >> artifacts/GPUBundles/nvmtl/intel_icd.json
reject run_cli check
reject run_cli stage2 --apply
echo '{}' > artifacts/GPUBundles/nvmtl/intel_icd.json
reject "$cli" stage1 --apply --root root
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
cp original "$config"
mv "$oc/Kexts" real-kexts
ln -s "$PWD/real-kexts" "$oc/Kexts"
reject run_cli stage1 --apply
rm "$oc/Kexts"
mv real-kexts "$oc/Kexts"
rmdir "$oc/Kexts/UEFIGraphicsFB.kext"
for stage in stage1 stage2; do reject run_cli "$stage" --apply; done
mkdir "$oc/Kexts/UEFIGraphicsFB.kext"
python3 - "$config" <<'PY'
import plistlib,sys
p=plistlib.load(open(sys.argv[1],'rb'))
p['Kernel']['Add']=[]
plistlib.dump(p,open(sys.argv[1],'wb'))
PY
for stage in stage1 stage2; do reject run_cli "$stage" --apply; done
cp original "$config"
BAD_SIGNATURE=1 reject run_cli stage3 --apply
[[ ! -e efi/intelxe-mtl-backups && ! -e root/Library ]]
# Fail if any EFI copy asks msdosfs to preserve permissions.
cat > bin/cp <<'MOCK'
#!/bin/bash
case "$2:$3" in
    */efi/*) [[ $1 == -R ]] || exit 91 ;;
    */Library/*) [[ $1 == -pR ]] || exit 92 ;;
esac
exec /bin/cp "$@"
MOCK
chmod +x bin/cp
for stage in stage1 stage2 stage3; do
    preview "$stage"
    run_cli "$stage" --apply > log
    check_stage "$stage"
    case $stage in
        stage1)
            first=efi/intelxe-mtl-backups/$(cat efi/intelxe-mtl-backups/latest)
            ARGS=wrong reject run_cli verify stage1 ;;
        stage2)
            MODULES='org.IntelXe org.NMXAccel'
            ARGS='-intelxe_allow_mtl -intelxe_nofb'
            MODULES="$MODULES org.IntelXeFB" reject run_cli verify stage2
            registry wrong
            reject run_cli verify stage2
            registry matched
            [[ ! -e $gpu/NVMTLDriverLib.bundle && ! -e $gpu/NVMTLDriver.use-library ]]
            [[ ! -x $ext/NMXAccel.kext/Contents/Info.plist ]] ;;
        stage3)
            MODULES="$MODULES org.IntelXeFB org.NMXAGDC"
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
            MOCK_UID=0 reject run_cli verify stage3 ;;
    esac
    run_cli verify "$stage" > verify.log 2>verify.err
    if [[ $stage == stage3 ]]; then
        grep Warning verify.err
        for line in "gpu-core-count: 8" "sensors: 42 C" "media GT1" "HuC ready" "VCS active" "${video[@]}"; do
            grep -Fx "$line" verify.log
        done
        registry matched
    fi
    case $stage in
        stage1)
            [[ ! -e root/Library && -f efi/.xe-mtl.lock ]]
            mkdir -p "$ext/IntelXeFB.kext" "$ext/NMXAGDC.kext" "$gpu/nvmtl"
            mkdir "$gpu/NVMTLDriverLib.bundle"
            echo marker > "$gpu/NVMTLDriver.use-library"
            echo previous > "$gpu/nvmtl/old"
            echo custom > "$gpu/nvmtl-allow.txt"
            cp -R root/Library baseline
            echo custom > "$oc/Kexts/IntelXe.kext/old" ;;
        stage2) second=$store/$(cat "$store/latest"); cp "$config" second.plist ;;
        stage3) third=$store/$(cat "$store/latest"); cp "$config" third.plist ;;
    esac
done
python3 - "$cli" <<'PY'
import fcntl, subprocess, sys
with open('efi/.xe-mtl.lock','a') as lock:
    fcntl.flock(lock,fcntl.LOCK_EX)
    result = subprocess.run([sys.argv[1],'stage1','--root','root','--efi-dir','efi','--apply'],
                            capture_output=True)
    assert result.returncode and b'BlockingIOError' in result.stderr
PY
run_cli stage1 --apply > log
check_stage stage1
touch "$oc/vault.sig"
reject run_cli rollback --apply
grep Vault error.log
rm "$oc/vault.sig"
run_cli rollback --apply > log
check_stage stage3
echo corrupt >> "$third/nvmtl-allow.txt"
reject run_cli rollback --backup "$third" --apply
grep 'checksum mismatch' error.log
sed '$d' "$third/nvmtl-allow.txt" > clean
mv clean "$third/nvmtl-allow.txt"
check_stage stage3
# Fail after several destination replacements, before the plist swap.
cp -R root/Library/Extensions saved-ext
cp -R root/Library/GPUBundles saved-gpu
cp -R "$oc" saved-oc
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
# The stage 3 snapshot recorded both guards as absent, so rollback removes them.
preview rollback --backup "$third"
run_cli rollback --backup "$third" --apply > log
check_stage stage2
cmp second.plist "$config"
run_cli stage3 --apply > log
check_stage stage3
run_cli stage2 --apply > log
check_stage stage2
# The stage 2 snapshot recorded both guards as present, so rollback restores them.
"$cli" rollback --apply --root root --skip-auxkc > log
check_stage stage3
cmp third.plist "$config"
# Legacy snapshots can omit guard entries, but never a core target.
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
# A legacy snapshot leaves independently installed guards untouched.
echo independent-plist > independent.plist
echo independent-script > independent.sh
cp independent.plist "$guard_plist"
cp independent.sh "$guard_sh"
run_cli rollback --backup "$second" --apply > log
cmp independent.plist "$guard_plist"
cmp independent.sh "$guard_sh"
plutil -lint "$config"
python3 fixture.py stage1
[[ -f $oc/Kexts/IntelXe.kext/old ]]
diff -r baseline/Extensions "$ext"
diff -r baseline/GPUBundles "$gpu"
XE_MTL_BUNDLE_DIR=absent run_cli rollback --backup "$first" --apply > log
plutil -lint "$config"
cmp original "$config"
[[ ! -e $oc/Kexts/IntelXe.kext ]]
printf '%s\n' mtl_smoke mtl_cube_read mtl_smoke > expected
cmp expected runs
run_cli report --out reports
for name in boot sip loaded gfx debug; do test -s reports/*/"$name.txt"; done
test -f reports/*/collected
# Simulate a Data-volume alias and inject failures only in this fixture.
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
    replace(src,dst)
os.replace = inject
PY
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
registry matched
ARGS='firmware=1 keepsyms=0 -b580off xeprobe=7'
FAIL_INSPECT=1 reject live_cli
grep inspected inspections
OMIT_ACCEL=1 reject live_cli
grep -F 'Missing AuxKC bundle: com.nullmoth.NMXAccel' error.log
reject live_cli stage2
grep -F 'Unexpected AuxKC bundle: io.github.yusufklncc.IntelXeFB' error.log
test ! -e root/Library/KernelCollections/AuxiliaryKernelExtensions.kc
cmp original "$config"
diff -r baseline/Extensions "$ext"
live_cli > log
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
echo 'All offline tests passed'
