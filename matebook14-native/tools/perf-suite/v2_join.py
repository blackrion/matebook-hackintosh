"""Binary sysctl v2 ring snapshot reader and run-local join logic."""
from collections import Counter, defaultdict
import struct
import subprocess

V2_HEADER = struct.Struct("<8I4Q")
V2_ROWS = {"nmxaccel_present_join_v2": struct.Struct("<12Q"),
           "intelxefb_present_join_v2": struct.Struct("<8Q"),
           "dependency_trace_v2": struct.Struct("<12Q8I"),
           "completion_trace_v2": struct.Struct("<16Q16I")}


def snapshot_v2(root, *, before):
    """Read only. Never enable GPU tracing or change power settings from a probe."""
    for name, row in V2_ROWS.items():
        prefix = "debug." if name.startswith(("nmxaccel", "intelxefb")) else "debug.intelxe."
        path = root / (("T0-" if before else "") + name + ".bin")
        if not before and not (root / ("T0-" + name + ".bin")).is_file():
            continue
        try:
            data = subprocess.check_output(["sysctl", "-bn", prefix + name],
                                           stderr=subprocess.DEVNULL, timeout=2)
            if data:
                path.write_bytes(data)
        except (OSError, subprocess.SubprocessError):
            continue


def read_v2(path, row):
    """Read one sysctl -b snapshot. A zero or stale retained slot is a torn snapshot."""
    raw = path.read_bytes()
    if len(raw) < 64:
        raise ValueError("short_header")
    magic, version, size, stride, cap, flags, num, den, first, last, dropped, epoch = V2_HEADER.unpack_from(raw)
    if ((magic, version, size, stride, flags, num, den) != (0x32564558, 2, 64, row.size, 0, 1, 1)
            or not epoch or not 0 < cap <= 65536 or len(raw) != 64 + cap*stride
            or first != (max(1, last-cap+1) if last else 0)):
        raise ValueError("invalid_header")
    rows = []
    for seq in range(first, last+1) if last else ():
        values = row.unpack_from(raw, 64 + ((seq-1) % cap)*stride)
        if values[0] != seq:
            raise ValueError("missing_or_overwritten")
        rows.append(values)
    return epoch, dropped, rows


def completion_segments(rows, rejected):
    """Compute intervals in their native clock domains, with no MSI causality claim."""
    samples, observed, waits = [], defaultdict(list), defaultdict(list)
    for r in rows:
        key = r[2], r[22]
        if r[23] not in (11, 12, 13):
            continue
        if not r[21] or r[2] != (r[21] << 32 | r[20]) or r[24] & 6:
            rejected["ambiguous_completion"] += 1
            continue
        if r[23] == 11:
            observed[key].append(r[1])
        elif r[23] == 13:
            if r[24] & 8 and not r[31] and 0 < r[9] <= r[10] <= r[11] <= r[12] <= r[13]:
                waits[key].append(r)
        elif r[30] and not r[24]:
            ticks = [r[31], *r[16:20]]
            delta = [(b-a) & 0xffffffff for a, b in zip(ticks, ticks[1:])]
            if max(delta) >= 1 << 31:
                rejected["invalid_gpu_order"] += 1
                continue
            samples.append(dict(queue=r[2], seq=r[22], submit_to_start_us=delta[0]*1e6/r[30],
                                gpu_us=sum(delta[1:])*1e6/r[30]))
    for key, group in waits.items():
        if len(group) != 1 or len(observed[key]) != 1:
            rejected["non_unique_observation"] += 1
            continue
        r, at = group[0], observed[key][0]
        if r[9] <= at <= r[10]:
            samples.append(dict(queue=key[0], seq=key[1], observed_to_resume_us=(r[10]-at)/1000,
                                client_lock_us=(r[12]-r[11])/1000))
    return samples


