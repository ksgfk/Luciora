"""Restore locked native sources explicitly, or build and install both SDKs offline."""

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from host_platform import (HOST, add_toolchain_option, compiler_console, default_parallel,
                           file_lock, local_property, native_environment, run)

ROOT = Path(__file__).resolve().parents[1]
SOURCES = {'radray': 'RadRay', 'luisa': 'LuisaCompute'}
LOCAL_SOURCE_KEYS = {'radray': 'radraySourceDir', 'luisa': 'luisaSourceDir'}


def load_lock(root):
    lock = json.loads((root / 'dependencies.lock.json').read_text(encoding='utf-8'))
    if not isinstance(lock, dict) or type(lock.get('schemaVersion')) is not int or lock['schemaVersion'] != 1:
        raise ValueError('Expected dependency lock schema version 1')
    entries = lock.get('dependencies')
    if not isinstance(entries, dict) or entries.keys() != SOURCES.keys():
        raise ValueError('Expected a version 1 dependency lock for RadRay and LuisaCompute')
    for name, entry in entries.items():
        if (not isinstance(entry, dict) or not isinstance(entry.get('repository'), str)
                or not entry['repository'].startswith('https://')
                or not isinstance(entry.get('commit'), str) or not re.fullmatch('[0-9a-f]{40}', entry['commit'])):
            raise ValueError(f'Invalid {name} repository or commit in dependencies.lock.json')
    return entries


def local_source_dir(root, name):
    value = local_property(root, LOCAL_SOURCE_KEYS[name])
    return (root / value).resolve() if value else None


def resolve_source_dir(root, name):
    return local_source_dir(root, name) or (root / 'external' / SOURCES[name])


def git(source, *args):
    return subprocess.check_output(['git', '-C', source, *args], encoding='utf-8').rstrip('\n')


def is_pinned(source, revision):
    if (not (source / '.git').exists() or git(source, 'rev-parse', 'HEAD') != revision
            or git(source, 'status', '--porcelain', '--ignore-submodules=none')):
        return False
    if not (source / '.gitmodules').is_file():
        return True
    return all(line.startswith(' ') for line in git(source, 'submodule', 'status', '--recursive').splitlines())


def check_source(source, revision):
    if not is_pinned(source, revision):
        raise ValueError(f'Expected clean {source} at {revision} with its pinned submodules')


def checkout(source, revision, repository, seed=None):
    if seed and source.resolve() == seed.resolve():
        raise ValueError(f'Local Git source and managed checkout must be distinct: {source}')
    current = None
    if not (source / '.git').exists():
        if source.exists() and any(source.iterdir()):
            raise ValueError(f'Refusing to overwrite {source}')
        source.mkdir(parents=True, exist_ok=True)
        git(source, 'init', '--quiet')
        git(source, 'remote', 'add', 'origin', repository)
    else:
        if git(source, 'status', '--porcelain', '--ignore-submodules=none'):
            raise ValueError(f'Refusing to change a dirty checkout: {source}')
        current = git(source, 'rev-parse', 'HEAD')
        if current != revision and git(source, 'branch', '--show-current'):
            raise ValueError(f'Refusing to switch a local branch in {source}')

    if current != revision:
        if seed and not (seed / '.git').exists():
            raise ValueError(f'Missing local Git source: {seed}')
        git(source, 'fetch', '--quiet', '--no-tags', '--no-recurse-submodules', '--depth=1', seed or repository, revision)
        git(source, 'checkout', '--quiet', '--no-recurse-submodules', '--no-overwrite-ignore', '--detach', revision)
    if not seed or not (source / '.gitmodules').is_file():
        return

    # Read the pinned tree, since the developer checkout may have different submodule revisions.
    git(source, 'submodule', '--quiet', 'init')
    for entry in git(source, 'ls-tree', '-rz', 'HEAD').split('\0'):
        if entry.startswith('160000 commit '):
            header, path = entry.split('\t', 1)
            checkout(source / path, header.split()[-1], seed / path, seed=seed / path)


def restore_source(source, entry, seed=None):
    revision = entry['commit']

    def restore(target):
        checkout(target, revision, entry['repository'], seed)
        if (target / '.gitmodules').is_file():
            git(target, 'submodule', 'sync', '--recursive')
            if not seed:
                git(target, 'submodule', 'update', '--init', '--recursive')
        check_source(target, revision)

    if source.exists():
        if not is_pinned(source, revision):
            restore(source)
    else:
        source.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=source.parent) as temporary:
            target = Path(temporary) / source.name
            restore(target)
            target.rename(source)


