"""Build a separate terrain control that never reads the per-vertex tag buffer."""
import argparse
import re
import shutil
from pathlib import Path

import radray
from host_platform import HOST, add_toolchain_option
from native import read_json, write_json

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stage', type=Path, help='Release host/bin directory')
    parser.add_argument('output', type=Path, help='New control directory under build/')
    add_toolchain_option(parser)
    args = parser.parse_args()
    stage = args.stage.resolve(strict=True)
    dest = args.output.resolve()
    if not dest.is_relative_to((ROOT / 'build').resolve()) or dest.exists():
        parser.error('Choose an unused directory under build/')
    manifest = read_json(stage / 'native-manifest.json')
    if manifest['configuration'] != 'Release' or manifest['profilerEnabled']:
        parser.error('Use the regular Release runtime')
    expected = ROOT / 'build/rhi' / HOST.triplet(args.toolchain) / 'Release/host/bin/native-manifest.json'
    if read_json(expected) != manifest:
        parser.error('Select the current Release stage for this toolchain')
    source = dest / 'native'
    for folder in ('rhi', 'include', 'luisa'):
        shutil.copytree(ROOT / 'native' / folder, source / folder)
    for name in ('luisa.lock.json', 'radray.lock.json'):
        shutil.copy2(ROOT / 'native' / name, source)
    shader = source / 'rhi/src/shader/builtin_terrain_shaders.cpp'
    text = shader.read_text(encoding='utf-8')
    # Camera fractions are nonnegative. Retain the descriptor and the same batch layout.
    text, count = re.subn(r'auto enabled\s*=\s*offset\(3\)\s*!=\s*UINT32_MAX;',
                          'auto enabled = (offset(3) != UINT32_MAX) & (r.Uniform(36) < 0.f);', text)
    if count != 1:
        raise ValueError('Review the current compact terrain shader first')
    shader.write_text(text, encoding='utf-8', newline='\n')
    radray.main(['build', '--config', 'Release', '--toolchain', args.toolchain],
                source_override=source / 'rhi', binary_override=dest / 'host')
    staging = dest / 'host/bin'
    control = read_json(staging / 'native-manifest.json')
    if any(control[key] != manifest[key] for key in ('radrayCommit', 'luisaCommit', 'toolchain', 'companions')):
        raise ValueError('Control and baseline use different compiler SDKs')
    runtime = dest / 'rhi'
    runtime.mkdir()
    for entry in control['files'] + control['companions']:
        shutil.copy2(staging / entry['path'], runtime)
    control['auditControl'] = 'no-tag-load'
    write_json(runtime / 'native-manifest.json', control)


if __name__ == '__main__':
    main()
