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
from host_platform import (HOST, PLATFORMS, add_toolchain_option, classify_shared_dependencies,
                           default_parallel, inspect_exports, native_environment, run)

SCHEMA_VERSION = 6
SCENE_ABI_VERSION = 12
SCENE_ABI_INFO_SIZE = 76
GPU_ABI_VERSION = 82
GPU_ABI_INFO_SIZE = 248
PACKAGE_HASHES = 'META-INF/luciora-native-hashes.json'
SCENE_EXPORTS = frozenset({
    'luciora_get_abi_version', 'luciora_query_abi', 'luciora_create_scene_sink', 'luciora_destroy_scene_sink',
    'luciora_register_resource', 'luciora_unregister_resource', 'luciora_set_material_table',
    'luciora_upsert_rigid_mesh', 'luciora_remove_rigid_mesh', 'luciora_submit_scene_frame',
    'luciora_query_scene_stats',
})
RUNTIME_SYSTEM_ALLOWLIST = (
    'dxgi.dll', 'd3d12.dll', 'vulkan-1.dll', 'user32.dll', 'gdi32.dll', 'ole32.dll', 'oleaut32.dll',
    'shell32.dll', 'advapi32.dll', 'bcrypt.dll', 'cfgmgr32.dll', 'dbghelp.dll', 'ws2_32.dll',
    'version.dll', 'setupapi.dll', 'shlwapi.dll', 'psapi.dll',
) if HOST.windows else (
    'libX11.so.6', 'libwayland-client.so.0', 'libvulkan.so.1',
)
COMPANION_SYSTEM_ALLOWLIST = (
    'advapi32.dll', 'bcrypt.dll', 'dbghelp.dll', 'ole32.dll', 'shell32.dll', 'user32.dll',
    'ws2_32.dll', 'psapi.dll', 'shlwapi.dll', 'version.dll', 'rpcrt4.dll',
) if HOST.windows else (
    'libuuid.so.1',
)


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


def native_stage_dir(root, toolchain, config, profiler=False):
    variant = config + ('-profiler' if profiler else '')
    return root / 'build/native/stage' / HOST.id / toolchain / variant


def native_build_dir(root, args, *, rhi):
    # Scene-only tasks must not reconfigure the full project's SDKs or tests.
    variant = args.config + ('-profiler' if args.profiler else '') + ('' if rhi else '-scene')
    return root / 'build/cmake' / HOST.triplet(args.toolchain) / variant


def configure_native(root, args, environment, *, rhi):
    binary = native_build_dir(root, args, rhi=rhi)
    command = ['cmake', '--preset', HOST.preset(args.toolchain, args.config), '-B', str(binary),
               '-DLUCIORA_BUILD_RHI=' + ('ON' if rhi else 'OFF'),
               '-DLUCIORA_ENABLE_PROFILER=' + ('ON' if args.profiler else 'OFF')]
    run(command, root, environment)
    return binary


def checked_scene_dependencies(dll, environment, config):
    actual = inspect_exports(dll, environment)
    if actual != SCENE_EXPORTS:
        raise RuntimeError(f'ABI {SCENE_ABI_VERSION} export mismatch: missing={sorted(SCENE_EXPORTS - actual)}, extra={sorted(actual - SCENE_EXPORTS)}')
    return classify_shared_dependencies(dll, environment, config)


