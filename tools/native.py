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

from dependencies import check_source, load_lock, resolve_source_dir, sdk_dir
from host_platform import HOST, PLATFORMS, add_toolchain_option, native_environment, run

ABI_VERSION = 12
ABI_INFO_SIZE = 76
PACKAGE_HASHES = 'META-INF/luciora-native-hashes.json'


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


def native_build_dir(root, args, *, rhi):
    # Scene-only tasks must not reconfigure the full project's SDKs or tests.
    variant = args.config + ('-profiler' if args.profiler else '') + ('' if rhi else '-scene')
    return root / 'build/cmake' / HOST.triplet(args.toolchain) / variant


def configure_native(root, args, environment, *, rhi):
    binary = native_build_dir(root, args, rhi=rhi)
    command = ['cmake', '--preset', HOST.preset(args.toolchain, args.config), '-B', str(binary),
               '-DLUCIORA_BUILD_RHI=' + ('ON' if rhi else 'OFF'),
               '-DLUCIORA_ENABLE_PROFILER=' + ('ON' if args.profiler else 'OFF')]
    if rhi:
        command.append('-DLUCIORA_RADRAY_SOURCE_DIR=' + resolve_source_dir(root, 'radray').as_posix())
    run(command, root, environment)
    return binary


def build_runtime(root, args, env):
    radray = resolve_source_dir(root, 'radray')
    check_source(radray, load_lock(root)['radray']['commit'])
    base = sdk_dir(root, args)
    binary = configure_native(root, args, env, rhi=True)
    run(['cmake', '--build', str(binary), '--parallel', str(args.parallel)], root, env)
    run(['ctest', '--test-dir', str(binary), '--output-on-failure', '--no-tests=error'], root, env)

    output = binary / 'rhi/bin'
    manifest = read_json(output / 'native-build.json')
    luisa = base / ('luisa-' + manifest['luisaCommit'])
    stage = base / 'host/bin'
    notices = stage / 'licenses'
    shutil.copytree(luisa / 'licenses', notices, dirs_exist_ok=True)
    shutil.copyfile(radray / 'LICENSE', notices / 'RadRay.txt')
    for name in (HOST.runtime_library_name, *HOST.compiler_companions, 'native-build.json'):
        shutil.copyfile(output / name, stage / name)
    manifest['files'] = [file_entry(stage, stage / HOST.runtime_library_name)]
    manifest['companions'] = [file_entry(stage, stage / name) for name in HOST.compiler_companions]
    write_json(stage / 'native-manifest.json', manifest)


def checked_dependencies(dll, environment, config):
    if HOST.windows:
        exports = run(['dumpbin', '/nologo', '/exports', str(dll)], dll.parent, environment, True).stdout
        actual = set(re.findall(r'^\s*\d+\s+[0-9A-F]+\s+[0-9A-F]+\s+(\S+)', exports, re.MULTILINE | re.IGNORECASE))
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
    expected = {'luciora_get_abi_version', 'luciora_query_abi', 'luciora_create_scene_sink', 'luciora_destroy_scene_sink',
                'luciora_register_resource', 'luciora_unregister_resource', 'luciora_set_material_table', 'luciora_upsert_rigid_mesh', 'luciora_remove_rigid_mesh',
                'luciora_submit_scene_frame', 'luciora_query_scene_stats'}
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
    system = {'kernel32.dll', 'kernelbase.dll', 'ntdll.dll'}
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


