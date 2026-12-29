#!/bin/bash
# SPDX-License-Identifier: MIT
# XeTier3 only. LaunchDaemon runs once per boot. Never enable Metal globally.
set -eu
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
umask 027
unset XE_MTL_LIVE XE_METAL_LIVE
uuid=$(sysctl -n kern.bootsessionuuid)
[[ $uuid =~ ^[[:xdigit:]-]{36}$ ]] || exit 78
base=/Users/Shared/tier3-diag
[[ -d $base && ! -L $base && ! -L $base/$uuid ]] || exit 78
mkdir -p "$base/$uuid"
out=$base/$uuid/m1_probe
mkdir "$out" || exit 73
cd "$out"
step=readiness
finish() {
    local rc=$?
    trap - EXIT
    printf 'last=%s rc=%s\n' "$step" "$rc" >> runner.log
    printf 'last=%s rc=%s completed_at=%s\n' "$step" "$rc" "$(date -u +%FT%TZ)" > DONE.txt
    sync
    ioreg -rn XeGraphics -l -w0 > 93_XeGraphics.txt || :
    ioreg -rn XeFramebuffer -l -w0 > 92_XeFramebuffer.txt || :
    dmesg > 91_dmesg_full.txt 2>&1 || :
    log show --last 5m --style compact --predicate 'eventMessage CONTAINS "XeGFX:" OR eventMessage CONTAINS "XeFB:" OR eventMessage CONTAINS "XeMTL" OR eventMessage CONTAINS "XeGraphics"' > 90_log.txt 2>&1 || :
    exit "$rc"
}
trap finish EXIT
# A missing counter is not a zero. Reject a prior fault even if the probe exited 0.
healthy() {
    awk '
    /"XeGraphicsDiag" = / {
        diag++; ok = /"step"=9[,}]/ && /"failure"=0[,}]/ && /"context_timeouts"=0[,}]/ && /"contexts_banned"=0[,}]/ && /"contexts_quarantined"=0[,}]/ && /"compositor_faults"=0[,}]/
    }
    /"XeCounters" = / {
        counters++; clean = /"dispatch_faults"=0[,}]/ && /"hang"=0[,}]/ && /"reset"=0[,}]/ && /"missed_irq"=0[,}]/ && /"banned_clients"=0[,}]/
    }
    END {exit !(diag==1 && counters==1 && ok && clean)}' "$1"
}
for ((i=0; i<60; i++)); do
    ioreg -rn XeGraphics -l -w0 > ready.txt
    if grep -Eq '"step"=9[,}]' ready.txt; then break; fi
    sleep 1
done
healthy ready.txt || exit 75
sleep 20
[[ ! -e /Library/Preferences/org.hacktion.xemtl.enable ]] || exit 78
kmutil showloaded --list-only > 00_before.txt
if grep -Eq 'IntelXe(FB)?|NMXAccel|NMXAGDC' 00_before.txt; then exit 78; fi
for driver in XeGraphics XeFramebuffer; do
    grep -Fq "org.hacktion.$driver" 00_before.txt || exit 78
done
index=0
run_step() {
    local name=$1 rc=0
    shift
    index=$((index+1))
    step=$(printf '%02d_%s' "$index" "$name")
    ioreg -rn XeGraphics -l -w0 > "$step.before.txt"
    healthy "$step.before.txt" || exit 75
    date -u +%FT%TZ > "$step.start"
    printf 'starting %s\n' "$step" >> runner.log
    sync
    # The alarm follows exec into the unprivileged probe. Never retry a timeout.
    sudo -n -u xe /usr/bin/perl -e 'alarm 45; exec @ARGV or die $!' -- "$@" > "$step.out" 2>&1 || rc=$?
    printf '%d\n' "$rc" > "$step.rc"
    printf 'finished %s rc=%d\n' "$step" "$rc" >> runner.log
    sync
    ioreg -rn XeGraphics -l -w0 > "$step.ioreg.txt"
    dmesg > "$step.dmesg.txt" 2>&1 || :
    if ((rc)); then exit "$rc"; fi
    healthy "$step.ioreg.txt" || exit 75
    if grep -Eq 'status=FAIL| FAIL$' "$step.out"; then exit 65; fi
    if [[ $name == mtl_* ]]; then
        grep -Eq "^stage=${name#mtl_} .*status=PASS registryID=[1-9][0-9]*$" "$step.out" || exit 65
    else
        grep -Fxq "$name PASS" "$step.out" || exit 65
    fi
}
for stage in handshake mi copy compute render; do
    run_step "$stage" /usr/local/bin/xe_m1_live_probe "--stage=$stage"
done
for stage in device blit compute render iosurface; do
    run_step "mtl_$stage" /usr/bin/env XE_MTL_LIVE=1 /usr/local/bin/xe_metal_live_probe --stage "$stage"
done
step=complete