def checked_runtime_dependencies(output, library_name, companion_names, environment, config):
    runtime_dll = output / library_name
    exports = inspect_exports(runtime_dll, environment)
    if not exports or any(not name.startswith('luciora_gpu_') for name in exports):
        bad = sorted(name for name in exports if not name.startswith('luciora_gpu_'))
        raise RuntimeError(f'Runtime export violation in {library_name}: unexpected={bad}')
    deps = set(classify_shared_dependencies(runtime_dll, environment, config,
                                            allowed_local=companion_names,
                                            allowed_system=RUNTIME_SYSTEM_ALLOWLIST))
    for index, name in enumerate(companion_names):
        path = output / name
        if not path.is_file():
            raise RuntimeError(f'Missing companion library: {path}')
        if not HOST.windows:
            inspect_exports(path, environment)
        # Companions may only depend on earlier companions in load order plus system/CRT libraries.
        allowed_prev = companion_names[:index]
        extra = RUNTIME_SYSTEM_ALLOWLIST if name == HOST.luisa_adapter_library_name else COMPANION_SYSTEM_ALLOWLIST
        deps.update(classify_shared_dependencies(path, environment, config,
                                                 allowed_local=allowed_prev,
                                                 allowed_system=extra))
    local_lower = {name.lower() for name in companion_names}
    return sorted(name for name in deps if name.lower() not in local_lower)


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


def _validate_entry(entry, seen, group):
    if not isinstance(entry, dict) or set(entry.keys()) != {'path', 'size', 'sha256'}:
        raise RuntimeError(f'Invalid native {group} entry.')
    path = entry.get('path')
    if (not isinstance(path, str) or not re.fullmatch(r'[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)*', path)
            or path.startswith('.') or '/.' in path or path.casefold() in seen
            or type(entry.get('size')) is not int or not 0 < entry['size'] <= 1024**3
            or not isinstance(entry.get('sha256'), str) or not re.fullmatch('[0-9a-f]{64}', entry['sha256'])):
        raise RuntimeError(f'Invalid or repeated native payload file: {path!r}')
    seen.add(path.casefold())
    return path


def _validate_string_list(value, field):
    if not isinstance(value, list) or any(not isinstance(item, str) or not item.strip() for item in value):
        raise RuntimeError(f'Invalid native {field}.')


