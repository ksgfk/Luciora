"""Prepare Raynium's offline Debug, Release and optional Tracy dependencies."""

import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from host_platform import HOST, add_toolchain_option, compiler_console, file_lock, native_environment, run
from native import read_json, write_json


def prepare_output(output, clean):
    if output.resolve() != output or '..' in output.parts:
        raise RuntimeError(f'Refusing dependency output through a link: {output}')
    if clean and output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True, exist_ok=True)


def build_cmake(root, env, recipe, profile, args, project, build, prefix, options):
    build.mkdir(parents=True, exist_ok=True)
    cmake = recipe['cmake']
    compiler = recipe['toolchains'][HOST.os][args.toolchain]
    compilers = {'c': compiler, 'cxx': compiler} if isinstance(compiler, str) else compiler
    common = ({'CMAKE_MSVC_RUNTIME_LIBRARY': profile['runtimeLibrary']} if HOST.windows else recipe['linuxOptions'])
    if args.toolchain == 'gcc':
        common = {**common, 'CMAKE_C_FLAGS': '-fno-gnu-unique', 'CMAKE_CXX_FLAGS': '-fno-gnu-unique'}
    variables = {**cmake['options'], **common, **options, 'CMAKE_C_COMPILER': compilers['c'], 'CMAKE_CXX_COMPILER': compilers['cxx'],
                 'CMAKE_BUILD_TYPE': args.config,
                 'CMAKE_INSTALL_PREFIX': prefix.as_posix()}
    steps = (
        ('configure', ['cmake', '-S', str(project), '-B', str(build), '-G', cmake['generator'],
                       *[f'-D{key}={value}' for key, value in variables.items()]]),
        ('build', ['cmake', '--build', str(build), '--parallel', str(args.parallel)]),
        ('install', ['cmake', '--install', str(build)]),
    )
    for phase, command in steps:
        log = build / f'{phase}.log'
        with log.open('w', encoding='utf-8') as stream:
            result = subprocess.run(command, cwd=root, env=env, stdout=stream, stderr=subprocess.STDOUT,
                                    **compiler_console())
        if result.returncode:
            raise RuntimeError(f'{build}: {phase} failed; see {log}')


def package_options(entry):
    substitutions = {'${WIN32}': 'ON' if HOST.windows else 'OFF', '${RADRAY_SHARED_CRT}': 'OFF'}
    return {key: substitutions.get(value, value) for key, value in entry['options'].items()}


def build_static(root, radray, catalog, recipe, profile, args, env):
    output = root / 'build/native-dependencies' / HOST.triplet(args.toolchain, args.config)
    if not HOST.windows:
        output /= args.config
    names = recipe['packages'] + recipe['platformPackages'][HOST.os]
    for index, name in enumerate(names):
        if any(required not in names[:index] for required in catalog[name]['requires']):
            raise RuntimeError(f'List the prerequisites of {name} first in native/dependencies.json.')
    prepare_output(output, args.clean)
    identity = output / 'dependency-build.json'
    identity.unlink(missing_ok=True)
    revision = run(['git', '-C', str(radray), 'rev-parse', 'HEAD'], root, env, True).stdout.strip()
    for name in names:
        entry = catalog[name]
        options = {
            **profile.get('cmakeOptions', {}),
            **package_options(entry),
            **profile.get('packageOptions', {}).get(name, {}),
            **({} if HOST.windows else recipe['linuxPackageOptions'].get(name, {})),
            'CMAKE_PREFIX_PATH': ';'.join((output / 'sdk' / package).as_posix()
                                         for package in entry['requires']),
            'RAYNIUM_DEPENDENCY_NAME': name,
            'RAYNIUM_DEPENDENCY_SOURCE': (radray / 'third_party' / entry['source']).as_posix(),
        }
        print(f"Building {name}: {args.toolchain} {args.config} /{HOST.crt(args.config)}", flush=True)
        build_cmake(root, env, recipe, profile, args,
                    root / 'native/cmake/static-dependency', output / 'build-static' / name,
                    output / 'sdk' / name, options)
    with tempfile.TemporaryDirectory(dir=output) as temporary:
        staged = Path(temporary) / identity.name
        write_json(staged, {'platform': HOST.id, 'pic': not HOST.windows, 'crt': HOST.crt(args.config), 'configuration': args.config, 'toolchain': args.toolchain,
                            'radrayCommit': revision, 'packages': names})
        staged.replace(identity)
    print(f"{args.config} {HOST.crt(args.config)} dependencies ready: {output}")


def build_release(radray, recipe, args, env):
    command = [sys.executable, str(radray / 'tools/build_third_party.py'), 'build',
               '--triplet', HOST.triplet(args.toolchain, args.config), '--config', args.config,
               '--parallel', str(args.parallel),
               '--only', ','.join(recipe['packages'] + recipe['platformPackages'][HOST.os])]
    if args.clean:
        command.append('--clean')
    # The upstream Ninja subprocesses inherit the hidden console for MSVC /showIncludes.
    subprocess.run(command, check=True, cwd=radray, env=env, stdout=sys.stdout, stderr=sys.stderr,
                   **compiler_console())


def build_profiler(root, radray, entry, recipe, profile, args, env):
    output = root / 'build/native-dependencies/tracy' / HOST.id / args.toolchain / args.config
    prepare_output(output, args.clean)
    options = {
        **package_options(entry),
        **recipe['profilerOptions'],
        'TRACY_SOURCE_DIR': (radray / 'third_party' / entry['source']).as_posix(),
    }
    print(f"Building Tracy: {args.toolchain} {args.config} /{HOST.crt(args.config)}", flush=True)
    build_cmake(root, env, recipe, profile, args,
                root / 'native/cmake/profiler-dependency', output / 'build-manual-lifetime',
                output / 'sdk', options)
    print(f'Tracy dependencies ready: {output}')


def main():
    root = Path(__file__).resolve().parent.parent
    recipe = read_json(root / 'native/dependencies.json')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', choices=recipe['configurations'], default='Debug')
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
    catalog = {entry['name']: entry for entry in read_json(radray / 'cmake/DependencyCatalog.json')}
    profile = recipe['configurations'][args.config]
    names = [] if args.profiler_only else recipe['packages'] + recipe['platformPackages'][HOST.os]
    if args.profiler or args.profiler_only:
        names.append('tracy')
    for name in names:
        source = radray / 'third_party' / catalog[name]['source']
        if not (source / 'CMakeLists.txt').is_file():
            raise RuntimeError(f'Missing {name} source at {source}; restore RadRay third-party sources first.')
    env = native_environment(args.toolchain)

    # A second invocation cannot configure or clean these outputs during a build.
    lock_dir = root / 'build/native-dependencies'
    prepare_output(lock_dir, clean=False)
    with file_lock(lock_dir / f'{HOST.id}-{args.toolchain}-{args.config}.lock'):
        if not args.profiler_only:
            if HOST.windows and args.config == 'Release':
                build_release(radray, recipe, args, env)
            else:
                build_static(root, radray, catalog, recipe, profile, args, env)
        if args.profiler or args.profiler_only:
            build_profiler(root, radray, catalog['tracy'], recipe, profile, args, env)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.CalledProcessError) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
