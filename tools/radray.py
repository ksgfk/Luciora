"""Build an already restored RadRay checkout, or consume its installed package offline."""

import argparse
import json
from pathlib import Path
import subprocess

from native import file_entry, read_json, write_json
from host_platform import HOST, add_toolchain_option, native_environment, run

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'external/RadRay'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('step', choices=['install', 'build'])
    parser.add_argument('--config', choices=['Debug', 'Release'], required=True)
    add_toolchain_option(parser)
    parser.add_argument('--profiler', action='store_true')
    parser.add_argument('--parallel', type=int, default=8)
    args = parser.parse_args()
    if args.parallel < 1:
        parser.error('Positive job count required')
    revision = json.loads((ROOT / 'native/radray.lock.json').read_text(encoding='utf-8'))['commit']
    def git(*params):
        return subprocess.check_output(['git', '-C', SOURCE, *params], text=True).strip()
    if git('rev-parse', 'HEAD') != revision or git('status', '--porcelain'):
        parser.error(f'Restore clean RadRay {revision} first')
    triplet = HOST.triplet(args.toolchain)
    config = args.config
    compiler = {'gcc': ('gcc', 'g++'), 'clang': ('clang', 'clang++'),
                'clang-cl': ('clang-cl', 'clang-cl'), 'msvc': ('cl', 'cl')}[args.toolchain]
    env = native_environment(args.toolchain)
    variant = config + ('-profiler' if args.profiler else '')
    base = ROOT / 'build/rhi' / triplet / variant
    prefix = base / revision
    dxc = ROOT / 'build/native-dependencies' / HOST.id / 'SDKs/radray_dxc/extracted'
    if not dxc.is_dir():
        dxc = SOURCE / 'SDKs/radray_dxc/extracted'
    options = dict(CMAKE_C_COMPILER=compiler[0], CMAKE_CXX_COMPILER=compiler[1], CMAKE_BUILD_TYPE=config,
                   CMAKE_POSITION_INDEPENDENT_CODE='ON', CMAKE_EXPORT_COMPILE_COMMANDS='ON')
    if HOST.windows:
        options['CMAKE_MSVC_RUNTIME_LIBRARY'] = 'MultiThreaded' + ('Debug' if config == 'Debug' else '') + 'DLL'
    if args.toolchain == 'gcc':
        options['CMAKE_CXX_FLAGS'] = '-fno-gnu-unique'
    enabled = 'ON' if args.profiler else 'OFF'
    if args.step == 'install':
        source = SOURCE
        binary = base / 'upstream'
        options.update(CMAKE_INSTALL_PREFIX=prefix, RADRAY_DEPENDENCY_TRIPLET=triplet,
                       RADRAY_DXC_ROOT=dxc, RADRAY_INSTALL='ON', RADRAY_ENABLE_PROFILER=enabled)
        for key in ('BUILD_TESTS', 'BUILD_BENCHMARKS', 'BUILD_EXAMPLES', 'BUILD_WINDOW', 'BUILD_SHADER_TOOLS',
                    'BUILD_COMPILE_COMMANDS', 'BUILD_SHADER_REFLECTOR_TOOLS', 'ENABLE_ZLIB', 'ENABLE_LIBJPEG',
                    'ENABLE_AUTO_OPTIMIZATION', 'ENABLE_XCB'):
            options['RADRAY_' + key] = 'OFF'
    else:
        source = ROOT / 'native/rhi'
        binary = base / 'host'
        if not (prefix / 'lib/cmake/RadRay/RadRayConfig.cmake').is_file():
            parser.error('Run the separate RadRay install step for this configuration first')
        paths = [prefix, *(p / triplet / config for p in sorted((SOURCE / 'SDKs').iterdir()) if p.is_dir())]
        options.update(CMAKE_PREFIX_PATH=';'.join(p.as_posix() for p in paths), RadRay_DIR=paths[0] / 'lib/cmake/RadRay',
                       LUCIORA_ENABLE_PROFILER=enabled, RADRAY_DXC_ROOT=dxc, RADRAY_PREFIX=prefix)
    run(['cmake', '-G', 'Ninja', '-S', str(source), '-B', str(binary),
         *[f'-D{k}={v}' for k, v in options.items()]], ROOT, env)
    run(['cmake', '--build', str(binary), '--parallel', str(args.parallel)], ROOT, env)
    if args.step == 'install':
        run(['cmake', '--install', str(binary)], ROOT, env)

    else:
        run(['ctest', '--test-dir', str(binary), '--output-on-failure'], ROOT, env)
        stage = binary / 'bin'
        manifest = read_json(stage / 'native-build.json')
        manifest['files'] = [file_entry(stage, stage / HOST.runtime_library_name)]
        manifest['companions'] = [file_entry(stage, stage / name) for name in HOST.compiler_companions]
        manifest['shaderPack'] = [file_entry(stage, stage / 'default.lcsp')]
        write_json(stage / 'native-manifest.json', manifest)


if __name__ == '__main__':
    main()