def check_manifest(manifest, *, require_distribution=False):
    allowed_top = {'schemaVersion', 'platform', 'configuration', 'crt', 'toolchain',
                   'profilerEnabled', 'licenses', 'components'}
    if not isinstance(manifest, dict) or manifest.keys() != allowed_top:
        raise RuntimeError('Invalid or unexpected native manifest keys.')
    if type(manifest.get('schemaVersion')) is not int or manifest['schemaVersion'] != SCHEMA_VERSION:
        raise RuntimeError('Unsupported native manifest schema version.')
    platform = PLATFORMS.get(manifest.get('platform'))
    if (platform is None
            or manifest.get('configuration') not in ('Debug', 'Release')
            or manifest.get('crt') != platform.crt(manifest['configuration'])
            or not isinstance(manifest.get('profilerEnabled'), bool)
            or not isinstance(manifest.get('toolchain'), str) or not manifest['toolchain'].strip()):
        raise RuntimeError('Unsupported native manifest build identity.')
    if require_distribution:
        check_distribution(manifest)

    seen = set()
    licenses = manifest.get('licenses')
    if not isinstance(licenses, list) or not licenses:
        raise RuntimeError('Missing native licenses.')
    license_paths = [_validate_entry(entry, seen, 'licenses') for entry in licenses]
    if 'licenses/LICENSE' not in license_paths:
        raise RuntimeError('Expected the Luciora LICENSE.')

    components = manifest.get('components')
    if not isinstance(components, dict) or 'scene' not in components or set(components.keys()) - {'scene', 'runtime'}:
        raise RuntimeError('Invalid native manifest components.')

    scene = components['scene']
    scene_keys = {'abiVersion', 'abiInfoSize', 'buildId', 'library', 'companions', 'systemDependencies'}
    if (not isinstance(scene, dict) or scene.keys() != scene_keys
            or type(scene.get('abiVersion')) is not int or scene['abiVersion'] != SCENE_ABI_VERSION
            or type(scene.get('abiInfoSize')) is not int or scene['abiInfoSize'] != SCENE_ABI_INFO_SIZE
            or not isinstance(scene.get('buildId'), str) or not re.fullmatch('[0-9a-f]{64}', scene['buildId'])):
        raise RuntimeError('Invalid scene component metadata.')
    if _validate_entry(scene['library'], seen, 'scene.library') != platform.scene_library_name:
        raise RuntimeError(f'Expected {platform.scene_library_name} as the scene library.')
    if not isinstance(scene['companions'], list) or scene['companions']:
        raise RuntimeError('Scene component must not list companion libraries.')
    _validate_string_list(scene['systemDependencies'], 'scene.systemDependencies')

    if 'runtime' in components:
        runtime = components['runtime']
        runtime_keys = {'abiVersion', 'abiInfoSize', 'buildId', 'library', 'companions',
                        'systemDependencies', 'dependencies'}
        if (not isinstance(runtime, dict) or runtime.keys() != runtime_keys
                or type(runtime.get('abiVersion')) is not int or runtime['abiVersion'] != GPU_ABI_VERSION
                or type(runtime.get('abiInfoSize')) is not int or runtime['abiInfoSize'] != GPU_ABI_INFO_SIZE
                or not isinstance(runtime.get('buildId'), str) or not re.fullmatch('[0-9a-f]{64}', runtime['buildId'])):
            raise RuntimeError('Invalid runtime component metadata.')
        if _validate_entry(runtime['library'], seen, 'runtime.library') != platform.runtime_library_name:
            raise RuntimeError(f'Expected {platform.runtime_library_name} as the runtime library.')
        companions = runtime['companions']
        if not isinstance(companions, list) or not companions:
            raise RuntimeError('Runtime component requires ordered companion libraries.')
        companion_paths = [_validate_entry(entry, seen, 'runtime.companions') for entry in companions]
        if any('/' in path or not path.endswith(platform.shared_suffix) for path in companion_paths):
            raise RuntimeError('Runtime companions must be flat shared library filenames.')
        if companion_paths[-1] != platform.luisa_adapter_library_name:
            raise RuntimeError(f'Runtime companions must end with {platform.luisa_adapter_library_name}.')
        _validate_string_list(runtime['systemDependencies'], 'runtime.systemDependencies')
        deps = runtime['dependencies']
        if (not isinstance(deps, dict) or set(deps.keys()) != {'radray', 'luisa'}
                or not isinstance(deps['radray'], dict) or set(deps['radray'].keys()) != {'commit', 'dirty'}
                or not isinstance(deps['radray']['commit'], str) or not re.fullmatch('[0-9a-f]{40}', deps['radray']['commit'])
                or not isinstance(deps['radray']['dirty'], bool)
                or not isinstance(deps['luisa'], dict) or set(deps['luisa'].keys()) != {'commit'}
                or not isinstance(deps['luisa']['commit'], str) or not re.fullmatch('[0-9a-f]{40}', deps['luisa']['commit'])):
            raise RuntimeError('Invalid runtime dependency lock metadata.')
        if require_distribution and deps['radray']['dirty']:
            raise RuntimeError('Distribution requires a clean RadRay build.')
        if not any(re.fullmatch(r'licenses/rhi/[A-Za-z0-9_.-]+\.txt', path) for path in license_paths):
            raise RuntimeError('Missing runtime license notices under licenses/rhi/.')


def manifest_entries(manifest):
    entries = list(manifest['licenses'])
    for name in ('scene', 'runtime'):
        component = manifest['components'].get(name)
        if component is not None:
            entries.extend(component['companions'])
            entries.append(component['library'])
    return entries


def verify_snapshot(snapshot):
    manifest = read_json(snapshot / 'native-manifest.json')
    check_manifest(manifest)
    for entry in manifest_entries(manifest):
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


