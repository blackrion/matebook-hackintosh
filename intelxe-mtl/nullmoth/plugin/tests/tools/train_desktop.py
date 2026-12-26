#!/usr/bin/env python3
"""Train and verify a private desktop-full profile on the target Mac.

Build a plugin-only bundle, then from the repository root (OUT is scratch):
  TOOL=intelxe-mtl/user/tools/spvpack_tool.py
  python3 "$TOOL" build --plugin "$BUNDLE" --preset desktop-full --output "$OUT/full.spvpack"
  python3 "$TOOL" build --plugin "$BUNDLE" --preset desktop --output "$OUT/base.spvpack"
  python3 intelxe-mtl/nullmoth/plugin/tests/tools/train_desktop.py --plugin "$BUNDLE" \
    --source "$OUT/full.spvpack" --desktop "$OUT/base.spvpack" --output-dir "$OUT/trained"

The output directory must be new. Keep the captured metallibs private. The
Vulkan seed is specific to the device, ICD UUID and options. Pass seed.nvpc
via NVMTL_SEED_CACHE and seed-desktop-full.spvpack via NVMTL_SEED_SPVPACK.
Training includes synchronous cache publication. Never time a training run.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
SUITE = ROOT / 'matebook14-native/tools/perf-suite'
sys.path.insert(0, str(SUITE))
import bench_metal_first_frame as bench
import probe_manifest
import profile_spvpack
import spvpack_tool as pack
from hacktion_lib.paths import _guard_output_path

EXTRA = ('appblur', 'skylight', 'coreui')
WORK = (*bench.WORKLOADS, *EXTRA)


def compile_probes(root):
    for key in ('cold_first_frame', 'pixel'):
        src = SUITE.parent / probe_manifest.source_path(key)
        subprocess.run(probe_manifest.compile_command(src, root / src.stem), check=True)
    src = HERE / 'desktop_archive_probe.m'
    args = probe_manifest.compiler_args(src) + ['-I', SUITE, src, '-o', root / src.stem]
    for framework in ('Cocoa', 'Metal', 'CoreImage', 'QuartzCore', 'IOSurface'):
        args.extend(['-framework', framework])
    subprocess.run(args, check=True)


def probe(root, plugin, phase, work, image, nvpc=None):
    dest = root / phase / work
    dest.mkdir(parents=True)
    env = bench.cold_env(dest, image, os.environ)
    if phase in ('cold', 'pipeline'):
        env['NVMTL_PROFILE_DIR'] = str(root / 'libraries')
    if nvpc:
        env['NVMTL_SEED_CACHE'] = str(nvpc)
    exe = 'desktop_archive_probe' if work in EXTRA else 'metal_cold_first_frame'
    command = [root / 'metal_pixel_regression'] if work == 'pixel' else [root / exe, work]
    row, err = bench.run_child([ROOT / 'hacktion', 'run', '--plugin', plugin, '--interpose-dir', root,
                                '--', *command], env, 120)
    (dest / 'stderr').write_text(err)
    if work in bench.WORKLOADS:
        bench.validate(row, work, plugin, image)
    (dest / 'result.json').write_bytes(pack.encode(row) + b'\n')
    pack.check('error' not in row, f'{dest}: {row.get("error")}')
    if work == 'pixel':
        pack.check(row.get('passed') == 21 and row.get('failed') == [] and
                   any(s.startswith('interpose: device ') and s.endswith(f' from {plugin}')
                       for s in err.splitlines()), f'pixel regression failed: {dest}')
        return row
    log = (dest / 'driver.log').read_text(errors='replace')
    pack.check(row.get('driver') == str(plugin / 'Contents/MacOS/NVMTLDriver') and 'spvpack: mapped ' in log,
               f'unverified driver or pack: {dest}')
    pack.check('training snapshot incomplete' not in log, f'incomplete training: {dest}')
    if nvpc and work != 'coreui':
        pack.check('(override) local=0' in log, f'pipeline seed not loaded: {dest}')
    if phase == 'verify':
        pack.check(row.get('libLLVM_mapped') is False and row.get('isolated_decodes') == 0 and
                   row.get('air_text_requests') == 0, f'online AIR decode: {dest}')
    return row


def assemble(root, args, output, phases):
    # Keep all indices, all desktop entries and exact observed AIR identities.
    names = set()
    cmd = [sys.executable, '-B', pack.__file__, 'profile', args.source, '--plugin', args.plugin,
           '--output', output, '--retain-from', args.desktop, '--metallib', root / 'libraries']
    for phase in phases:
        for work in WORK:
            dest = root / phase / work
            with (dest / 'driver.log').open(errors='replace') as lines:
                names.update(profile_spvpack.observed_names(lines))
            cmd.extend(['--spvcache', dest / 'spv', '--libkeys', dest / 'air'])
    observed, info = profile_spvpack.compact(pack.read_bounded(args.source, pack.LIMIT), names)
    hot = output.with_suffix('.observed.spvpack')
    pack.atomic_write(hot, observed)
    pack.atomic_write(hot.with_suffix('.json'), pack.encode(info) + b'\n')
    cmd.extend(['--retain-from', hot, '--manifest-out', output.with_suffix('.manifest.json'),
                '--report-out', output.with_suffix('.report.json')])
    subprocess.run(cmd, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ('plugin', 'source', 'desktop', 'output-dir'):
        parser.add_argument('--' + name, type=Path, required=True)
    args = parser.parse_args()
    args.plugin = args.plugin.resolve(strict=True)
    args.source = args.source.resolve(strict=True)
    args.desktop = args.desktop.resolve(strict=True)
    root = _guard_output_path(args.output_dir, 'training directory', forbid_active_repos=True)
    root.mkdir(mode=0o700, parents=True)
    (root / 'libraries').mkdir(mode=0o700)
    compile_probes(root)

    # Observe both sides of asynchronous pipeline selection. The first pass
    # has no Vulkan seed. The second imports each predecessor's checked
    # snapshot, so PSOs from different client executables accumulate.
    initial = {w: probe(root, args.plugin, 'cold', w, args.source) for w in WORK}
    shaders = root / 'shaders.spvpack'
    assemble(root, args, shaders, ['cold'])
    previous = None
    for work in WORK:
        probe(root, args.plugin, 'pipeline', work, shaders, previous)
        files = list((root / 'pipeline' / work / 'vk').glob('*.nvpc'))
        if work != 'coreui':
            pack.check(len(files) == 1, f'expected one pipeline snapshot for {work}')
            previous = files[0]
    seed = root / 'seed.nvpc'
    shutil.copyfile(previous, seed)
    candidate = root / 'seed-desktop-full.spvpack'
    # The ICD can serialize the same cache in different orders. Keep its
    # opaque bytes out of the reproducible shader manifest and bind the
    # two concrete artifacts together in result.json instead.
    assemble(root, args, candidate, ['cold', 'pipeline'])
    final = {w: probe(root, args.plugin, 'verify', w, candidate, seed) for w in (*WORK, 'pixel')}
    for work in bench.WORKLOADS:
        pack.check(initial[work]['pixel_sha256'] == final[work]['pixel_sha256'], f'pixel drift: {work}')
    pack.check(initial['coreui']['functions'] == final['coreui']['functions'], 'CoreUI signature drift')
    # QuartzCore can choose another blend pipeline once its asynchronous
    # compilation finishes. Compare identical pipeline states for the full
    # and compact shader packs, and retain the unseeded frames separately.
    reference = probe(root, args.plugin, 'reference', 'appblur', args.source, seed)
    pack.check(reference['frames_sha256'] == final['appblur']['frames_sha256'], 'same-seed animation pixel drift')
    summary = dict(verified=list(final), pixel=final['pixel'], nvpc_sha256=bench.sha256(seed),
                   spvpack_sha256=bench.sha256(candidate), source_sha256=bench.sha256(args.source),
                   driver_sha256=bench.sha256(args.plugin / 'Contents/MacOS/NVMTLDriver'),
                   animation_sha256=dict(unseeded=initial['appblur']['frames_sha256'],
                                         seeded=final['appblur']['frames_sha256'],
                                         seeded_reference=reference['frames_sha256']))
    (root / 'result.json').write_bytes(pack.encode(summary) + b'\n')
    print(json.dumps(summary, sort_keys=True))


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(f'train_desktop: {error}')
