"""Explicit native build, staging and mod packaging. Never downloads dependencies."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile


from build_dependencies import enabled_packages
from host_platform import HOST, PLATFORMS, add_toolchain_option, native_environment, run

ABI_VERSION = 47
RADRAY_SHADER_HEADERS = ('core/platform', 'core/pixel_local', 'core/math', 'core/frame', 'core/color', 'lighting/lights',
                         'bsdf/fresnel', 'bsdf/principled', 'bsdf/microfacet')


def digest(path):
    checksum = hashlib.sha256()
    with path.open('rb') as stream:
        while chunk := stream.read(1024 * 1024):
            checksum.update(chunk)
    return checksum.hexdigest()


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8'))


def write_json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')


def native_stage_dir(root, toolchain, config):
    return root / 'build/native/stage' / HOST.id / toolchain / config


def checked_dependencies(dll, environment, config):
    if HOST.windows:
        exports = run(['dumpbin', '/nologo', '/exports', str(dll)], dll.parent, environment, True).stdout
        actual = set(re.findall(r'\b(lc_\w+)\b', exports))
    else:
        exports = run(['nm', '-D', '--defined-only', '--format=posix', str(dll)], dll.parent, environment, True).stdout
        actual = set()
        for line in exports.splitlines():
            name, kind, *_ = line.split()
            if name in {'_edata', '_end', '__bss_start'} and kind in {'A', 'B', 'D'}:
                continue
            actual.add(name)
        symbols = run(['readelf', '-Ws', str(dll)], dll.parent, environment, True).stdout
        if re.search(r'\sUNIQUE\s', symbols):
            raise RuntimeError(f'GNU unique symbol in unloadable library: {dll}')
    expected = {'lc_get_abi_version', 'lc_query_abi', 'lc_init_env', 'lc_destroy_env', 'lc_compile_shader_pack', 'lc_inspect_shader_pack', 'lc_query_shader_interface',
                'lc_create_runtime', 'lc_destroy_runtime', 'lc_create_renderer', 'lc_destroy_renderer',
                'lc_replace_shader_packs', 'lc_set_active_world_renderer', 'lc_configure_world_renderer', 'lc_set_hdr_config', 'lc_get_display_status',
                'lc_register_material', 'lc_destroy_material', 'lc_create_pass_layout', 'lc_destroy_pass_layout', 'lc_register_pipeline', 'lc_destroy_pipeline', 'lc_create_buffer', 'lc_destroy_buffer', 'lc_create_query_pool', 'lc_destroy_query_pool', 'lc_sync_query_pool',
                'lc_query_device_info', 'lc_wait_submit', 'lc_submit_frame', 'lc_flush_renderer', 'lc_drain_telemetry',
                'lc_attach_surface', 'lc_detach_surface',
                'lc_create_texture', 'lc_upload_texture', 'lc_destroy_texture', 'lc_wait_pacing', 'lc_mark_latency',
                'lc_upsert_model_mesh', 'lc_remove_model_mesh'}
    if actual != expected:
        raise RuntimeError(f'ABI {ABI_VERSION} export mismatch: missing={sorted(expected - actual)}, extra={sorted(actual - expected)}')
    return classify_dependencies(dll, environment, config)


def classify_dependencies(dll, environment, config):
    if not HOST.windows:
        dynamic = run(['readelf', '-d', str(dll)], dll.parent, environment, True).stdout
        names = sorted(set(re.findall(r'\(NEEDED\).*?\[([^\]]+)\]', dynamic)))
        base = {'libc.so.6', 'libm.so.6', 'libdl.so.2', 'libpthread.so.0', 'librt.so.1',
                'libgcc_s.so.1', 'libatomic.so.1', 'libstdc++.so.6', 'ld-linux-x86-64.so.2'}
        if not names or set(names) - base:
            raise RuntimeError(f'Unclassified ELF dependencies in {dll}: {set(names) - base}')
        return names
    text = run(['dumpbin', '/nologo', '/dependents', str(dll)], dll.parent, environment, True).stdout
    names = sorted(set(re.findall(r'^\s*([\w.-]+\.dll)\s*$', text, re.MULTILINE | re.IGNORECASE)))
    if not names:
        raise RuntimeError('dumpbin returned no DLL dependencies; cannot classify the payload.')
    system = {'kernel32.dll', 'kernelbase.dll', 'ntdll.dll', 'user32.dll', 'gdi32.dll', 'advapi32.dll',
              'ole32.dll', 'oleaut32.dll', 'shell32.dll', 'shlwapi.dll', 'ws2_32.dll', 'bcrypt.dll',
              'crypt32.dll', 'secur32.dll', 'version.dll', 'winmm.dll', 'd3d12.dll', 'dxgi.dll',
              'd3dcompiler_47.dll', 'vulkan-1.dll', 'setupapi.dll', 'cfgmgr32.dll', 'userenv.dll',
              'psapi.dll', 'dbghelp.dll', 'dwmapi.dll', 'imm32.dll', 'wintrust.dll'}
    for name in names:
        lower = name.lower()
        release_crt = {'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll', 'msvcp140_atomic_wait.dll', 'ucrtbase.dll'}
        debug_crt = {'vcruntime140d.dll', 'vcruntime140_1d.dll', 'msvcp140d.dll', 'msvcp140_1d.dll', 'msvcp140_2d.dll', 'msvcp140d_atomic_wait.dll', 'ucrtbased.dll'}
        if lower in release_crt or lower.startswith('api-ms-win-crt-') or (config == 'Debug' and lower in debug_crt):
            continue
        if lower.startswith(('vcruntime', 'msvcp', 'ucrtbase')):
            raise RuntimeError(f'{dll.name} imports an unsupported {config} CRT: {name}')
        if lower not in system and not lower.startswith(('api-ms-win-', 'ext-ms-win-')):
            raise RuntimeError(f'Unclassified DLL dependency {name}. Add an explicit packaging rule before distribution.')
    return names


def file_entry(root, path):
    return {'path': path.relative_to(root).as_posix(), 'size': path.stat().st_size, 'sha256': digest(path)}


def license_bytes(path):
    data = path.read_bytes()
    if b'\r\n' in data:
        # Use the indexed blob only when checkout line endings are the entire difference.
        blob = subprocess.run(['git', 'cat-file', 'blob', ':./' + path.name], cwd=path.parent,
                              stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
        if blob.returncode == 0 and data.replace(b'\r\n', b'\n') == blob.stdout:
            return blob.stdout
    return data


def collect_licenses(radray, destination, profiler=False):
    packages = enabled_packages(radray, profiler=profiler)
    roots = [('RadRay', radray), *[(p['name'], radray / 'third_party' / Path(p['source']).parts[0]) for p in packages],
             ('radray_dxc', Path(__file__).resolve().parents[1] / 'native/licenses/radray_dxc')]
    files = []
    for name, source in roots:
        if not source.is_dir():
            raise RuntimeError(f'Missing license source {source}; explicitly restore RadRay third-party sources first.')
        candidates = [path for path in source.iterdir() if path.is_file() and
                      path.name.upper().startswith(('LICENSE', 'LICENCE', 'COPYING', 'COPYRIGHT', 'NOTICE', 'THIRDPARTYNOTICES'))]
        for directory in source.iterdir():
            if directory.name.casefold() == 'licenses' and directory.is_dir():
                candidates.extend(path for path in directory.rglob('*') if path.is_file())
        candidates = sorted(set(candidates))
        if not candidates:
            raise RuntimeError(f'No license files found for {name}; supply its upstream license before packaging.')
        for path in candidates:
            target = destination / 'licenses' / name / path.relative_to(source)
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(license_bytes(path))
            files.append(file_entry(destination, target))
    return files


def check_manifest(manifest):
    platform = PLATFORMS.get(manifest.get('platform'))
    if (manifest.get('schemaVersion') != 3 or platform is None
            or manifest.get('abiVersion') != ABI_VERSION or manifest.get('abiInfoSize') != 248
            or manifest.get('configuration') not in ('Debug', 'Release')
            or manifest.get('crt') != platform.crt(manifest['configuration'])
            or not isinstance(manifest.get('radrayDirty'), bool)
            or not isinstance(manifest.get('toolchain'), str) or not manifest['toolchain'].strip()):
        raise RuntimeError('Unsupported native manifest.')
    for key, length in (('buildId', 64), ('radrayCommit', 40)):
        if not re.fullmatch('[0-9a-f]{' + str(length) + '}', manifest.get(key, '')):
            raise RuntimeError(f'Invalid native manifest {key}.')
    if [entry['path'] for entry in manifest.get('files', [])] != [platform.runtime_library_name]:
        raise RuntimeError(f'Expected {platform.runtime_library_name} as the main library.')
    if tuple(entry['path'] for entry in manifest.get('companions', [])) != platform.compiler_companions:
        raise RuntimeError(f'Expected {", ".join(platform.compiler_companions)} for {platform.id}.')
    if not manifest.get('licenses'):
        raise RuntimeError('Native license files are missing.')
    seen = set()
    for entry in manifest['files'] + manifest['companions'] + manifest['licenses']:
        path = entry['path']
        if (not isinstance(path, str) or '\\' in path or ':' in path or path.startswith('/')
                or any(part in ('', '.', '..') for part in path.split('/')) or path.casefold() in seen
                or not isinstance(entry['size'], int) or not 0 < entry['size'] <= 1024**3
                or not re.fullmatch('[0-9a-f]{64}', entry['sha256'])):
            raise RuntimeError(f'Invalid or repeated native payload file: {path!r}')
        seen.add(path.casefold())
    if any(not entry['path'].startswith('licenses/') for entry in manifest['licenses']):
        raise RuntimeError('License entries must be inside licenses/.')
    required = {'licenses/radray_dxc/license.txt', 'licenses/radray_dxc/thirdpartynotices.txt'}
    if not required <= seen:
        raise RuntimeError('Missing DXC license or third-party notices.')


def verify_snapshot(snapshot):
    manifest = read_json(snapshot / 'native-manifest.json')
    check_manifest(manifest)
    for entry in manifest['files'] + manifest['companions'] + manifest['licenses']:
        path = snapshot / entry['path']
        if not path.is_file() or path.stat().st_size != entry['size'] or digest(path) != entry['sha256']:
            raise RuntimeError(f'Native payload mismatch: {path}')
    return manifest


def current_snapshot(stage):
    pointer = read_json(stage / 'current.json')
    content = pointer.get('contentId', '')
    if pointer.get('schemaVersion') != 1 or not re.fullmatch('[0-9a-f]{64}', content):
        raise RuntimeError('Invalid native stage current.json.')
    snapshot = stage / content
    if digest(snapshot / 'native-manifest.json') != content:
        raise RuntimeError('Native stage content ID does not match its manifest.')
    return snapshot


def stage_native(root, binary, radray, toolchain, config, environment):
    metadata = read_json(binary / 'bin/native-build.json')
    dll = binary / 'bin' / HOST.runtime_library_name
    revision = run(['git', '-C', str(radray), 'rev-parse', 'HEAD'], root, environment, True).stdout.strip()
    dirty = bool(run(['git', '-C', str(radray), 'status', '--porcelain', '--untracked-files=normal'], root, environment, True).stdout.strip())
    compiler_id = {'gcc': 'GNU', 'clang': 'Clang', 'clang-cl': 'Clang', 'msvc': 'MSVC'}[toolchain]
    if (metadata.get('platform') != HOST.id or metadata.get('radrayCommit') != revision or metadata.get('radrayDirty') != dirty
            or metadata.get('configuration') != config or not metadata['toolchain'].startswith(compiler_id + '-')):
        raise RuntimeError('Native source identity changed; configure and build before staging.')
    dependencies = checked_dependencies(dll, environment, config)
    companions = [binary / 'bin' / name for name in HOST.compiler_companions]
    imports = {path.name: classify_dependencies(path, environment, config) for path in companions}
    stage = native_stage_dir(root, toolchain, config)
    stage.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.stage-', dir=stage) as directory:
        temporary = Path(directory)
        shutil.copyfile(dll, temporary / dll.name)
        metadata['files'] = [file_entry(temporary, temporary / dll.name)]
        for path in companions:
            shutil.copy(path, temporary / path.name)
        metadata['companions'] = [file_entry(temporary, temporary / path.name) for path in companions]
        metadata['companionDependencies'] = imports
        metadata['licenses'] = collect_licenses(radray, temporary, metadata.get('profilerEnabled', False))
        metadata['systemDependencies'] = dependencies
        write_json(temporary / 'native-manifest.json', metadata)
        verify_snapshot(temporary)
        content = digest(temporary / 'native-manifest.json')
        destination = stage / content
        try:
            temporary.rename(destination)
        except OSError:
            if not destination.is_dir():
                raise
            if digest(destination / 'native-manifest.json') != content:
                raise RuntimeError(f'Existing native snapshot has an invalid identity: {destination}')
            verify_snapshot(destination)
        pointer = stage / (temporary.name + '.json')
        write_json(pointer, {'schemaVersion': 1, 'contentId': content})
        os.replace(pointer, stage / 'current.json')
    print(f'Native snapshot: {destination}')


def check_distribution(manifest, locked):
    if manifest['configuration'] != 'Release' or manifest['radrayDirty'] or manifest.get('profilerEnabled') is not False:
        raise RuntimeError('Distribution requires a clean Release native build without profiler instrumentation.')
    if manifest['radrayCommit'] != locked:
        raise RuntimeError('Distribution requires the pinned RadRay commit.')


def package_mod(root, toolchain, input_jar, output_jar=None, stages=None):
    locked = read_json(root / 'native/radray.lock.json')['commit']
    snapshots = {}
    for stage in stages or [native_stage_dir(root, toolchain, 'Release')]:
        snapshot = current_snapshot(stage)
        manifest = verify_snapshot(snapshot)
        check_distribution(manifest, locked)
        platform = manifest['platform']
        if platform in snapshots:
            raise RuntimeError(f'Duplicate stage for {platform}')
        snapshots[platform] = (snapshot, manifest)
    if output_jar is None:
        with zipfile.ZipFile(input_jar) as source:
            version = json.loads(source.read('fabric.mod.json')).get('version')
        if not isinstance(version, str) or not version.strip() or re.search(r'[<>:"/\\|?*\x00-\x1f]', version):
            raise RuntimeError('Fabric mod version is missing or cannot be used in a JAR filename.')
        suffix = next(iter(snapshots)) if len(snapshots) == 1 else 'universal'
        output_jar = input_jar.with_name(f'luciora-{version}-{suffix}.jar')
    if input_jar.resolve() == output_jar.resolve():
        raise RuntimeError('Native distribution must not overwrite the Java-only JAR.')
    output_jar.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.package-', dir=output_jar.parent) as directory:
        temporary = Path(directory) / output_jar.name
        with zipfile.ZipFile(input_jar) as source, zipfile.ZipFile(temporary, 'w', zipfile.ZIP_DEFLATED) as target:
            names = set()
            for item in source.infolist():
                if item.filename in names or item.filename.startswith(('natives/', 'META-INF/licenses/luciora-native/')):
                    raise RuntimeError(f'Duplicate/reserved JAR path: {item.filename}')
                if re.search(r'(?i)^META-INF/[^/]+\.(SF|RSA|DSA|EC)$', item.filename):
                    raise RuntimeError('Cannot merge native files into a signed JAR.')
                names.add(item.filename)
                target.writestr(item, source.read(item))
            if 'fabric.mod.json' not in names:
                raise RuntimeError('Input is not a Fabric mod JAR.')
            licenses = {}
            for platform, (snapshot, manifest) in sorted(snapshots.items()):
                prefix = f'natives/{platform}/'
                target.write(snapshot / 'native-manifest.json', prefix + 'native-manifest.json')
                for entry in manifest['files'] + manifest['companions']:
                    target.write(snapshot / entry['path'], prefix + entry['path'])
                for entry in manifest['licenses']:
                    name = 'META-INF/licenses/luciora-native/' + entry['path'].removeprefix('licenses/')
                    if name not in licenses:
                        target.write(snapshot / entry['path'], name)
                        licenses[name] = entry
                    elif licenses[name] != entry:
                        raise RuntimeError(f'Conflicting platform licenses at {name}')
        verify_package(temporary)
        os.replace(temporary, output_jar)
    print(f'Native mod: {output_jar}')


def verify_package(path):
    from shader_pack import (COMMON_SHADER_HEADERS, INPUT_INDEX_PATH, SRP_DEFAULT_PATH, SRP_PROGRAMS_PATH,
                             read_pack, verify_srp_default, verify_vanilla_inputs)

    with zipfile.ZipFile(path) as archive:
        names = archive.namelist()
        for header in RADRAY_SHADER_HEADERS:
            include = f'assets/radray/luciora/shaders/{header}.hlsli'
            if include not in names or not archive.read(include).strip():
                raise RuntimeError(f'Missing or empty packaged RadRay shader include: {header}')
        for header in COMMON_SHADER_HEADERS:
            include = f'assets/luciora/luciora/shaders/common/{header}.hlsli'
            if include not in names or not archive.read(include).strip():
                raise RuntimeError(f'Missing or empty packaged Luciora shader include: {header}')
        verify_vanilla_inputs(archive.read(INPUT_INDEX_PATH), archive.read(SRP_PROGRAMS_PATH))
        verify_srp_default(read_pack(archive.read(SRP_DEFAULT_PATH)), archive.read(SRP_PROGRAMS_PATH))
        for name in names:
            if name.endswith('.lcsp') and name != SRP_DEFAULT_PATH:
                read_pack(archive.read(name))
        if len(names) != len(set(names)) or 'fabric.mod.json' not in names:
            raise RuntimeError('Invalid or duplicate mod JAR entries.')
        if json.loads(archive.read('fabric.mod.json'))['id'] != 'luciora':
            raise RuntimeError('Input is not the Luciora mod.')
        platforms = {name.split('/')[1] for name in names if name.startswith('natives/') and name != 'natives/'}
        if not platforms or platforms - PLATFORMS.keys():
            raise RuntimeError(f'Unsupported or missing native platforms: {platforms}')
        locked = read_json(Path(__file__).resolve().parents[1] / 'native/radray.lock.json')['commit']
        payload_paths = set()
        for platform in platforms:
            prefix = f'natives/{platform}/'
            manifest_name = prefix + 'native-manifest.json'
            manifest = json.loads(archive.read(manifest_name))
            check_manifest(manifest)
            if manifest['platform'] != platform:
                raise RuntimeError(f'Native platform mismatch in {manifest_name}')
            check_distribution(manifest, locked)
            payload_paths.add(manifest_name)
            for entry in manifest['files'] + manifest['companions'] + manifest['licenses']:
                name = ('META-INF/licenses/luciora-native/' + entry['path'].removeprefix('licenses/')
                        if entry['path'].startswith('licenses/') else prefix + entry['path'])
                data = archive.read(name)
                if len(data) != entry['size'] or hashlib.sha256(data).hexdigest() != entry['sha256']:
                    raise RuntimeError(f'Packaged payload mismatch: {name}')
                payload_paths.add(name)
        unexpected = {name for name in names if not name.endswith('/') and name.startswith(('natives/', 'META-INF/licenses/luciora-native/'))} - payload_paths
        if unexpected:
            raise RuntimeError(f'Unlisted native payload: {sorted(unexpected)}')
    print(f'Package structure and hashes OK: {path.name}')


def build_vulkan_test_layer(root, radray, toolchain, environment):
    output = root / 'build/native/vulkan-surface-test' / toolchain
    output.mkdir(parents=True, exist_ok=True)
    headers = radray / 'third_party/Vulkan-Headers/include'
    library = output / HOST.shared_library_name('surface_test')
    platform_headers = radray / 'modules/core/include'
    source = root / 'native/tests/vulkan_surface_layer.cpp'
    if HOST.windows:
        compiler = 'clang-cl' if toolchain == 'clang-cl' else 'cl'
        command = [compiler, '/nologo', '/std:c++20', '/EHsc', '/MD', '/LD', '/I' + str(headers),
                   '/I' + str(platform_headers), str(source), '/link', '/OUT:' + str(library)]
    else:
        compiler = 'g++' if toolchain == 'gcc' else 'clang++'
        command = [compiler, '-std=c++20', '-fPIC', '-fvisibility=hidden', '-shared',
                   *(['-fno-gnu-unique'] if toolchain == 'gcc' else []),
                   '-I', str(headers), '-I', str(platform_headers), str(source), '-o', str(library)]
    run(command, output, environment)
    write_json(output / 'surface_test.json', {
        'file_format_version': '1.2.0',
        'layer': {'name': 'VK_LAYER_LUCIORA_surface_test', 'type': 'GLOBAL',
                  'library_path': str(library), 'api_version': '1.3.0',
                  'implementation_version': '1', 'description': 'Luciora surface test fixture'},
    })


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('configure', 'build', 'stage', 'package', 'verify', 'vulkan-test-layer', 'queue-gate'))
    parser.add_argument('--config', choices=('Debug', 'Release'), default='Debug')
    add_toolchain_option(parser)
    parser.add_argument('--parallel', type=int, default=8)
    parser.add_argument('--radray-source', type=Path)
    parser.add_argument('--profiler', action='store_true')
    parser.add_argument('--input-jar', type=Path)
    parser.add_argument('--output-jar', type=Path, help='Override the package path (defaults to a platform or universal JAR next to --input-jar)')
    parser.add_argument('--stage', action='append', type=Path, help='Release stage to package (repeat for multiple platforms)')
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    radray = (args.radray_source or root / 'external/RadRay').resolve()
    binary = root / 'build/native' / HOST.triplet(args.toolchain, args.config) / args.config
    if args.parallel < 1:
        parser.error('--parallel must be positive')
    if args.command == 'vulkan-test-layer':
        build_vulkan_test_layer(root, radray, args.toolchain, native_environment(args.toolchain))
    elif args.command == 'package':
        if args.input_jar is None:
            parser.error('package requires --input-jar')
        package_mod(root, args.toolchain, args.input_jar, args.output_jar, args.stage)
    elif args.command == 'verify':
        if args.input_jar is None:
            parser.error('verify requires --input-jar')
        verify_package(args.input_jar)
    else:
        environment = native_environment(args.toolchain)
        if args.command == 'configure':
            run(['cmake', '--preset', HOST.preset(args.toolchain, args.config), '-DRADRAY_SOURCE_DIR=' + str(radray),
                 '-DLUCIORA_ENABLE_PROFILER=' + ('ON' if args.profiler else 'OFF')], root / 'native', environment)
        elif args.command in ('build', 'queue-gate'):
            target = 'lucioraruntime' if args.command == 'build' else 'luciora_queue_gate'
            run(['cmake', '--build', str(binary), '--target', target, '--parallel', str(args.parallel)], root, environment)
        else:
            stage_native(root, binary, radray, args.toolchain, args.config, environment)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.CalledProcessError, zipfile.BadZipFile) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