def check_manifest(manifest):
    if not isinstance(manifest, dict) or not isinstance(manifest.get('platform'), str):
        raise RuntimeError('Invalid native manifest.')
    platform = PLATFORMS.get(manifest['platform'])
    versions = {'schemaVersion': 4, 'abiVersion': ABI_VERSION, 'abiInfoSize': ABI_INFO_SIZE}
    if (platform is None or any(type(manifest.get(k)) is not int or manifest[k] != v for k, v in versions.items())
            or manifest.get('configuration') not in ('Debug', 'Release')
            or manifest.get('crt') != platform.crt(manifest['configuration'])
            or not isinstance(manifest.get('profilerEnabled'), bool)
            or not isinstance(manifest.get('toolchain'), str) or not manifest['toolchain'].strip()):
        raise RuntimeError('Unsupported native manifest.')
    if not isinstance(manifest.get('buildId'), str) or not re.fullmatch('[0-9a-f]{64}', manifest['buildId']):
        raise RuntimeError('Invalid native build ID.')
    allowed = set(versions) | {'platform', 'configuration', 'crt', 'toolchain', 'buildId', 'profilerEnabled',
                               'files', 'licenses', 'systemDependencies'}
    if manifest.keys() - allowed:
        raise RuntimeError('Unexpected native manifest keys.')
    seen = set()
    for group in ('files', 'licenses'):
        entries = manifest.get(group)
        if not isinstance(entries, list) or not entries:
            raise RuntimeError(f'Missing native {group}.')
        for entry in entries:
            if not isinstance(entry, dict):
                raise RuntimeError(f'Invalid native {group} entry.')
            path = entry.get('path')
            if (not isinstance(path, str) or not re.fullmatch(r'[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*', path)
                    or path.startswith('.') or '/.' in path or path.casefold() in seen
                    or type(entry.get('size')) is not int or not 0 < entry['size'] <= 1024**3
                    or not isinstance(entry.get('sha256'), str) or not re.fullmatch('[0-9a-f]{64}', entry['sha256'])):
                raise RuntimeError(f'Invalid or repeated native payload file: {path!r}')
            seen.add(path.casefold())
    if [entry['path'] for entry in manifest['files']] != [platform.scene_library_name]:
        raise RuntimeError(f'Expected {platform.scene_library_name} as the scene library.')
    if [entry['path'] for entry in manifest['licenses']] != ['licenses/LICENSE']:
        raise RuntimeError('Expected the Luciora LICENSE.')


def verify_snapshot(snapshot):
    manifest = read_json(snapshot / 'native-manifest.json')
    check_manifest(manifest)
    for entry in manifest['files'] + manifest['licenses']:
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


def stage_native(root, binary, toolchain, config, environment):
    metadata = read_json(binary / 'bin/native-build.json')
    dll = binary / 'bin' / HOST.scene_library_name
    compiler_id = {'gcc': 'GNU', 'clang': 'Clang', 'clang-cl': 'Clang', 'msvc': 'MSVC'}[toolchain]
    if (metadata.get('platform') != HOST.id
            or metadata.get('configuration') != config or not metadata['toolchain'].startswith(compiler_id + '-')):
        raise RuntimeError('Native source identity changed; configure and build before staging.')
    dependencies = checked_dependencies(dll, environment, config)
    stage = native_stage_dir(root, toolchain, config)
    stage.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.stage-', dir=stage) as directory:
        temporary = Path(directory)
        shutil.copyfile(dll, temporary / dll.name)
        metadata['files'] = [file_entry(temporary, temporary / dll.name)]
        license_file = temporary / 'licenses/LICENSE'
        license_file.parent.mkdir()
        license_file.write_bytes(license_bytes(root / 'LICENSE'))
        metadata['licenses'] = [file_entry(temporary, license_file)]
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


def check_distribution(manifest):
    if manifest['configuration'] != 'Release' or manifest.get('profilerEnabled') is not False:
        raise RuntimeError('Distribution requires a clean Release native build without profiler instrumentation.')


