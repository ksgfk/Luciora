"""Install the pinned compiler SDK offline from a local checkout."""

import argparse
from pathlib import Path
import subprocess

from host_platform import HOST, add_toolchain_option, native_environment, run
from native import read_json

ROOT = Path(__file__).resolve().parents[1]


def check_source(source, revision):
    def git(*args):
        return subprocess.check_output(['git', '-C', source, *args], text=True).strip()

    if (not source.is_dir() or git('rev-parse', 'HEAD') != revision or
            git('status', '--porcelain', '--ignore-submodules=none') or
            any(line.startswith(('-', '+', 'U')) for line in git('submodule', 'status', '--recursive').splitlines())):
        raise ValueError(f'Expected clean LuisaCompute {revision} with its pinned submodules in {source}')


def local_source():
    properties = ROOT / 'local.properties'
    if properties.is_file():
        for line in properties.read_text(encoding='utf-8-sig').splitlines():
            key, _, value = line.partition('=')
            if key.strip() == 'luisaSourceDir' and value.strip():
                return (ROOT / value.strip()).resolve()
    raise ValueError('Set luisaSourceDir in local.properties first')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('step', choices=['install'])
    parser.add_argument('--config', choices=['Debug', 'Release'], required=True)
    add_toolchain_option(parser)
    parser.add_argument('--profiler', action='store_true')
    parser.add_argument('--parallel', type=int, default=8)
    args = parser.parse_args()
    if args.parallel < 1:
        parser.error('Positive job count required')
    revision = read_json(ROOT / 'native/luisa.lock.json')['commit']
    try:
        source = local_source()
        check_source(source, revision)
    except (ValueError, subprocess.CalledProcessError) as error:
        parser.error(str(error))
    config = args.config
    variant = config + ('-profiler' if args.profiler else '')
    base = ROOT / 'build/rhi' / HOST.triplet(args.toolchain) / variant
    prefix = base / ('luisa-' + revision)
    binary = base / 'compiler'
    env = native_environment(args.toolchain)
    cc, cxx = {'gcc': ('gcc', 'g++'), 'clang': ('clang', 'clang++'),
               'clang-cl': ('clang-cl', 'clang-cl'), 'msvc': ('cl', 'cl')}[args.toolchain]
    options = dict(CMAKE_C_COMPILER=cc, CMAKE_CXX_COMPILER=cxx, CMAKE_BUILD_TYPE=config,
                   CMAKE_INSTALL_PREFIX=prefix, LUISA_SOURCE_DIR=source.as_posix(), LUISA_REVISION=revision)
    if HOST.windows:
        options['CMAKE_MSVC_RUNTIME_LIBRARY'] = 'MultiThreaded' + ('Debug' if config == 'Debug' else '') + 'DLL'
    if args.toolchain == 'gcc':
        options['CMAKE_CXX_FLAGS'] = '-fno-gnu-unique'
    run(['cmake', '-G', 'Ninja', '-S', str(ROOT / 'native/luisa'), '-B', str(binary),
         *[f'-D{k}={v}' for k, v in options.items()]], ROOT, env)
    run(['cmake', '--build', str(binary), '--parallel', str(args.parallel)], ROOT, env)
    check_source(source, revision)
    run(['cmake', '--install', str(binary)], ROOT, env)


if __name__ == '__main__':
    main()