def _check_build_metadata(metadata, toolchain, config, profiler):
    compiler_id = {'gcc': 'GNU', 'clang': 'Clang', 'clang-cl': 'Clang', 'msvc': 'MSVC'}[toolchain]
    if (metadata.get('schemaVersion') != SCHEMA_VERSION
            or metadata.get('platform') != HOST.id
            or metadata.get('configuration') != config
            or metadata.get('profilerEnabled') is not bool(profiler)
            or not metadata.get('toolchain', '').startswith(compiler_id + '-')):
        raise RuntimeError('Native source identity changed; configure and build before staging.')


def _publish_snapshot(stage, temporary, manifest):
    write_json(temporary / 'native-manifest.json', manifest)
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
    return destination


def _can_preserve_runtime(stage, scene_meta, metadata, expected_license):
    pointer_path = stage / 'current.json'
    if not pointer_path.is_file():
        return None, None
    try:
        snapshot = current_snapshot(stage)
        existing = verify_snapshot(snapshot)
    except (OSError, ValueError, RuntimeError):
        return None, None
    if 'runtime' not in existing['components']:
        return None, None
    existing_scene = existing['components']['scene']
    if (existing['platform'] != metadata['platform']
            or existing['configuration'] != metadata['configuration']
            or existing['crt'] != metadata['crt']
            or existing['toolchain'] != metadata['toolchain']
            or existing['profilerEnabled'] != metadata['profilerEnabled']):
        return None, 'build identity changed'
    if (existing_scene['abiVersion'] != scene_meta['abiVersion']
            or existing_scene['abiInfoSize'] != scene_meta['abiInfoSize']
            or existing_scene['buildId'] != scene_meta['buildId']):
        return None, 'scene component changed'
    expected_size = len(expected_license)
    expected_sha = hashlib.sha256(expected_license).hexdigest()
    license_entry = next((entry for entry in existing['licenses'] if entry['path'] == 'licenses/LICENSE'), None)
    if license_entry is None or license_entry['size'] != expected_size or license_entry['sha256'] != expected_sha:
        return None, 'LICENSE changed'
    return snapshot, None


def stage_native(root, binary, toolchain, config, profiler, environment):
    output = binary / 'bin'
    metadata = read_json(output / 'native-build.json')
    _check_build_metadata(metadata, toolchain, config, profiler)
    scene_meta = metadata['components']['scene']
    stage = native_stage_dir(root, toolchain, config, profiler)
    expected_license = license_bytes(root / 'LICENSE')
    preserved, downgrade_reason = _can_preserve_runtime(stage, scene_meta, metadata, expected_license)
    if preserved is not None:
        print(f'Native snapshot preserved (scene + runtime): {preserved}')
        return
    if downgrade_reason is not None:
        print(f'warning: replacing staged scene+runtime snapshot with scene-only ({downgrade_reason}); '
              f'run rhiBuild{config} to restore components.runtime', file=sys.stderr)
    dll = output / scene_meta['libraryName']
    dependencies = checked_scene_dependencies(dll, environment, config)
    stage.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.stage-', dir=stage) as directory:
        temporary = Path(directory)
        shutil.copyfile(dll, temporary / dll.name)
        license_file = temporary / 'licenses/LICENSE'
        license_file.parent.mkdir()
        license_file.write_bytes(expected_license)
        manifest = {
            'schemaVersion': SCHEMA_VERSION,
            'platform': metadata['platform'],
            'configuration': metadata['configuration'],
            'crt': metadata['crt'],
            'toolchain': metadata['toolchain'],
            'profilerEnabled': metadata['profilerEnabled'],
            'licenses': [file_entry(temporary, license_file)],
            'components': {
                'scene': {
                    'abiVersion': scene_meta['abiVersion'],
                    'abiInfoSize': scene_meta['abiInfoSize'],
                    'buildId': scene_meta['buildId'],
                    'library': file_entry(temporary, temporary / dll.name),
                    'companions': [],
                    'systemDependencies': dependencies,
                },
            },
        }
        destination = _publish_snapshot(stage, temporary, manifest)
    print(f'Native snapshot: {destination}')


