"""Restore pinned sources, or build and install the Luciora SDKs offline."""

import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from host_platform import HOST, file_lock, native_environment, read_local_properties, run


ROOT = Path(__file__).resolve().parents[1]
SDK = ROOT / 'build/luciora_sdk'
SOURCES = {'radray': 'RadRay', 'luisa': 'LuisaCompute'}


def load_lock(root):
    lock = json.loads((root / 'dependencies.lock.json').read_text(encoding='utf-8'))
    if not isinstance(lock, dict) or type(lock.get('schemaVersion')) is not int or lock['schemaVersion'] != 1:
        raise ValueError('Expected dependency lock schema version 1')
    entries = lock.get('dependencies')
    if not isinstance(entries, dict) or entries.keys() != SOURCES.keys():
        raise ValueError('Expected a dependency lock for RadRay and LuisaCompute')
    for name, entry in entries.items():
        if (not isinstance(entry, dict) or not isinstance(entry.get('repository'), str)
                or not entry['repository'].startswith('https://')
                or not isinstance(entry.get('commit'), str) or not re.fullmatch('[0-9a-f]{40}', entry['commit'])):
            raise ValueError(f'Invalid {name} repository or commit in dependencies.lock.json')
    return entries


def git(source, *args):
    return run(['git', *args], source, capture=True).stdout.rstrip('\n')


def dirty(source, *, managed=False):
    status = git(source, 'status', '--porcelain=v2', '-z', '--untracked-files=normal', '--ignore-submodules=none')
    if not managed or not status:
        return bool(status)
    # Managed submodules may be at a different commit after an interrupted update.
    # Only an unstaged gitlink change with a clean worktree can be repaired safely.
    for change in status.rstrip('\0').split('\0'):
        if not change.startswith('1 .M S'):
            return True
        module = source / change.split(' ', 8)[8]
        if not (module / '.git').exists() or dirty(module, managed=True):
            return True
    return False


def check_source(source, revision):
    if not (source / '.git').exists() or git(source, 'rev-parse', 'HEAD') != revision or dirty(source):
        raise ValueError(f'Expected a clean checkout at {revision}: {source}')
    if (source / '.gitmodules').is_file():
        for line in git(source, 'submodule', 'status', '--recursive').splitlines():
            if not line.startswith(' '):
                raise ValueError(f'Uninitialized or mismatched submodule in {source}: {line}')


def restore_source(source, entry):
    revision = entry['commit']
    if not source.exists():
        # Publish a new checkout only after all recursive submodules are pinned.
        source.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=source.parent) as tmp:
            target = Path(tmp) / source.name
            target.mkdir()
            restore_source(target, entry)
            target.rename(source)
        return

    if (source / '.git').exists():
        if dirty(source, managed=True):
            raise ValueError(f'Refusing to change a dirty checkout: {source}')
        current = git(source, 'rev-parse', 'HEAD')
        if current != revision and git(source, 'branch', '--show-current'):
            raise ValueError(f'Refusing to switch a local branch in {source}')
    else:
        if any(source.iterdir()):
            raise ValueError(f'Refusing to overwrite {source}')
        git(source, 'init', '--quiet')
        git(source, 'remote', 'add', 'origin', entry['repository'])
        current = None
    if current != revision:
        git(source, 'fetch', '--quiet', '--no-tags', '--no-recurse-submodules', '--depth=1', entry['repository'], revision)
        git(source, 'checkout', '--quiet', '--no-recurse-submodules', '--no-overwrite-ignore', '--detach', revision)
    if (source / '.gitmodules').is_file():
        git(source, 'submodule', 'sync', '--recursive')
        git(source, 'submodule', 'update', '--init', '--recursive', '--checkout')
    check_source(source, revision)


def radray_packages(source, profiler):
    conditions = {'TRUE', 'RADRAY_ENABLE_MIMALLOC', 'RADRAY_ENABLE_VULKAN',
                  'RADRAY_ENABLE_D3D12', 'RADRAY_ENABLE_NVAPI'}
    if profiler:
        conditions.add('RADRAY_ENABLE_PROFILER')
    catalog = json.loads((source / 'cmake/DependencyCatalog.json').read_text(encoding='utf-8'))
    return ','.join(pkg['name'] for pkg in catalog
                    if pkg['when'] in conditions and HOST.os in pkg.get('platforms', [HOST.os]))