def join_v2(root, context):
    """Run-local evidence only. Never infer a compositor edge or join by time."""
    snapshots, rejected = {}, Counter()
    for name, row in V2_ROWS.items():
        path = root/(name+".bin")
        if not path.exists():
            continue
        try:
            epoch, drops, rows = read_v2(path, row)
            baseline = root / ("T0-" + name + ".bin")
            if baseline.is_file():
                old_epoch, old_drops, old = read_v2(baseline, row)
                cutoff = old[-1][0] if old else 0
                last = rows[-1][0] if rows else 0
                if epoch != old_epoch or drops < old_drops or last < cutoff:
                    rejected[name + "_reset"] += 1
                    continue
                drops -= old_drops
                rows = [r for r in rows if r[0] > cutoff]
                # A bounded ring stores only the tail of a long workload.
                context.setdefault("ring_coverage", {})[name] = dict(
                    recorded=len(rows), produced=last - cutoff, overwritten=last - cutoff - len(rows))
            snapshots[name] = epoch, rows
            if drops:
                rejected[name+"_dropped"] += drops
        except (OSError, ValueError) as exc:
            rejected[str(exc)] += 1
    if not snapshots and not rejected:
        return
    nmx, fb, deps, jobs = (snapshots.get(k, (None, [])) for k in V2_ROWS)
    flips, fences = [], []
    by_cookie = defaultdict(list)
    for row in fb[1]:
        by_cookie[row[1]].append(row)
    cookies = Counter(r[1] for r in nmx[1])
    tokens = Counter(r[2] for r in nmx[1])
    frames = Counter((r[2], r[4], r[5]) for r in fb[1])
    records = Counter((r[2], r[4], r[3]) for r in fb[1])
    for _, cookie, token, sid, producer, tid, arm, live, marked, settled, status, kind in nmx[1]:
        if not (cookie and token and sid and 0 < arm <= live and not status and kind == 2):
            rejected["invalid_callback"] += 1
            continue
        if cookies[cookie] != 1 or tokens[token] != 1 or len(by_cookie[cookie]) != 1:
            rejected["missing_or_ambiguous_cookie"] += 1
            continue
        _, _, epoch, seq, pipe, hw, present, flags = by_cookie[cookie][0]
        if (not epoch or not seq or pipe >= 4 or hw > 0xffffffff or present != 1
                or not flags & 2048 or flags & ~0xc1f or frames[epoch, pipe, hw] != 1
                or records[epoch, pipe, seq] != 1):
            rejected["invalid_present"] += 1
            continue
        flips.append(dict(cookie=cookie, token=token, sid=sid, epoch=epoch, pipe=pipe,
                          hw_frame=hw, record_seq=seq))

    # Identity here is a particular imported sync object point and its actual
    # source fence. SID alone cannot establish an app or backing instance.
    imports, outputs = defaultdict(list), defaultdict(list)
    def key(r):
        return (r[10], r[11], r[5], *r[12:15])
    for r in deps[1]:
        if r[18] == 1:
            imports[key(r)].append(r)
        elif r[18] == 3:
            outputs[r[10], r[2]].append(r)
    if jobs[0] and jobs[0] != deps[0]:
        rejected["device_epoch_mismatch"] += 1
    else:
        for r in deps[1]:
            if r[18] != 2 or key(r) not in imports:
                continue
            src, dst = imports[key(r)], outputs[r[10], r[2]]
            if len(src) != 1 or len(dst) != 1:
                rejected["ambiguous_dependency"] += 1
                continue
            a, b = src[0], dst[0]
            if (not all((a[4], a[5], a[10], a[11], a[13], r[2], b[16]))
                    or not a[0] < r[0] < b[0] or a[1] > r[1]
                    or a[8] != r[8] or a[8] != (a[13] << 32 | a[12])
                    or b[9] != (b[16] << 32 | b[15])):
                rejected["invalid_dependency"] += 1
                continue
            fences.append(dict(sid=a[4], ticket=a[3], sync=a[11], point=a[5],
                               producer=a[8], seq=a[14], consumer=b[9], out_seq=b[17],
                               same_queue=a[8] == b[9]))
    def evidence(rows):
        return dict(status="VERIFIED" if rows else "UNVERIFIED", matches=rows)
    segments = completion_segments(jobs[1], rejected)
    context.update(nmx_fb_join=evidence(flips), surface_fence_join=evidence(fences),
                   composition_join=dict(status="UNVERIFIED"), join_rejections=dict(rejected),
                   completion_segments=segments,
                   completion_events=dict(Counter(str(r[23]) for r in jobs[1])))
