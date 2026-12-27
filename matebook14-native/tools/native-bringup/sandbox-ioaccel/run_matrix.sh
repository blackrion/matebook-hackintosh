#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
umask 077
root=/private/tmp/sandbox-ioaccel-build
mkdir -p "$root"
[[ ! -L "$root" && -O "$root" && $(stat -f %Lp "$root") == 700 ]] || exit 1
TMPDIR=$(mktemp -d "$root/run.XXXXXXXX")
export TMPDIR
unset DYLD_LIBRARY_PATH DYLD_FRAMEWORK_PATH DYLD_INSERT_LIBRARIES
xcrun clang -Wall -Wextra -Werror -fobjc-arc -fmodules-cache-path="$TMPDIR/modules" \
    sandbox_ioaccel_probe.m -framework Foundation -framework IOKit -framework IOSurface \
    -framework Metal -o "$TMPDIR/probe"
python3 - "$TMPDIR" <<'PY'
import json, pathlib, subprocess, sys
directory = pathlib.Path(sys.argv[1])
probe = str(directory / "probe")
base = f'''(version 1)
(deny default)
(import "system.sb")
(allow file-read* (subpath "{directory.parent}"))
(allow process-exec (literal "{probe}"))
'''
source = pathlib.Path("/System/Library/Frameworks/WebKit.framework/Versions/A/Resources/com.apple.WebKit.GPUProcess.sb").read_text()
start = source.index('    (allow iokit-open-service\n        (iokit-connection "IOAccelerator")')
end = source.index('    (if (equal? (param "ENABLE_SANDBOX_MESSAGE_FILTER") "YES")', source.index('"IOFramebufferSharedUserClient"', start))
props = source.index('(allow iokit-get-properties')
props_end = source.index('\n)', props) + 2
webkit = base.replace('(version 1)', '(version 3)') + f'''
(allow file-map-executable (literal "{probe}"))
(allow syscall-unix syscall-mach syscall-mig mach-bootstrap system-audit
       file-test-existence file-read-metadata process-info-codesignature)
(allow process-info-pidinfo (target self))
(allow iokit-open-service (iokit-user-client-class "IOSurfaceRoot"))
(allow file-read* (subpath "/Library/GPUBundles"))
{source[start:end]}
{source[props:props_end]}
'''

def execute(cmd, mode, label):
    result = subprocess.run(cmd + [probe, mode], capture_output=True, timeout=30)
    (directory / (label + '.stderr')).write_bytes(result.stderr)
    return result

print(directory, flush=True)
reports = {}
for name, profile in [('unsandboxed', None), ('app-sandbox', base), ('webkit-gpu-like', webkit)]:
    cmd = []
    report = {'profile': name}
    if profile:
        sb = directory / (name + '.sb')
        sb.write_text(profile)
        cmd = ['sandbox-exec', '-f', str(sb)]
    if profile == webkit:
        def filtered(flag):
            return ['sandbox-exec', '-D', 'CPU=x86_64', '-D', 'ENABLE_SANDBOX_MESSAGE_FILTER=' + flag, '-f', str(sb)]
        cmd = filtered('YES')
        test = execute(cmd, 'io', 'filtered')
        report['filter_attempt'] = {'exit': test.returncode, 'stderr': test.stderr.decode(errors='replace')}
        report['message_filter'] = True
        if test.returncode == 71 and b'sandbox_apply: Operation not permitted' in test.stderr:
            print('WebKit filter unavailable:', test.stderr.decode().strip(), 'Using system NO branch.')
            report['message_filter'] = False
            cmd = filtered('NO')
        else:
            test.check_returncode()
            report.update(json.loads(test.stdout))
    for mode in ('io', 'surface', 'metal', 'mapping'):
        if mode == 'io' and 'IOAccelerator' in report:
            continue
        result = execute(cmd, mode, name + '.' + mode)
        result.check_returncode()
        report.update(json.loads(result.stdout))
    (directory / (name + '.json')).write_text(json.dumps(report, indent=2) + '\n')
    reports[name] = report

def opened(r, key, t):
    entry = r[key]['opens'].get(t)
    return f"{entry['kr']}/{entry['errno']}" if entry else 'unmatched'

print('profile | IOAccel 0/1/2/5/6/8 (kr/errno) | IntelXe 0 | IOSurfaceRoot 0 | surface ID | Metal / ID | read | dlopen')
for name, r in reports.items():
    acc = ' '.join(opened(r, 'IOAccelerator', t) for t in '012568')
    m, d, s = r['metal'], r['mapping'], r['surface']
    print(name, acc, opened(r, 'IntelXe', '0'), opened(r, 'IOSurfaceRoot', '0'),
          f"{s['id']} errno={s['errno']}", f"{m['name']} / {m['registryID']} errno={m['errno']}",
          f"{d['readable']} errno={d['read_errno']}", f"{d['loaded']} errno={d['errno']}", sep=' | ')
    print('  Metal images:', m['after'], 'dlerror:', d['dlerror'])
PY
