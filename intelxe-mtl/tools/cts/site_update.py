#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""site_update.py: update Vulkan CTS figures in README.md and docs/PLATFORMS.md from a CTS runs JSON file.

    python3 tools/cts/site_update.py --runs PATH            rewrite figures from the newest full run
    python3 tools/cts/site_update.py --runs PATH --check    change nothing; show diff; exit 1 if there is one
    python3 tools/cts/site_update.py --runs PATH --run ID   use a specific run ID instead of the newest full run
    python3 tools/cts/site_update.py --runs PATH --root DIR trial run against another copy of the repository

The newest full run is the last entry of the runs JSON with "full": true, or, for older entries
without that flag, the last one with at least 190 shard groups. Figures:
  pass      Pass, in millions with two decimals (1,772,948 -> 1.77 M)
  cases     every case that ran, in millions with two decimals (3.15 M)
  fail      Fail + Crash + DeviceLost + InternalError + ResourceError (timeouts and warnings excluded)
  hours     the runner's running time: "wall_hours" of the entry, else the span of its "date"; cut to one decimal
  date      the run's day (platform matrix)
  timeouts  the run's Timeout count, named only when the entry sets "timeouts_cause": "cpu-compile".

Each target template in PLACES must match exactly once, so a hand-reworded file fails loudly
rather than silently skipping an update.
"""
import argparse
import datetime
import difflib
import json
import math
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

PLACES = [
    ('README.md', '| Vulkan CTS | {N} M cases, no GPU hangs: {P} M pass, {F} fail{TE} |'),
    ('docs/PLATFORMS.md', 'Mesa ANV over xemac; Vulkan CTS full run: {N} M cases, {P} M pass, {F} fail, no GPU hangs;'),
    ('docs/PLATFORMS.md', 'Vulkan Video decode and encode; {D} |'),
]
TIMEOUTS_EN = '; the {} timeouts are a CPU-side shader compile limit'
TIMEOUT_CAUSES = ('cpu-compile',)
FIELD_RE = {
    'P': r'\d+\.\d\d',
    'N': r'\d+\.\d\d',
    'H': r'\d+(?:\.\d)?',
    'F': r'\d+',
    'D': r'\d{4}-\d\d-\d\d',
    'TE': '(?:' + re.escape(TIMEOUTS_EN).replace(r'\{\}', r'\d+') + ')?',
}
FAIL_STATUSES = ('Fail', 'Crash', 'DeviceLost', 'InternalError', 'ResourceError')


def run_hours(run):
    if 'wall_hours' in run:
        h = float(run['wall_hours'])
    else:
        m = re.match(r'(\d{4})-(\d\d)-(\d\d) (\d\d):(\d\d)-(?:(\d\d)-(\d\d) )?(\d\d):(\d\d)$', run['date'])
        if not m:
            sys.exit('site_update: no wall_hours and no "YYYY-MM-DD HH:MM-HH:MM" date in run %s' % run['id'])
        y, mo, d, h0, m0, mo1, d1, h1, m1 = m.groups()
        t0 = datetime.datetime(int(y), int(mo), int(d), int(h0), int(m0))
        t1 = datetime.datetime(int(y), int(mo1 or mo), int(d1 or d), int(h1), int(m1))
        if t1 < t0:
            t1 += datetime.timedelta(days=1)
        h = (t1 - t0).total_seconds() / 3600.0
    return math.floor(round(h * 10, 6)) / 10.0


def figures(run):
    st = run['status']
    hours = run_hours(run)
    p, n = '%.2f' % (st.get('Pass', 0) / 1e6), '%.2f' % (run['cases'] / 1e6)
    h = '%.1f' % hours
    h = h[:-2] if h.endswith('.0') else h
    f = sum(st.get(k, 0) for k in FAIL_STATUSES)
    t = st.get('Timeout', 0) if run.get('timeouts_cause') in TIMEOUT_CAUSES else 0
    return {
        'P': p,
        'N': n,
        'H': h,
        'F': str(f),
        'D': run['date'][:10],
        'TE': TIMEOUTS_EN.format(t) if t else '',
    }


def pick(runs, rid):
    if rid:
        for r in runs:
            if r['id'] == rid:
                return r
        sys.exit('site_update: no run %s in runs JSON' % rid)
    full = [r for r in runs if r.get('full') or ('full' not in r and len(r.get('shard_groups', {})) >= 190)]
    if not full:
        sys.exit('site_update: no full run in runs JSON')
    return full[-1]


def pattern(tpl):
    out, i = '', 0
    for m in re.finditer(r'\{([A-Z]+)\}', tpl):
        out += re.escape(tpl[i:m.start()]) + '(' + FIELD_RE[m.group(1)] + ')'
        i = m.end()
    return re.compile(out + re.escape(tpl[i:]))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--runs', required=True, help='path to CTS runs JSON file')
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--run')
    ap.add_argument('--root', default=ROOT)
    a = ap.parse_args()
    with open(a.runs, encoding='utf-8') as f:
        runs = json.load(f)
    run = pick(runs, a.run)
    fig = figures(run)
    st = run['status']
    print('run %s (%s): %d cases, Pass %d, fail %s, %.1f h -> %s M of %s M pass, %s fail, %s hours' % (
        run['id'], run['date'], run['cases'], st.get('Pass', 0), fig['F'], run_hours(run), fig['P'], fig['N'], fig['F'], fig['H']))
    odd = {k: v for k, v in st.items() if k in ('Timeout', 'Crash', 'DeviceLost') and v}
    if odd.get('Timeout') and run.get('timeouts_cause') in TIMEOUT_CAUSES:
        print('timeouts: %d, cause "%s": pages name them as a CPU-side shader compile limit'
              % (odd.pop('Timeout'), run['timeouts_cause']))
    if odd:
        print('note: the pages say "no GPU hangs"; this run has %s (partial groups: %s) and no known cause for them '
              '("timeouts_cause" covers timeouts only): check that the wording still holds'
              % (', '.join('%s %d' % kv for kv in sorted(odd.items())), ', '.join(run.get('partial_groups', [])) or 'none'))
    texts, changed = {}, 0
    for path, tpl in PLACES:
        full = os.path.join(a.root, path)
        if path not in texts:
            with open(full, encoding='utf-8') as f:
                texts[path] = f.read()
        old = texts[path]
        hits = list(pattern(tpl).finditer(old))
        if len(hits) != 1:
            sys.exit('site_update: %s: the sentence "%s" is there %d times, not once (reworded by hand? update PLACES)'
                     % (path, tpl, len(hits)))
        texts[path] = old[:hits[0].start()] + tpl.format(**fig) + old[hits[0].end():]
    for path, new in texts.items():
        full = os.path.join(a.root, path)
        with open(full, encoding='utf-8') as f:
            old = f.read()
        if old == new:
            continue
        changed += 1
        if a.check:
            sys.stdout.writelines(difflib.unified_diff(old.splitlines(True), new.splitlines(True), 'a/' + path, 'b/' + path, n=0))
        else:
            with open(full, 'w', encoding='utf-8') as f:
                f.write(new)
            print('updated %s' % path)
    print(('%d of %d files %s' % (changed, len(texts), 'would change' if a.check else 'changed')) if changed else
          '%d files up to date' % len(texts))
    return 1 if a.check and changed else 0


if __name__ == '__main__':
    sys.exit(main())