def build_runtime(root, args, environment):
    lock = load_lock(root)
    for name, entry in lock.items():
        check_source(resolve_source_dir(root, name), entry['commit'])
    base = sdk_dir(root, args)
    binary = configure_native(root, args, environment, rhi=True)
    run(['cmake', '--build', str(binary), '--parallel', str(args.parallel)], root, environment)
    run(['ctest', '--test-dir', str(binary), '--output-on-failure', '--no-tests=error'], root, environment)

    output = binary / 'native/bin'
    metadata = read_json(output / 'native-build.json')
    _check_build_metadata(metadata, args.toolchain, args.config, args.profiler)
    scene_meta = metadata['components']['scene']
    runtime_meta = metadata['components']['runtime']
    radray_commit = runtime_meta['dependencies']['radray']['commit']
    luisa_commit = runtime_meta['dependencies']['luisa']['commit']
    if radray_commit != lock['radray']['commit'] or luisa_commit != lock['luisa']['commit']:
        raise RuntimeError('Built runtime dependencies do not match dependencies.lock.json.')

    scene_deps = checked_scene_dependencies(output / scene_meta['libraryName'], environment, args.config)
    runtime_deps = checked_runtime_dependencies(
        output, runtime_meta['libraryName'], runtime_meta['companionNames'], environment, args.config)

    luisa_licenses = base / ('luisa-' + luisa_commit) / 'licenses'
    radray_license = base / ('gpu-' + radray_commit) / 'share/licenses/RadRay/LICENSE'
    if not luisa_licenses.is_dir() or not radray_license.is_file():
        raise RuntimeError(f'Missing installed SDK licenses under {base}.')

    stage = native_stage_dir(root, args.toolchain, args.config, args.profiler)
    stage.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.stage-', dir=stage) as directory:
        temporary = Path(directory)
        scene_dst = temporary / scene_meta['libraryName']
        shutil.copyfile(output / scene_meta['libraryName'], scene_dst)
        runtime_dst = temporary / runtime_meta['libraryName']
        shutil.copyfile(output / runtime_meta['libraryName'], runtime_dst)
        companions = []
        for name in runtime_meta['companionNames']:
            dst = temporary / name
            shutil.copyfile(output / name, dst)
            companions.append(file_entry(temporary, dst))

        licenses_dir = temporary / 'licenses'
        rhi_licenses_dir = licenses_dir / 'rhi'
        rhi_licenses_dir.mkdir(parents=True)
        root_license = licenses_dir / 'LICENSE'
        root_license.write_bytes(license_bytes(root / 'LICENSE'))
        license_files = [root_license]
        for notice in sorted(luisa_licenses.glob('*.txt')):
            dst = rhi_licenses_dir / notice.name
            dst.write_bytes(notice.read_bytes())
            license_files.append(dst)
        radray_dst = rhi_licenses_dir / 'RadRay.txt'
        radray_dst.write_bytes(radray_license.read_bytes())
        license_files.append(radray_dst)
        license_files.sort(key=lambda p: p.relative_to(temporary).as_posix())

        manifest = {
            'schemaVersion': SCHEMA_VERSION,
            'platform': metadata['platform'],
            'configuration': metadata['configuration'],
            'crt': metadata['crt'],
            'toolchain': metadata['toolchain'],
            'profilerEnabled': metadata['profilerEnabled'],
            'licenses': [file_entry(temporary, path) for path in license_files],
            'components': {
                'scene': {
                    'abiVersion': scene_meta['abiVersion'],
                    'abiInfoSize': scene_meta['abiInfoSize'],
                    'buildId': scene_meta['buildId'],
                    'library': file_entry(temporary, scene_dst),
                    'companions': [],
                    'systemDependencies': scene_deps,
                },
                'runtime': {
                    'abiVersion': runtime_meta['abiVersion'],
                    'abiInfoSize': runtime_meta['abiInfoSize'],
                    'buildId': runtime_meta['buildId'],
                    'library': file_entry(temporary, runtime_dst),
                    'companions': companions,
                    'systemDependencies': runtime_deps,
                    'dependencies': runtime_meta['dependencies'],
                },
            },
        }
        destination = _publish_snapshot(stage, temporary, manifest)
    print(f'Native snapshot (scene + runtime): {destination}')