def prepare_radray(source, base, args, env, lto):
    triplet = HOST.triplet(args.toolchain)
    deps = base / 'radray-deps'
    command = [sys.executable, '-B', 'tools/build_third_party.py', 'build', '--triplet', triplet,
               '--config', args.config, '--parallel', str(args.parallel), '--lto', lto.lower(),
               '--build-root', base / 'radray-deps-build', '--install-root', deps,
               '--only', radray_packages(source, args.profiler)]
    if args.clean:
        command.append('--clean')
    run(command, source, env)
    options = dict(RADRAY_DEPENDENCY_TRIPLET=triplet, RADRAY_DEPENDENCY_ROOT=deps.as_posix(),
                   RADRAY_INSTALL='ON', RADRAY_ENABLE_LTO=lto, RADRAY_ENABLE_AUTO_OPTIMIZATION='ON',
                   RADRAY_ENABLE_PROFILER='ON' if args.profiler else 'OFF')
    for key in ('BUILD_SHADER', 'BUILD_WINDOW', 'BUILD_TESTS', 'BUILD_BENCHMARKS', 'BUILD_EXAMPLES',
                'BUILD_COMPILE_COMMANDS', 'ENABLE_ZLIB', 'ENABLE_LIBJPEG', 'ENABLE_XCB'):
        options['RADRAY_' + key] = 'OFF'
    return options


def luisa_options(lto):
    # The pinned project probes IPO before project() enables C and C++.
    options = dict(LUISA_COMPUTE_ENABLE_DSL='ON', LUISA_COMPUTE_ENABLE_DXIL_BUILDER='ON',
                   LUISA_COMPUTE_ENABLE_SPIRV_CODEGEN='ON', LUISA_COMPUTE_ENABLE_LTO=lto,
                   CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE=lto, FETCHCONTENT_FULLY_DISCONNECTED='ON',
                   LUISA_COMPUTE_USE_SYSTEM_STL='OFF', LUISA_COMPUTE_USE_SYSTEM_LIBS='OFF',
                   LUISA_COMPUTE_BUILD_TESTS='OFF')
    for key in ('DX', 'VULKAN', 'CUDA', 'METAL', 'METAL4', 'HIP', 'FALLBACK', 'SIMD', 'REMOTE',
                'GUI', 'CLANG_CXX', 'TRACY', 'SCCACHE'):
        options['LUISA_COMPUTE_ENABLE_' + key] = 'OFF'
    return options


def install_codegen_headers(source, include):
    ext = source / 'src/ext'
    shutil.copytree(ext / 'spirv-headers/include/spirv', include / 'spirv')
    shutil.copytree(ext / 'SPIRV-Tools/include/spirv-tools', include / 'spirv-tools')

    def copy_headers(root, dest, *patterns):
        for pattern in patterns:
            for header in root.glob(pattern):
                if header.name.endswith('_pch.h'):
                    continue
                target = dest / header.relative_to(root)
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(header, target)

    copy_headers(ext / 'glslang', include, 'SPIRV/**/*.h', 'SPIRV/**/*.hpp*', 'glslang/Include/visibility.h')
    common = source / 'src/backends/common'
    dest = include / 'luisa/backends/common'
    copy_headers(common, dest, '*.h', '*.def')
    for subdir in ('dxil', 'spirv', 'shader_abi', 'shader_cost', 'xir'):
        copy_headers(common / subdir, dest / subdir, '**/*.h', '**/*.inl', '**/*.def')


def install_codegen(source, binary, prefix):
    package = prefix / 'lib/cmake/LuisaCompute'
    targets = ['include_guard(DIRECTORY)\n']

    def add(target, archive, subdir='', *dependencies):
        filename = HOST.static_library_name(archive)
        shutil.copy2(binary / 'lib' / filename, prefix / 'lib' / filename)
        includes = '${LuisaCompute_INCLUDE_DIR}'
        if subdir:
            includes += ';${LuisaCompute_INCLUDE_DIR}/luisa/backends/common/' + subdir
        links = ';'.join('luisa::' + name for name in dependencies)
        targets.append(f'''add_library(luisa::{target} STATIC IMPORTED)
set_target_properties(luisa::{target} PROPERTIES
    IMPORTED_LOCATION "${{LuisaCompute_LIBRARY_DIR}}/{filename}"
    INTERFACE_INCLUDE_DIRECTORIES "{includes}"
    INTERFACE_LINK_LIBRARIES "{links}")
''')

    add('SPIRV-Tools-static', 'SPIRV-Tools')
    add('SPIRV-Tools-opt', 'SPIRV-Tools-opt', '', 'SPIRV-Tools-static')
    add('luisa-compute-shader-abi', 'luisa-shader-abi', 'shader_abi', 'luisa-compute-runtime', 'luisa-compute-core')
    add('luisa-compute-shader-cost', 'luisa-shader-cost', 'shader_cost',
        'luisa-compute-runtime', 'luisa-compute-core', 'luisa-compute-xir')
    shared = ('luisa-compute-runtime', 'luisa-compute-xir', 'luisa-compute-shader-abi', 'luisa-compute-shader-cost')
    add('luisa-compute-dxil-codegen', 'luisa-dxil-codegen', 'dxil', 'luisa-compute-ext-dxil-builder', *shared)
    add('luisa-compute-spirv', 'luisa-spirv', 'spirv', *shared, 'glslang', 'SPIRV-Tools-opt')
    targets.append('''add_library(luisa::SPIRV-Tools ALIAS luisa::SPIRV-Tools-static)
if(NOT WIN32)
    target_compile_options(luisa::luisa-compute-spirv INTERFACE "$<$<COMPILE_LANG_AND_ID:CXX,Clang>:-fms-extensions>")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(luisa::SPIRV-Tools-static INTERFACE rt)
endif()
''')
    install_codegen_headers(source, prefix / 'include')
    (package / 'LuisaComputeCodegenTargets.cmake').write_text('\n'.join(targets), encoding='utf-8')

    config = package / 'LuisaComputeConfig.cmake'
    text = config.read_text(encoding='utf-8')
    upstream = 'include("${CMAKE_CURRENT_LIST_DIR}/LuisaComputeTargets.cmake")'
    components = 'set(LuisaCompute_COMPONENTS "")'
    if text.count(upstream) != 1 or text.count(components) != 1:
        raise ValueError(f'Unexpected LuisaCompute package layout: {config}')
    text = text.replace(upstream, upstream + '\ninclude("${CMAKE_CURRENT_LIST_DIR}/LuisaComputeCodegenTargets.cmake")')
    text = text.replace(components, 'set(LuisaCompute_COMPONENTS dxil_codegen spirv_codegen)')
    config.write_text(text, encoding='utf-8')


