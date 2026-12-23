#!/usr/bin/env python3
"""Decode a stopped NVMTL_SUBMIT_TRACE_PATH capture. --check requires a lossless, settled run."""
import argparse
import collections
import json
import pathlib
import struct
import sys

HEADER = struct.Struct('<8Q')
ROW = struct.Struct('<12Q14IiI64s')
FIELDS = '''stamp tid vk_cb submit_begin_ns vk_submit_end_ns wait_start_ns wait_return_ns settled_ns
cb queue mark_ns producer_seq part parts iosurface_id surface_count flags encoders
render_pass draw dispatch copy blit width height format result command_count who'''.split()
FLAGS = 'wait signal implicit_wait sparse_wait scanout readback implicit_sync recovered copyout ahead clear flush folded_wait'.split()


def decode(path, check):
    data = path.read_bytes()
    version, cap, pid, stride, latest, dropped, overwritten, _ = HEADER.unpack_from(data)
    if version != 1 or cap != 32768 or stride != ROW.size or len(data) != HEADER.size + cap * stride:
        raise ValueError('unsupported or truncated submit ring')
    print(f'pid={pid} latest={latest} dropped={dropped} overwritten={overwritten}', file=sys.stderr)
    if check and (not latest or dropped or overwritten or latest > cap):
        raise ValueError('empty or lossy capture')
    for seq in range(max(1, latest-cap+1), latest+1):
        row = dict(zip(FIELDS, ROW.unpack_from(data, HEADER.size + (seq-1) % cap * stride)))
        generation, phase = divmod(row.pop('stamp'), 8)
        if generation != seq or phase not in (1, 2, 3):
            if check:
                raise ValueError(f'missing submission {seq}')
            print(f'missing submission {seq}', file=sys.stderr)
            continue
        row.update(submit_seq=seq, phase=phase, who=row['who'].split(b'\0')[0].decode(errors='replace'))
        row['dependencies_and_flags'] = [name for i, name in enumerate(FLAGS) if row['flags'] & (1 << i)]
        flags = row['dependencies_and_flags']
        kinds = [key for key in ('render_pass', 'draw', 'dispatch', 'copy', 'blit') if row[key]]
        kinds += [name for name in ('scanout', 'readback', 'copyout', 'clear', 'flush') if name in flags]
        if not kinds and ('wait' in flags or 'signal' in flags):
            kinds.append('sync')
        if not kinds and row['cb'] and not row['encoders']:
            kinds.append('no_encoder')
        row['kind'] = '+'.join(kinds) or 'auxiliary'
        if check:
            times = [row[k] for k in ('submit_begin_ns', 'vk_submit_end_ns', 'wait_start_ns', 'wait_return_ns', 'settled_ns')]
            if (phase != 3 or row['result'] or not all(times) or times != sorted(times) or
                    not row['tid'] or not row['vk_cb'] or not row['who'] or not row['command_count'] or
                    (row['cb'] and not (row['queue'] and 1 <= row['part'] <= row['parts'])) or
                    (row['mark_ns'] and not (row['iosurface_id'] and row['mark_ns'] <= times[0])) or
                    (row['producer_seq'] and not row['mark_ns'])):
                raise ValueError(f'invalid submission {seq}: {row}')
        yield row


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('path', type=pathlib.Path)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    counts = collections.Counter()
    for record in decode(args.path, args.check):
        counts[record['kind']] += 1
        print(json.dumps(record))
    print(dict(counts), file=sys.stderr)