def check_distribution(manifest):
    if manifest['configuration'] != 'Release' or manifest.get('profilerEnabled') is not False:
        raise RuntimeError('Distribution requires a clean Release native build without profiler instrumentation.')


def package_mod(root, toolchain, input_jar, output_jar=None, stages=None):
    snapshots = {}
    for stage in stages or [native_stage_dir(root, toolchain, 'Release')]:
        snapshot = current_snapshot(stage)
        manifest = verify_snapshot(snapshot)
        check_distribution(manifest)
        platform = manifest['platform']
        if platform in snapshots:
            raise RuntimeError(f'Duplicate stage for {platform}')
        if 'runtime' in manifest['components']:
            deps = manifest['components']['runtime']['dependencies']
            lock = load_lock(root)
            if deps['radray']['commit'] != lock['radray']['commit']:
                raise RuntimeError('Unexpected radray revision')
            if deps['luisa']['commit'] != lock['luisa']['commit']:
                raise RuntimeError('Unexpected luisa revision')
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
                if (item.filename in names or item.filename == PACKAGE_HASHES
                        or item.filename.startswith(('natives/', 'rhi/', 'META-INF/licenses/luciora-native/'))):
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
            for platform, (snapshot, manifest) in sorted(snapshots.items()):
                prefix = f'natives/{platform}/'
                for entry in manifest['licenses']:
                    arcname = 'META-INF/licenses/luciora-native/' + entry['path'].removeprefix('licenses/')
                    if arcname not in licenses:
                        target.write(snapshot / entry['path'], arcname)
                        licenses[arcname] = entry
                        if entry['path'].startswith('licenses/rhi/'):
                            hashes[arcname] = entry['sha256']
                    elif licenses[arcname] != entry:
                        raise RuntimeError(f'Conflicting platform licenses at {arcname}')
                for component_name in ('scene', 'runtime'):
                    component = manifest['components'].get(component_name)
                    if component is None:
                        continue
                    for entry in (*component['companions'], component['library']):
                        target.write(snapshot / entry['path'], prefix + entry['path'])
                manifest_bytes = (snapshot / 'native-manifest.json').read_bytes()
                target.writestr(prefix + 'native-manifest.json', manifest_bytes)
                hashes[prefix + 'native-manifest.json'] = hashlib.sha256(manifest_bytes).hexdigest()
            target.writestr(PACKAGE_HASHES, json.dumps(hashes, sort_keys=True) + '\n')
        verify_package(temporary)
        os.replace(temporary, output_jar)
    print(f'Native mod: {output_jar}')


def _has_invalid_package_path(name):
    if not name or '\\' in name or name.startswith('/'):
        return True
    parts = name.split('/')
    return any(part in ('', '.', '..') for part in (parts[:-1] if name.endswith('/') else parts))


def _is_harness_package_entry(name):
    lower = name.lower()
    return lower.startswith(('dev/luciora/harness/', 'luciora-harness.', 'luciora-harness-',
                             'client-luciora-harness.', 'client-luciora-harness-'))


def _is_allowed_package_entry(name, payload_paths):
    if name in payload_paths or name in ('fabric.mod.json', 'LICENSE', 'META-INF/MANIFEST.MF', PACKAGE_HASHES):
        return True
    if name == 'luciora.accesswidener':
        return True
    if name.startswith(('dev/luciora/', 'assets/luciora/', 'data/luciora/')):
        return True
    return bool(re.fullmatch(r'(?:client-)?luciora[.-][^/]+\.json', name))


