"""Explicitly build the offline RadRay compiler tool and regenerate the committed shader pack."""
import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from native import msvc_environment, run
from shader_pack import SRP_DEFAULT_PATH, SRP_PROGRAMS_PATH, INPUT_INDEX_PATH, verify_srp_default, verify_vanilla_inputs
from vanilla_srp import build_programs
from srp_shader_pack import read_pack


def compile_descriptors(tool, root, radray, descriptors, output, env, shader_root=None):
    shader_root = shader_root or root / 'native/shaders'
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.shader-pack-', dir=output.parent) as directory:
        temporary = Path(directory) / output.name
        command = [tool, '--root', shader_root, '--include', shader_root,
                   '--include', radray / 'shaderlib', '--output', temporary]
        for descriptor in descriptors:
            command.extend(['--descriptor', descriptor.resolve()])
        run(list(map(str, command)), root, env)
        read_pack(temporary.read_bytes())
        os.replace(temporary, output)


def compile_default_srp(tool, root, radray, env):
    # The exporter reads the locked Minecraft JAR. It can bootstrap even if the previous pack or index is missing.
    run([str(root / 'gradlew.bat'), 'exportVanillaPipelines', '-x', 'verifyShaderPack'], root, os.environ.copy())
    vanilla = root / 'build/vanilla'
    inputs = json.loads((vanilla / 'vanilla-inputs.json').read_bytes())
    pipelines = json.loads((vanilla / 'pipelines.json').read_bytes())
    resources = root / 'src/client/resources'
    output = resources / SRP_DEFAULT_PATH
    descriptors = sorted((root / 'native/shaders').rglob('*.shader.json'))
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.srp-', dir=output.parent) as directory:
        binary = Path(directory) / output.name
        compile_descriptors(tool, root, radray, descriptors, binary, env)
        packed = binary.read_bytes()
        programs = build_programs(read_pack(packed), [json.loads(d.read_bytes()) for d in descriptors],
                                  pipelines, inputs)
        catalog = json.dumps(programs, indent=2, sort_keys=True) + '\n'
        origins = json.dumps(inputs, indent=2, sort_keys=True) + '\n'
        verify_vanilla_inputs(origins, catalog)
        verify_srp_default(packed, catalog)
        files = [(binary, output)]
        for resource, content in ((SRP_PROGRAMS_PATH, catalog), (INPUT_INDEX_PATH, origins)):
            destination = resources / resource
            destination.parent.mkdir(parents=True, exist_ok=True)
            staged = Path(directory) / destination.name
            staged.write_text(content, encoding='utf-8', newline='\n')
            files.append((staged, destination))
        for staged, destination in files:
            if not destination.exists() or staged.read_bytes() != destination.read_bytes():
                os.replace(staged, destination)
    print(f'SRP shader pack ready: {output}')


def main():
    root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--radray-source', type=Path, default=root / 'external/RadRay')
    parser.add_argument('--parallel', type=int, default=8)
    parser.add_argument('--clean', action='store_true', help='Reconfigure and rebuild the offline tool from scratch')
    parser.add_argument('--output', type=Path)
    sources = parser.add_mutually_exclusive_group()
    sources.add_argument('--srp-only', action='store_true', help='Regenerate the default v2 pack and its Minecraft program catalog')
    sources.add_argument('--descriptor', action='append', type=Path, help='Compile .shader.json descriptors into one v2 pack')
    parser.add_argument('--shader-root', type=Path, help='Source and include root for --descriptor')
    args = parser.parse_args()
    if not args.descriptor and args.output is not None:
        parser.error('--srp-only writes the default pack and its matching catalog')
    if args.descriptor and args.output is None:
        parser.error('--descriptor requires --output')
    if args.shader_root and not args.descriptor:
        parser.error('--shader-root requires --descriptor')
    if args.parallel < 1:
        parser.error('--parallel must be positive')
    radray = args.radray_source.resolve()
    sdk = radray / 'SDKs/radray_dxc/extracted'
    if not (sdk / 'bin/dxcompiler.dll').is_file():
        parser.error('Restore the pinned RadRay DXC SDK explicitly: python external/RadRay/tools/fetch_sdks.py restore --only radray_dxc')
    env = msvc_environment()
    path_key = next(key for key in env if key.casefold() == 'path')
    env[path_key] = str(sdk / 'bin') + os.pathsep + env[path_key]
    binary = root / 'build/shader-tools/Release'
    run(['cmake', '--preset', 'win-x64-release', '-B', str(binary), *(['--fresh'] if args.clean else []),
         '-DRADRAY_SOURCE_DIR=' + str(radray), '-DRADRAY_DXC_ROOT=' + str(sdk),
         '-DRAYNIUM_BUILD_SHADER_TOOLS=ON', '-DRAYNIUM_ENABLE_PROFILER=OFF'], root / 'native', env)
    run(['cmake', '--build', str(binary), '--target', 'raynium_shader_pack', '--parallel', str(args.parallel),
         *(['--clean-first'] if args.clean else [])], root, env)
    tool = binary / 'bin/raynium_shader_pack.exe'
    if not args.descriptor:
        compile_default_srp(tool, root, radray, env)
        return
    if args.descriptor:
        compile_descriptors(tool, root, radray, args.descriptor, args.output.resolve(), env, args.shader_root and args.shader_root.resolve())
        return
if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
