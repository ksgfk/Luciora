"""Exercise vanilla, resource-pack and Mod pipeline provenance in an isolated Fabric game."""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile

from host_platform import supported_backends
from benchmark import (ROOT, LAUNCH_SPEC_PATH, build_jvm_launch_command, gradle_command,
                       process_options, read_json, terminate_process_tree, write_luciora_config)
from validate_visual import check_capture_log


def write_marker_packs(directory, jar, toolchain):
    sources = directory / 'shaders'
    shutil.copytree(ROOT / 'native/shaders', sources)
    descriptors = [arg for path in sorted(sources.rglob('*.shader.json')) for arg in ('--descriptor', path)]
    for swizzle in ('bgra', 'grba'):
        for name, expression, marker in [
            ('ui/output.hlsl', 'SceneColor.Load(int3(pixel, 0))', f'SceneColor.Load(int3(pixel, 0)).{swizzle}'),
            ('vanilla/shadow.hlsl', 'mcFoggedFragment(input, color)', f'mcFoggedFragment(input, color.{swizzle})'),
        ]:
            original = (ROOT / 'native/shaders' / name).read_text(encoding='utf-8')
            line = 'return ' + expression + ';'
            if original.count(line) != 1:
                raise ValueError(f'Could not select the marker output in {name}')
            (sources / name).write_text(original.replace(line, f'return {marker};'), encoding='utf-8')
        pack = directory / (swizzle + '.lcsp')
        subprocess.run([sys.executable, 'tools/shader_pack.py', 'build', '--toolchain', toolchain,
                        '--shader-root', sources, '--output', pack, *descriptors],
                       cwd=ROOT, check=True)
        jar.write(pack, 'fixtures/' + pack.name)


def run(spec, fixture, directory, backend, configuration):
    game = directory / backend
    game.mkdir()
    write_luciora_config(game, rhi_validation=True)
    command = build_jvm_launch_command(spec, include_luciora=True, native_config=configuration,
        extra_system_properties={'fabric.addMods': str(fixture)},
        extra_program_args=['--graphicsBackend', 'LUCIORA_' + backend.upper(), '--gameDir', str(game), '--username', 'LucioraTest'],
        classpath_argfile=game / 'classpath.args')
    log_path = game / 'game.log'
    with log_path.open('w', encoding='utf-8') as log:
        process = subprocess.Popen(command, cwd=game, stdout=log, stderr=subprocess.STDOUT, **process_options())
        try:
            status = process.wait(timeout=180)
        finally:
            terminate_process_tree(process)
    if status or not (game / 'shader-origins.ok').is_file():
        raise RuntimeError(f'{backend} shader origin probe failed; see {log_path}')
    check_capture_log(log_path.read_text(encoding='utf-8', errors='replace'))
    print(f'{backend}: shadow routes and pixels passed for default, blue ZIP, green ZIP and restored resources', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--configuration', choices=['Debug', 'Release'], default='Release')
    parser.add_argument('--backends', choices=supported_backends(), nargs='+', default=supported_backends())
    args = parser.parse_args()
    subprocess.run(gradle_command('testClasses', 'writeLaunchSpec', 'generateShaderPack', 'nativeStage' + args.configuration),
                   cwd=ROOT, check=True)
    spec = read_json(LAUNCH_SPEC_PATH)
    root = ROOT / 'build/verification'
    root.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix='shader-origins-', dir=root))
    print(f'Game reports: {directory}', flush=True)
    name = 'dev.luciora.client.renderpearl.ShaderOriginsGameProbe'
    path = name.replace('.', '/') + '.class'
    fixture = directory / 'origin-probe.jar'
    with zipfile.ZipFile(fixture, 'w') as jar:
        jar.write(ROOT / 'build/classes/java/test' / path, path)
        probe = 'dev/luciora/client/renderpearl/ShadowReloadProbe.class'
        jar.write(ROOT / 'build/classes/java/test' / probe, probe)
        write_marker_packs(directory, jar, spec['nativeToolchain'])
        jar.writestr('fabric.mod.json', json.dumps({'schemaVersion': 1, 'id': 'luciora-origin-test',
            'version': '1', 'environment': 'client', 'entrypoints': {'client': [name]}}))
    for backend in args.backends:
        run(spec, fixture, directory, backend, args.configuration)