def rhi_payload(manifest, platform):
    host = PLATFORMS[platform]
    expected_keys = {
        'schemaVersion', 'platform', 'abiVersion', 'abiInfoSize', 'buildId',
        'radrayCommit', 'luisaCommit', 'radrayDirty', 'configuration', 'crt',
        'profilerEnabled', 'toolchain', 'files', 'companions',
    }
    if not isinstance(manifest, dict) or manifest.keys() != expected_keys:
        raise RuntimeError('Unexpected RHI manifest keys')
    check_distribution(manifest)
    if (manifest['schemaVersion'] != 3 or manifest['abiVersion'] != 79 or manifest['abiInfoSize'] != 248
            or manifest['platform'] != platform or manifest['crt'] != host.crt('Release')
            or manifest['radrayDirty'] is not False
            or not isinstance(manifest['toolchain'], str) or not manifest['toolchain'].strip()
            or not re.fullmatch('[0-9a-f]{64}', manifest['buildId'])
            or not all(re.fullmatch('[0-9a-f]{40}', manifest[key]) for key in ('luisaCommit', 'radrayCommit'))):
        raise RuntimeError('Incompatible RHI build')
    entries = manifest['files'] + manifest['companions']
    if (len(manifest['files']) != 1 or [entry['path'] for entry in entries] != [host.runtime_library_name, *host.compiler_companions]
            or any(not isinstance(entry.get('size'), int) or entry['size'] <= 0
                   or not re.fullmatch('[0-9a-f]{64}', entry.get('sha256', '')) for entry in entries)):
        raise RuntimeError('Unexpected RHI payload')
    return entries


def package_mod(root, toolchain, input_jar, output_jar=None, stages=None, rhi_stage=None):
    snapshots = {}
    for stage in stages or [native_stage_dir(root, toolchain, 'Release')]:
        snapshot = current_snapshot(stage)
        manifest = verify_snapshot(snapshot)
        check_distribution(manifest)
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
            hashes = {}
            for item in source.infolist():
                if item.filename in names or item.filename == PACKAGE_HASHES or item.filename.startswith(('natives/', 'rhi/', 'META-INF/licenses/luciora-native/')):
                    raise RuntimeError(f'Duplicate/reserved JAR path: {item.filename}')
                if re.search(r'(?i)^META-INF/[^/]+\.(SF|RSA|DSA|EC)$', item.filename):
                    raise RuntimeError('Cannot merge native files into a signed JAR.')
                names.add(item.filename)
                data = source.read(item)
                if item.filename == 'fabric.mod.json':
                    hashes[item.filename] = hashlib.sha256(data).hexdigest()
                target.writestr(item, data)
            if 'fabric.mod.json' not in names:
                raise RuntimeError('Input is not a Fabric mod JAR.')
            licenses = {}
            rhi_data = None
            rhi_platform = None
            if rhi_stage:
                rhi_data = read_json(rhi_stage / 'native-manifest.json')
                rhi_platform = rhi_data['platform']
                if rhi_platform not in snapshots:
                    raise RuntimeError('RHI and scene platforms must match')
                for dependency, pin in load_lock(root).items():
                    if rhi_data[dependency + 'Commit'] != pin['commit']:
                        raise RuntimeError(f'Unexpected {dependency} revision')
                rhi_payload(rhi_data, rhi_platform)
            for platform, (snapshot, manifest) in sorted(snapshots.items()):
                prefix = f'natives/{platform}/'
                unified = {
                    'schemaVersion': 5,
                    'platform': platform,
                    'configuration': manifest['configuration'],
                    'crt': manifest['crt'],
                    'profilerEnabled': manifest['profilerEnabled'],
                    'scene': manifest,
                }
                for entry in manifest['files']:
                    target.write(snapshot / entry['path'], prefix + entry['path'])
                for entry in manifest['licenses']:
                    name = 'META-INF/licenses/luciora-native/' + entry['path'].removeprefix('licenses/')
                    if name not in licenses:
                        target.write(snapshot / entry['path'], name)
                        licenses[name] = entry
                    elif licenses[name] != entry:
                        raise RuntimeError(f'Conflicting platform licenses at {name}')
                if rhi_data is not None and rhi_platform == platform:
                    for entry in rhi_payload(rhi_data, platform):
                        target.write(rhi_stage / entry['path'], prefix + entry['path'])
                    unified['runtime'] = rhi_data
                    notices = sorted((rhi_stage / 'licenses').glob('*.txt'))
                    if not notices:
                        raise RuntimeError('Missing RHI licenses')
                    for notice in notices:
                        name = 'META-INF/licenses/luciora-native/rhi/' + notice.name
                        target.write(notice, name)
                        hashes[name] = digest(notice)
                encoded = (json.dumps(unified, ensure_ascii=False, indent=2) + '\n').encode('utf-8')
                target.writestr(prefix + 'native-manifest.json', encoded)
                hashes[prefix + 'native-manifest.json'] = hashlib.sha256(encoded).hexdigest()
            target.writestr(PACKAGE_HASHES, json.dumps(hashes, sort_keys=True) + '\n')
        verify_package(temporary)
        os.replace(temporary, output_jar)
    print(f'Native mod: {output_jar}')