def sdk_dir(args):
    variant = args.config + ('-profiler' if args.profiler else '') + ('-nolto' if args.lto is False else '')
    return SDK / HOST.triplet(args.toolchain) / variant


def install(name, source, revision, args, env):
    base = sdk_dir(args)
    binary = base / (name + '-build')
    prefix = base / name
    lto = 'ON' if args.config == 'Release' and args.lto is not False else 'OFF'
    options = HOST.cmake_compilers(args.toolchain, args.config)
    options.update(CMAKE_INSTALL_PREFIX=prefix.as_posix(), CMAKE_INSTALL_LIBDIR='lib',
                   CMAKE_POSITION_INDEPENDENT_CODE='ON')
    targets = []
    if name == 'radray':
        options.update(prepare_radray(source, base, args, env, lto))
    else:
        options.update(luisa_options(lto))
        targets = ['--target', 'all', 'luisa-compute-dxil-codegen', 'luisa-compute-spirv']
    if args.clean and binary.exists():
        shutil.rmtree(binary)
    run(['cmake', '-G', 'Ninja', '-S', source, '-B', binary, *[f'-D{k}={v}' for k, v in options.items()]], ROOT, env)
    run(['cmake', '--build', binary, *targets, '--parallel', str(args.parallel)], ROOT, env)
    check_source(source, revision)
    if prefix.exists():
        shutil.rmtree(prefix)
    run(['cmake', '--install', binary], ROOT, env)
    if name == 'luisa':
        install_codegen(source, binary, prefix)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    steps = parser.add_subparsers(dest='step', required=True)
    fetch = steps.add_parser('restore', help='Restore locked sources and RadRay third parties')
    build = steps.add_parser('install', help='Build and install the restored SDKs offline')
    for step in (fetch, build):
        step.add_argument('--only', choices=SOURCES)
        step.add_argument('--profiler', action='store_true', help='Enable the RadRay profiler')
    build.add_argument('--config', choices=('Debug', 'Release'), required=True)
    build.add_argument('--toolchain', choices=HOST.toolchains)
    build.add_argument('--parallel', type=int)
    build.add_argument('--clean', action='store_true', help='Rebuild the selected SDKs and their dependencies')
    lto = build.add_mutually_exclusive_group()
    lto.add_argument('--lto', action='store_true', default=None, help='Enable LTO in Release (default)')
    lto.add_argument('--no-lto', dest='lto', action='store_false', help='Disable LTO and append -nolto')
    args = parser.parse_args(argv)
    props = read_local_properties(ROOT)
    if args.step == 'install':
        args.toolchain = args.toolchain or props.get('lucioraNativeToolchain', HOST.toolchains[0])
        if args.toolchain not in HOST.toolchains:
            parser.error(f'Unsupported toolchain in local.properties: {args.toolchain}')
        if args.parallel is None:
            args.parallel = int(props.get('parallel', '8'))
        if args.parallel < 1:
            parser.error('--parallel must be positive')

    entries = load_lock(ROOT)
    names = (args.only,) if args.only else SOURCES
    sources = {}
    with file_lock(SDK / 'dependencies.lock'):
        for name in names:
            local = props.get(name + 'SourceDir')
            source = (ROOT / local).resolve() if local else ROOT / 'external' / SOURCES[name]
            entry = entries[name]
            print(f"{args.step}: {source} at {entry['commit']}", flush=True)
            if args.step == 'restore' and not local:
                restore_source(source, entry)
            else:
                check_source(source, entry['commit'])
            if args.step == 'restore' and name == 'radray':
                run([sys.executable, '-B', 'tools/fetch_third_party.py', 'restore',
                     '--only', radray_packages(source, args.profiler)], source)
            sources[name] = source
        if args.step == 'install':
            env = native_environment(args.toolchain)
            for name, source in sources.items():
                install(name, source, entries[name]['commit'], args, env)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.CalledProcessError) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
