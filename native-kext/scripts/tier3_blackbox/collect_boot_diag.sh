#!/bin/bash
# SPDX-License-Identifier: MIT
# Run once as a LaunchDaemon. Keep partial output even if a probe times out.
set -u
export PATH=/usr/bin:/bin:/usr/sbin:/sbin LC_ALL=C
umask 077

# macOS has no stock timeout(1). Give each probe (including pipelines) a
# private process group. Never wait for an uninterruptible child after expiry.
bounded() {
    /usr/bin/perl -MPOSIX -e '
        my $pid = fork();
        defined $pid or die "fork: $!";
        if (!$pid) {
            POSIX::setpgid(0,0) or die "setpgid: $!";
            exec @ARGV or die "exec: $!";
        }
        $SIG{ALRM} = sub { kill 9, -$pid, $pid; POSIX::_exit(124) };
        alarm 5;
        waitpid($pid,0);
        alarm 0;
        exit(($? & 127) ? 128 + ($? & 127) : $? >> 8);
    ' -- "$@"
}

capture() {
    local name=$1
    shift
    bounded "$@" >"$out/$name.txt" 2>"$out/$name.err"
    echo "$?" >"$out/$name.status"
    # A blocked registry query or log show can consume all five seconds.
    # Flush the initial kernel trace independently of the final round sync.
    if [[ $name == dmesg && ( $out == */t0s || $out == */t3s ) ]]; then bounded sync; fi
}

collect() {
    local out=$root/$uuid/t${1}s
    bounded mkdir "$out" || return 1
    printf '%s\n' "$uuid" >"$out/bootsessionuuid.txt"
    printf '%s\n' "$boot" >"$out/boottime.txt"
    bounded date +%s >"$out/captured.txt"
    capture XeGraphics ioreg -lw0 -r -c XeGraphics &
    capture XeFramebuffer ioreg -lw0 -r -c XeFramebuffer &
    capture GFX0 ioreg -lw0 -r -n GFX0 &
    capture dmesg dmesg &
    capture kmutil bash -c 'kmutil showloaded | grep -Ei "XeGraphics|XeFramebuffer|IntelXe|NMXAccel|FLMH"; exit ${PIPESTATUS[0]}' &
    if [[ $1 == 3 ]]; then
        wait
        bounded sync
        return
    fi
    capture sw_vers sw_vers &
    capture disk diskutil info / &
    capture counters bash -c 'sysctl -a | grep -Ei "XeCounters|XeQueueCounters|XeFbCounters"; exit ${PIPESTATUS[0]}' &
    capture log log show --last 3m --style compact --predicate \
        'eventMessage CONTAINS[c] "XeGFX:" OR eventMessage CONTAINS[c] "XeFB:" OR eventMessage CONTAINS[c] "XeGraphics" OR eventMessage CONTAINS[c] "XeFramebuffer" OR ((process == "WindowServer" OR eventMessage CONTAINS[c] "WindowServer") AND (messageType == error OR messageType == fault))' &
    wait
    bounded sync
}

main() {
    local root=/Users/Shared/tier3-diag uuid boot
    uuid=$(bounded sysctl -n kern.bootsessionuuid) || return 1
    [[ $uuid =~ ^[[:xdigit:]]{8}(-[[:xdigit:]]{4}){3}-[[:xdigit:]]{12}$ ]] || return 1
    boot=$(bounded sysctl -n kern.boottime) || return 1
    [[ $boot =~ sec[[:space:]]*=[[:space:]]*([0-9]+) ]] || return 1
    boot=${BASH_REMATCH[1]}
    # Shared is world writable. Refuse pre-planted paths or an earlier session.
    if [[ ! -d $root ]]; then
        bounded mkdir "$root" || return 1
        bounded chgrp admin "$root" && bounded chmod 750 "$root" || return 1
    fi
    [[ ! -L $root && $(bounded stat -f '%u:%Sg:%Lp' "$root") == 0:admin:750 ]] || return 1
    # Darwin inherits the parent directory's group. Allow offline admin reads.
    umask 027
    schedule || return 1
    desktop
}

# The probe daemon can finish before the user session even exists. Sample a
# single logged-in compositor for two seconds, without changing display policy.
desktop() {
    local out=$root/$uuid/desktop owner pid phase i
    for ((i=0; i<40; ++i)); do
        owner=$(bounded stat -f %u /dev/console) || return 1
        if [[ $owner =~ ^[0-9]+$ ]] && ((owner >= 501)); then break; fi
        bounded sleep 3 || return 1
    done
    ((i < 40)) || return 0
    bounded sleep 3 || return 1
    [[ $(bounded stat -f %u /dev/console) == "$owner" ]] || return 0
    pid=$(bounded pgrep -x WindowServer) || return 1
    [[ $pid =~ ^[1-9][0-9]*$ ]] || return 1
    bounded mkdir "$out" || return 1
    printf '%s\n' "$uuid" >"$out/bootsessionuuid.txt"
    for phase in before after; do
        capture "${phase}_cpu" ps -p "$pid" -o pid=,etime=,time=,%cpu=,rss=
        capture "${phase}_XeGraphics" ioreg -lw0 -r -c XeGraphics
        capture "${phase}_XeFramebuffer" ioreg -lw0 -r -c XeFramebuffer
        if [[ $phase == before ]]; then
            capture sample sample "$pid" 2 10 -file "$out/WindowServer.sample.txt"
        fi
    done
    bounded sync
}

schedule() {
    local now delay target
    # M1 and the blackbox share the boot UUID. Each owns its own subdirectories.
    if ! bounded mkdir "$root/$uuid" 2>/dev/null; then
        [[ -d $root/$uuid && ! -L $root/$uuid && $(bounded stat -f '%u:%Sg:%Lp' "$root/$uuid") == 0:admin:750 ]] || return 1
    fi
    # Isolate each round's wait. A stalled t0s probe has a 5 s budget,
    # longer than the entire interval we are trying to observe.
    ( collect 0; exit "$?" ) &
    local initial=$!
    ( bounded sleep 3 && collect 3 )
    wait "$initial"
    for target in 15 45; do
        now=$(bounded date +%s) || return 1
        delay=$((boot + target - now))
        (( delay <= target )) || delay=$target
        while (( delay > 0 )); do
            local chunk=$((delay > 4 ? 4 : delay))
            bounded sleep "$chunk" || break
            delay=$((delay - chunk))
        done
        collect "$target"
    done
}
if [[ ${BASH_SOURCE[0]} == "$0" ]]; then main; fi