def verify_package(path):
    with zipfile.ZipFile(path) as archive:
        names = archive.namelist()
        if len(names) != len(set(names)) or 'fabric.mod.json' not in names or PACKAGE_HASHES not in names:
            raise RuntimeError('Missing or duplicate mod JAR entries.')
        if any(name.startswith(('net/caffeinemc/', 'assets/sodium/', 'sodium.')) or name.endswith('.jar') for name in names):
            raise RuntimeError('Unexpected bundled optional mod or nested JAR.')
        fabric = archive.read('fabric.mod.json')
        mod = json.loads(fabric)
        client = 'dev.luciora.client.LucioraClientMod'
        if (not isinstance(mod, dict) or mod.get('schemaVersion') != 1 or mod.get('id') != 'luciora'
                or mod.get('environment') != 'client' or not isinstance(mod.get('version'), str) or not mod['version'].strip()
                or not isinstance(mod.get('entrypoints'), dict) or mod['entrypoints'].get('client') != [client]
                or client.replace('.', '/') + '.class' not in names
                or any(name.startswith(('dev/luciora/harness/', 'luciora-harness.')) for name in names)):
            raise RuntimeError('Expected the Luciora client mod without its development harness.')
        hashes = {'fabric.mod.json': hashlib.sha256(fabric).hexdigest()}
        platforms = {name.split('/')[1] for name in names if name.startswith('natives/') and name != 'natives/'}
        if not platforms or platforms - PLATFORMS.keys():
            raise RuntimeError(f'Unsupported or missing native platforms: {platforms}')
        payload_paths = set()
        for platform in platforms:
            prefix = f'natives/{platform}/'
            manifest_name = prefix + 'native-manifest.json'
            if manifest_name not in names:
                raise RuntimeError(f'Missing {manifest_name}')
            data = archive.read(manifest_name)
            hashes[manifest_name] = hashlib.sha256(data).hexdigest()
            unified = json.loads(data)
            if (not isinstance(unified, dict) or type(unified.get('schemaVersion')) is not int or unified['schemaVersion'] != 5
                    or unified.get('platform') != platform or unified.get('configuration') != 'Release'
                    or unified.get('crt') != PLATFORMS[platform].crt('Release')
                    or unified.get('profilerEnabled') is not False
                    or unified.keys() - {'schemaVersion', 'platform', 'configuration', 'crt', 'profilerEnabled', 'scene', 'runtime'}
                    or not isinstance(unified.get('scene'), dict)):
                raise RuntimeError(f'Invalid packaged manifest: {manifest_name}')
            manifest = unified['scene']
            check_manifest(manifest)
            if manifest['platform'] != platform:
                raise RuntimeError(f'Native platform mismatch in {manifest_name}')
            check_distribution(manifest)
            payload_paths.add(manifest_name)
            for entry in manifest['files'] + manifest['licenses']:
                name = ('META-INF/licenses/luciora-native/' + entry['path'].removeprefix('licenses/')
                        if entry['path'].startswith('licenses/') else prefix + entry['path'])
                if name not in names:
                    raise RuntimeError(f'Missing packaged payload: {name}')
                data = archive.read(name)
                if len(data) != entry['size'] or hashlib.sha256(data).hexdigest() != entry['sha256']:
                    raise RuntimeError(f'Packaged payload mismatch: {name}')
                payload_paths.add(name)
            if 'runtime' in unified:
                runtime = unified['runtime']
                if not isinstance(runtime, dict):
                    raise RuntimeError(f'Invalid runtime entry in {manifest_name}')
                for entry in rhi_payload(runtime, platform):
                    name = prefix + entry['path']
                    if name not in names:
                        raise RuntimeError(f'Missing {name}')
                    data = archive.read(name)
                    if len(data) != entry['size'] or hashlib.sha256(data).hexdigest() != entry['sha256']:
                        raise RuntimeError(f'Packaged RHI payload mismatch: {name}')
                    payload_paths.add(name)
                notices = [name for name in names if re.fullmatch(r'META-INF/licenses/luciora-native/rhi/[A-Za-z0-9_.-]+[.]txt', name)]
                if not notices:
                    raise RuntimeError('Missing packaged RHI licenses')
                for name in notices:
                    payload_paths.add(name)
                    hashes[name] = hashlib.sha256(archive.read(name)).hexdigest()
        if json.loads(archive.read(PACKAGE_HASHES)) != hashes:
            raise RuntimeError('Packaged metadata hash mismatch.')
        unexpected = {name for name in names if not name.endswith('/') and name.startswith(('natives/', 'rhi/', 'META-INF/licenses/luciora-native/'))} - payload_paths
        if unexpected:
            raise RuntimeError(f'Unlisted native payload: {sorted(unexpected)}')
    print(f'Package structure and hashes OK: {path.name}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('configure', 'build', 'build-rhi', 'stage', 'package', 'verify'))
    parser.add_argument('--config', choices=('Debug', 'Release'), default='Debug')
    add_toolchain_option(parser)
    parser.add_argument('--parallel', type=int, default=8)
    parser.add_argument('--profiler', action='store_true')
    parser.add_argument('--input-jar', type=Path)
    parser.add_argument('--output-jar', type=Path, help='Override the package path (defaults to a platform or universal JAR next to --input-jar)')
    parser.add_argument('--rhi-stage', type=Path, help='Optional verified Release RHI host/bin')
    parser.add_argument('--stage', action='append', type=Path, help='Release stage to package (repeat for multiple platforms)')
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    if args.parallel < 1:
        parser.error('--parallel must be positive')
    if args.command == 'package':
        if args.input_jar is None:
            parser.error('package requires --input-jar')
        rhi = args.rhi_stage
        if not rhi and not args.stage:
            candidate = root / 'build/rhi' / HOST.triplet(args.toolchain) / 'Release/host/bin'
            if (candidate / 'native-manifest.json').is_file():
                rhi = candidate
        package_mod(root, args.toolchain, args.input_jar, args.output_jar, args.stage, rhi)
    elif args.command == 'verify':
        if args.input_jar is None:
            parser.error('verify requires --input-jar')
        verify_package(args.input_jar)
    elif args.command == 'build-rhi':
        build_runtime(root, args, native_environment(args.toolchain))
    else:
        environment = native_environment(args.toolchain)
        binary = native_build_dir(root, args, rhi=False)
        if args.command == 'configure':
            configure_native(root, args, environment, rhi=False)
        elif args.command == 'build':
            run(['cmake', '--build', str(binary), '--target', 'luciora-scene', '--parallel', str(args.parallel)], root, environment)
        else:
            stage_native(root, binary / 'native', args.toolchain, args.config, environment)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.CalledProcessError, zipfile.BadZipFile) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