def default_lto_enabled(root):
    text = (root / 'native/cmake/lto.cmake').read_text(encoding='utf-8')
    match = re.search(r'option\(\s*LUCIORA_ENABLE_LTO\s+"[^"]*"\s+(ON|OFF)\s*\)', text)
    if not match:
        raise ValueError('Cannot determine default LUCIORA_ENABLE_LTO from native/cmake/lto.cmake')
    return match.group(1) == 'ON'


def resolve_lto(root, args):
    if args.config != 'Release':
        return False
    override = getattr(args, 'lto', None)
    return default_lto_enabled(root) if override is None else bool(override)


def sdk_dir(root, args):
    variant = args.config + ('-profiler' if args.profiler else '')
    if args.config == 'Release' and not resolve_lto(root, args):
        variant += '-nolto'
    return root / 'build/rhi' / HOST.triplet(args.toolchain) / variant


def radray_packages(source, profiler):
    conditions = {'TRUE', 'RADRAY_ENABLE_MIMALLOC', 'RADRAY_ENABLE_VULKAN'}
    if HOST.windows:
        conditions.update(('RADRAY_ENABLE_D3D12', 'RADRAY_ENABLE_NVAPI'))
    if profiler:
        conditions.add('RADRAY_ENABLE_PROFILER')
    catalog = json.loads((source / 'cmake/DependencyCatalog.json').read_text(encoding='utf-8'))
    return ','.join(entry['name'] for entry in catalog if entry['when'] in conditions)


def restore(root, name, entry, profiler):
    local = local_source_dir(root, name)
    if local is not None:
        source = local
        print(f"Using local {source} in-place at {entry['commit']}", flush=True)
        check_source(source, entry['commit'])
    else:
        source = root / 'external' / SOURCES[name]
        print(f"Restoring {source} at {entry['commit']} from {entry['repository']}", flush=True)
        restore_source(source, entry)
    if name == 'radray':
        subprocess.run([sys.executable, '-B', 'tools/fetch_third_party.py', 'restore',
                        '--only', radray_packages(source, profiler)], cwd=source, check=True)


SHARED_DEPS = ('fmt', 'spdlog', 'magic_enum', 'xxHash', 'yyjson')


def shared_deps_prefixes(base, triplet, config):
    deps_root = base / 'deps'
    return [deps_root / pkg / triplet / config for pkg in SHARED_DEPS]


def cache_matches(binary, project, luisa_source=None, luisa_shared_deps=None):
    cache = binary / 'CMakeCache.txt'
    if not cache.is_file():
        return True
    home = None
    luisa = None
    shared_deps = None
    custom_logger = None
    for line in cache.read_text(encoding='utf-8', errors='ignore').splitlines():
        if line.startswith('CMAKE_HOME_DIRECTORY:'):
            home = Path(line.partition('=')[2]).resolve()
        elif line.startswith('LUISA_SOURCE_DIR:'):
            luisa = Path(line.partition('=')[2]).resolve()
        elif line.startswith('LUCIORA_SHARED_DEPS_ROOT:'):
            shared_deps = Path(line.partition('=')[2]).resolve()
        elif line.startswith('LUISA_COMPUTE_USE_SYSTEM_SPDLOG:'):
            custom_logger = line.partition('=')[2].strip().upper()
    if home != project.resolve():
        return False
    if luisa_source is not None and luisa != luisa_source.resolve():
        return False
    if luisa_shared_deps is not None:
        if shared_deps != luisa_shared_deps.resolve() or custom_logger != 'ON':
            return False
    return True


