#!/bin/bash
set -euo pipefail
out=/tmp/vt-discovery-build
plan=false
while (($#)); do
    case "$1" in
        --out) out=${2:?missing output directory}; shift 2 ;;
        --live-plan) plan=true; shift ;;
        *) echo "usage: $0 [--out /tmp/NAME] [--live-plan]" >&2; exit 2 ;;
    esac
done
[[ $out =~ ^/tmp/[A-Za-z0-9_-][A-Za-z0-9._-]*$ ]] || { echo 'use /tmp/NAME' >&2; exit 2; }
dir="$out/Plug-Ins"
bundle="$dir/IntelXeVTDiscoveryStub.bundle"
exe="$bundle/Contents/MacOS/IntelXeVTDiscoveryStub"
probe="$out/vt_discover_probe"
if $plan; then
    printf "bash <<'LIVE'\nout=%q\n" "$out"
    cat <<'PLAN'
set -eu
(
    unset VT_DISCOVERY_LOG
    src="$out/Plug-Ins/IntelXeVTDiscoveryStub.bundle"
    dst=/Library/Video/Plug-Ins/IntelXeVTDiscoveryStub.bundle
    codesign --verify --strict "$src"
    "$out/vt_discover_probe" > "$out/before.jsonl"
    sudo mkdir -m 755 "$dst"  # abort on existing destination
    trap 'sudo rm -rf "$dst"' EXIT
    trap 'exit 1' HUP INT TERM
    sudo ditto "$src" "$dst"
    sudo chown -R root:wheel "$dst"
    sudo chmod -R a+rX,go-w "$dst"
    codesign --verify --strict "$dst"
    "$out/vt_discover_probe" > "$out/live.jsonl"
)
"$out/vt_discover_probe" > "$out/after.jsonl"
cat "$out"/{before,live,after}.jsonl
LIVE
PLAN
    exit 0
fi

cd "$(dirname "$0")"
dec=${DECODER:-xst1}
enc=${ENCODER:-avc1}
export LC_ALL=C
[[ $dec =~ ^[[:alnum:]]{4}$ && $enc =~ ^[[:alnum:]]{4}$ ]] || exit 2
umask 077
if [[ -e $out ]]; then
    [[ -d $out && -O $out && ! -L $out && $(stat -f %Lp "$out") == 700 ]] ||
        { echo 'use a private output directory (mode 700)' >&2; exit 2; }
else
    mkdir "$out"
fi
mkdir -p "$(dirname "$exe")"
sed -e "s/@DECODER@/$dec/g" -e "s/@ENCODER@/$enc/g" Info.plist.in > "$bundle/Contents/Info.plist"
plutil -lint "$bundle/Contents/Info.plist"
clang -Wall -Wextra -Werror -bundle stub.c -o "$exe"
codesign -s - --force "$exe"
codesign -s - --force "$bundle"
codesign --verify --strict "$exe"
codesign --verify --strict "$bundle"
for role in Decoder Encoder; do
    nm -gU "$exe" | grep -E " T _Xe${role}Create$"
done
clang -Wall -Wextra -Werror -fobjc-arc vt_discover_probe.m -DDECODER="\"$dec\"" -DENCODER="\"$enc\"" \
    -framework VideoToolbox -framework CoreMedia -framework Foundation -o "$probe"
export VT_DISCOVERY_LOG="$out/events.jsonl"
touch "$VT_DISCOVERY_LOG"
"$probe" | tee "$out/cold.jsonl"
"$probe" --register-dir "$dir" | tee "$out/control.jsonl"
"$probe" --register-info "$bundle" | tee "$out/positive.jsonl"
python3 - "$out" <<'PY'
import json, pathlib, sys

def read(name):
    rows = [json.loads(line) for line in (pathlib.Path(sys.argv[1]) / name).open()]
    if len({r['pid'] for r in rows}) != 4:
        sys.exit(f'{name}: incomplete process isolation')
    return {(r['role'], r['action']): r for r in rows}

baseline, directory, positive = map(read, ['cold.jsonl', 'control.jsonl', 'positive.jsonl'])
for role, status in [('decoder', -19901), ('encoder', -19902)]:
    for data in (baseline, directory, positive):
        if data[role, 'list']['list_status'] != 0 or 'create_status' not in data[role, 'create']:
            sys.exit(f'{role}: incomplete measurement')
    row = positive[role, 'create']
    events = [e['event'] for e in row['events'] if e['local']]
    if (row['register_status'] != 0 or not positive[role, 'list']['listed'] or
            'ctor' not in events or role+'_factory' not in events):
        sys.exit(f'{role}: WithInfo positive control failed')
    if row['create_status'] != status:
        if row['codec'] in ('xst1', 'avc1'):
            sys.exit(f'{role}: unexpected default session status')
        print(f"{role}: observed factory, final session status {row['create_status']} differs from {status}")
    called = any(e['event'] == role+'_factory' for e in directory[role, 'create']['events'])
    print(f"{role}: WithInfo PASS, directory listed={directory[role, 'list']['listed']} factory={called}")
PY
