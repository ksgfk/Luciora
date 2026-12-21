"""Build an isolated shader pack to bound tag read cost without changing the release stage."""
import argparse
import shutil
import subprocess
from pathlib import Path

from host_platform import HOST
from native import file_entry, read_json, write_json

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('stage', type=Path, help='Release host/bin directory containing luciora_shader_pack')
    parser.add_argument('output', type=Path, help='New control directory under build/')
    args = parser.parse_args()
    stage = args.stage.resolve(strict=True)
    dest = args.output.resolve()
    if not dest.is_relative_to((ROOT / 'build').resolve()) or dest.exists():
        parser.error('Choose an unused directory under build/')
    manifest = read_json(stage / 'native-manifest.json')
    if manifest['configuration'] != 'Release' or manifest['profilerEnabled']:
        parser.error('Use the regular release shader compiler')
    shaderlib = stage.parents[1] / manifest['radrayCommit'] / 'share/RadRay/shaderlib'
    shader = dest / 'shaders'
    runtime = dest / 'rhi'
    shutil.copytree(ROOT / 'native/rhi/shaders', shader)
    vertex = shader / 'world/vertex.hlsli'
    source = vertex.read_text(encoding='utf-8')
    test = 'if (offsets.w != 0xffffffffu)'
    if source.count(test) != 1:
        raise ValueError('Review the current compact terrain shader first')
    # Camera fractions are nonnegative. Keep the SRV live for reflection and the same batch bindings.
    vertex.write_text(source.replace(test, 'if (offsets.w != 0xffffffffu && CameraFraction.x < 0)'),
                      encoding='utf-8', newline='\n')
    runtime.mkdir()
    for file in manifest['files'] + manifest['companions']:
        shutil.copy2(stage / file['path'], runtime)
    pack = runtime / 'default.lcsp'
    subprocess.run([stage / HOST.executable_name('luciora_shader_pack'), '--root', shader, '--include', shader,
                    '--include', shaderlib, '--descriptor', shader / 'ui/output.shader.json',
                    '--descriptor', shader / 'world/terrain.shader.json', '--output', pack], check=True)
    manifest['shaderPack'] = [file_entry(runtime, pack)]
    manifest['auditControl'] = 'no-tag-load'
    write_json(runtime / 'native-manifest.json', manifest)


if __name__ == '__main__':
    main()