def install(root, name, entry, args, env):
    source = resolve_source_dir(root, name)
    revision = entry['commit']
    lto = resolve_lto(root, args)
    lto_cmake = 'ON' if lto else 'OFF'
    base = sdk_dir(root, args)
    triplet = HOST.triplet(args.toolchain)
    deps_install = base / 'deps'
    options = HOST.cmake_compilers(args.toolchain, args.config)
    install_prefix = None
    if name == 'luisa':
        missing = [path for path in shared_deps_prefixes(base, triplet, args.config) if not path.is_dir()]
        if missing:
            missing_text = ', '.join(str(path) for path in missing)
            raise RuntimeError(
                f'Missing shared third-party packages for LuisaCompiler ({missing_text}). '
                f'Run tools/dependencies.py install --only radray --config {args.config} first.'
            )
        project = root / 'native/cmake/luisa'
        binary = base / 'luisa'
        install_prefix = base / ('luisa-' + revision)
        options.update(CMAKE_INSTALL_PREFIX=install_prefix,
                       LUISA_SOURCE_DIR=source.as_posix(), LUISA_REVISION=revision,
                       LUCIORA_SHARED_DEPS_ROOT=deps_install.as_posix(),
                       LUCIORA_SHARED_DEPS_TRIPLET=triplet,
                       LUCIORA_SHARED_DEPS_CONFIG=args.config,
                       LUCIORA_ENABLE_LTO=lto_cmake)
    else:
        deps_build = base / 'deps-build'
        command = [sys.executable, '-B', 'tools/build_third_party.py', 'build', '--triplet', triplet,
                   '--config', args.config, '--parallel', str(args.parallel),
                   '--lto', 'on' if lto else 'off',
                   '--build-root', str(deps_build), '--install-root', str(deps_install),
                   '--only', radray_packages(source, args.profiler)]
        if args.clean:
            command.append('--clean')
        subprocess.run(command, check=True, cwd=source, env=env, stdout=sys.stdout, stderr=sys.stderr, **compiler_console())
        project = source
        binary = base / 'gpu'
        install_prefix = base / ('gpu-' + revision)
        options.update(CMAKE_INSTALL_PREFIX=install_prefix, CMAKE_POSITION_INDEPENDENT_CODE='ON',
                       CMAKE_EXPORT_COMPILE_COMMANDS='ON', RADRAY_DEPENDENCY_TRIPLET=triplet,
                       RADRAY_DEPENDENCY_ROOT=deps_install.as_posix(),
                       RADRAY_INSTALL='ON', RADRAY_ENABLE_PROFILER='ON' if args.profiler else 'OFF',
                       RADRAY_ENABLE_LTO=lto_cmake,
                       RADRAY_ENABLE_AUTO_OPTIMIZATION='OFF')
        for key in ('BUILD_SHADER', 'BUILD_TESTS', 'BUILD_BENCHMARKS', 'BUILD_EXAMPLES', 'BUILD_WINDOW',
                    'BUILD_SHADER_TOOLS', 'BUILD_COMPILE_COMMANDS', 'BUILD_SHADER_REFLECTOR_TOOLS',
                    'ENABLE_ZLIB', 'ENABLE_LIBJPEG', 'ENABLE_XCB'):
            options['RADRAY_' + key] = 'OFF'
    if not cache_matches(binary, project, source if name == 'luisa' else None,
                         deps_install if name == 'luisa' else None):
        print(f'Resetting stale CMake build cache {binary}', flush=True)
        shutil.rmtree(binary)
    run(['cmake', '-G', 'Ninja', '-S', str(project), '-B', str(binary),
         *[f'-D{k}={v}' for k, v in options.items()]], root, env)
    run(['cmake', '--build', str(binary), '--parallel', str(args.parallel)], root, env)
    check_source(source, revision)
    if name == 'luisa' and install_prefix.exists():
        shutil.rmtree(install_prefix)
    run(['cmake', '--install', str(binary)], root, env)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    steps = parser.add_subparsers(dest='step', required=True)
    fetch = steps.add_parser('restore', help='Restore pinned sources, submodules and RadRay third parties')
    build = steps.add_parser('install', help='Build the restored SDKs offline')
    for step in (fetch, build):
        step.add_argument('--only', choices=SOURCES, help='Limit the operation to one dependency')
        step.add_argument('--profiler', action='store_true', help='Include profiler dependencies')
    build.add_argument('--config', choices=('Debug', 'Release'), required=True)
    build.add_argument('--parallel', type=int, default=default_parallel(ROOT))
    build.add_argument('--clean', action='store_true', help='Rebuild the selected RadRay third-party packages')
    lto_group = build.add_mutually_exclusive_group()
    lto_group.add_argument('--lto', dest='lto', action='store_const', const=True, default=None,
                           help='Force Release Full LTO on (default follows native/cmake/lto.cmake)')
    lto_group.add_argument('--no-lto', dest='lto', action='store_const', const=False,
                           help='Disable Release Full LTO and install under Release[-profiler]-nolto')
    add_toolchain_option(build, ROOT)
    args = parser.parse_args(argv)
    if args.step == 'install' and args.parallel < 1:
        parser.error('--parallel must be positive')
    entries = load_lock(ROOT)
    names = [args.only] if args.only else SOURCES
    lock_dir = ROOT / 'build/native-dependencies'
    lock_dir.mkdir(parents=True, exist_ok=True)
    with file_lock(lock_dir / 'dependencies.lock'):
        if args.step == 'restore':
            for name in names:
                restore(ROOT, name, entries[name], args.profiler)
        else:
            for name in names:
                check_source(resolve_source_dir(ROOT, name), entries[name]['commit'])
            env = native_environment(args.toolchain)
            for name in names:
                install(ROOT, name, entries[name], args, env)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.CalledProcessError) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