def verify_package(path):
    with zipfile.ZipFile(path) as archive:
        names = archive.namelist()
        if len(names) != len(set(names)) or 'fabric.mod.json' not in names or PACKAGE_HASHES not in names:
            raise RuntimeError('Missing or duplicate mod JAR entries.')
        if any(_has_invalid_package_path(name) for name in names):
            raise RuntimeError('Invalid mod JAR entry path.')
        if any(name.lower().endswith('.jar') or name.lower().startswith('meta-inf/jars/') for name in names):
            raise RuntimeError('Unexpected nested JAR in packaged mod.')
        fabric = archive.read('fabric.mod.json')
        mod = json.loads(fabric)
        client = 'dev.luciora.client.LucioraClientMod'
        if (not isinstance(mod, dict) or mod.get('schemaVersion') != 1 or mod.get('id') != 'luciora'
                or mod.get('environment') != 'client' or not isinstance(mod.get('version'), str) or not mod['version'].strip()
                or not isinstance(mod.get('entrypoints'), dict) or mod['entrypoints'].get('client') != [client]
                or client.replace('.', '/') + '.class' not in names
                or any(_is_harness_package_entry(name) for name in names)):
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
            manifest = json.loads(data)
            check_manifest(manifest, require_distribution=True)
            if manifest['platform'] != platform:
                raise RuntimeError(f'Native platform mismatch in {manifest_name}')
            payload_paths.add(manifest_name)
            for entry in manifest_entries(manifest):
                if entry['path'].startswith('licenses/'):
                    name = 'META-INF/licenses/luciora-native/' + entry['path'].removeprefix('licenses/')
                    if entry['path'].startswith('licenses/rhi/'):
                        hashes[name] = entry['sha256']
                else:
                    name = prefix + entry['path']
                if name not in names:
                    raise RuntimeError(f'Missing packaged payload: {name}')
                content = archive.read(name)
                if len(content) != entry['size'] or hashlib.sha256(content).hexdigest() != entry['sha256']:
                    raise RuntimeError(f'Packaged payload mismatch: {name}')
                payload_paths.add(name)
        if json.loads(archive.read(PACKAGE_HASHES)) != hashes:
            raise RuntimeError('Packaged metadata hash mismatch.')
        unexpected = {
            name for name in names
            if not name.endswith('/') and name.startswith(('natives/', 'rhi/', 'META-INF/licenses/luciora-native/'))
        } - payload_paths
        if unexpected:
            raise RuntimeError(f'Unlisted native payload: {sorted(unexpected)}')
        foreign = sorted(
            name for name in names
            if not name.endswith('/') and not _is_allowed_package_entry(name, payload_paths)
        )
        if foreign:
            raise RuntimeError(f'Unexpected third-party or foreign mod JAR entries: {foreign}')
    print(f'Package structure and hashes OK: {path.name}')


def main():
    root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('configure', 'build', 'build-rhi', 'stage', 'package', 'verify'))
    parser.add_argument('--config', choices=('Debug', 'Release'), default='Debug')
    add_toolchain_option(parser, root)
    parser.add_argument('--parallel', type=int, default=default_parallel(root))
    parser.add_argument('--profiler', action='store_true')
    parser.add_argument('--input-jar', type=Path)
    parser.add_argument('--output-jar', type=Path, help='Override the package path (defaults to a platform or universal JAR next to --input-jar)')
    parser.add_argument('--stage', action='append', type=Path, help='Release stage to package (repeat for multiple platforms)')
    args = parser.parse_args()
    if args.parallel < 1:
        parser.error('--parallel must be positive')
    if args.command == 'package':
        if args.input_jar is None:
            parser.error('package requires --input-jar')
        package_mod(root, args.toolchain, args.input_jar, args.output_jar, args.stage)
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
            stage_native(root, binary / 'native', args.toolchain, args.config, args.profiler, environment)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.CalledProcessError, zipfile.BadZipFile) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
