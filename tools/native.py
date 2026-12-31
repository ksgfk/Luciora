"""Configure and build the root CMake project using the matching installed SDK."""

import argparse
import shutil
import subprocess
import sys

from host_platform import (HOST, ROOT, SDK, add_build_arguments, build_subdir, native_environment,
                           read_local_properties, resolve_build_arguments, run)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    add_build_arguments(parser)
    parser.add_argument('--only', choices=('runtime', 'shader_codegen'))
    args = parser.parse_args(argv)
    resolve_build_arguments(parser, args, read_local_properties(ROOT))

    subdir = build_subdir(args)
    binary = ROOT / 'build/luciora_native' / subdir
    luisa = SDK / subdir / 'luisa/lib/cmake/LuisaCompute'
    radray = SDK / subdir / 'radray/lib/cmake/RadRay'
    if args.only != 'runtime' and not (luisa / 'LuisaComputeConfig.cmake').is_file():
        parser.error(f'Missing LuisaCompute SDK at {luisa}. Run tools/dependencies.py install with matching options.')
    if args.only != 'shader_codegen' and not (radray / 'RadRayConfig.cmake').is_file():
        parser.error(f'Missing RadRay SDK at {radray}. Run tools/dependencies.py install with matching options.')

    env = native_environment(args.toolchain)
    options = HOST.cmake_compilers(args.toolchain, args.config)
    del options['CMAKE_C_COMPILER']  # The root project enables only CXX.
    options['LUCIORA_BUILD_RUNTIME'] = 'OFF' if args.only == 'shader_codegen' else 'ON'
    options['LUCIORA_BUILD_SHADER_CODEGEN'] = 'OFF' if args.only == 'runtime' else 'ON'
    options['CMAKE_EXPORT_COMPILE_COMMANDS'] = 'ON'
    if args.only != 'runtime':
        options['LuisaCompute_DIR'] = luisa.as_posix()
    if args.only != 'shader_codegen':
        options['RadRay_DIR'] = radray.as_posix()
    if args.config == 'Release':
        options['CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE'] = 'OFF' if args.lto is False else 'ON'
    if args.clean and binary.exists():
        shutil.rmtree(binary)
    run(['cmake', '-G', 'Ninja', '-S', ROOT, '-B', binary, *[f'-D{k}={v}' for k, v in options.items()]], ROOT, env)
    run(['cmake', '--build', binary, '--parallel', str(args.parallel)], ROOT, env)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
