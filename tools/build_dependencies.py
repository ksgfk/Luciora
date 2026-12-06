"""Prepare the selected RadRay dependencies for the Luciora native build."""

import argparse
import json
from pathlib import Path
import subprocess
import sys

from host_platform import HOST, add_toolchain_option, compiler_console, file_lock, native_environment


def enabled_packages(radray, *, profiler=False, tests=False):
    conditions = {'TRUE', 'RADRAY_ENABLE_MIMALLOC', 'RADRAY_ENABLE_VULKAN'}
    if HOST.windows:
        conditions.update(('RADRAY_ENABLE_D3D12', 'RADRAY_ENABLE_NVAPI'))
    if profiler:
        conditions.add('RADRAY_ENABLE_PROFILER')
    if tests:
        conditions.add('RADRAY_BUILD_TESTS')
    catalog = json.loads((radray / 'cmake/DependencyCatalog.json').read_text(encoding='utf-8'))
    return [entry for entry in catalog if entry['when'] in conditions]


def main():
    root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', choices=('Debug', 'Release'), default='Debug')
    add_toolchain_option(parser)
    parser.add_argument('--parallel', type=int, default=8)
    parser.add_argument('--clean', action='store_true', help='Rebuild the selected dependency outputs')
    parser.add_argument('--radray-source', type=Path, default=root / 'external/RadRay')
    profiler = parser.add_mutually_exclusive_group()
    profiler.add_argument('--profiler', action='store_true', help='Also prepare the Tracy SDK')
    profiler.add_argument('--profiler-only', action='store_true', help='Prepare only the Tracy SDK')
    args = parser.parse_args()
    if args.parallel < 1:
        parser.error('--parallel must be positive')

    radray = args.radray_source.resolve()
    names = ['tracy'] if args.profiler_only else [
        entry['name'] for entry in enabled_packages(radray, profiler=args.profiler, tests=True)]
    command = [sys.executable, str(radray / 'tools/build_third_party.py'), 'build',
               '--triplet', HOST.triplet(args.toolchain, args.config), '--config', args.config,
               '--parallel', str(args.parallel), '--only', ','.join(names)]
    if args.clean:
        command.append('--clean')
    lock_dir = root / 'build/native-dependencies'
    lock_dir.mkdir(parents=True, exist_ok=True)
    with file_lock(lock_dir / f'{HOST.id}-{args.toolchain}-{args.config}.lock'):
        subprocess.run(command, check=True, cwd=radray, env=native_environment(args.toolchain),
                       stdout=sys.stdout, stderr=sys.stderr, **compiler_console())


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.CalledProcessError) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
