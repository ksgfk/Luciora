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


ABI_VERSION = 32
WINDOWS_TOOLCHAINS = ('clang-cl', 'msvc')
RADRAY_SHADER_HEADERS = ('core/platform', 'core/math', 'core/frame', 'core/color', 'lighting/lights',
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


def compiler_console():
    # Without a console, MSVC 19.52 emits UTF-8 while CMake detects the ANSI
    # codepage. A shared hidden console keeps /showIncludes dependency scanning consistent.
    if os.name != 'nt':
        return {}
    startup = subprocess.STARTUPINFO()
    startup.dwFlags = subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = subprocess.SW_HIDE
    return {'creationflags': subprocess.CREATE_NEW_CONSOLE, 'startupinfo': startup}


def run(arguments, cwd, environment, capture=False):
    search_path = next((value for key, value in environment.items() if key.casefold() == 'path'), '')
    executable = shutil.which(arguments[0], path=search_path)
    if executable is None:
        raise RuntimeError(f'Required tool is not on PATH: {arguments[0]}')
    console = compiler_console() if Path(executable).stem.lower() == 'cmake' else {}
    output = {} if capture else {'stdout': sys.stdout, 'stderr': sys.stderr}
    return subprocess.run([executable, *arguments[1:]], cwd=cwd, env=environment, check=True, text=True,
                          encoding='utf-8', errors='replace', capture_output=capture, **console, **output)


def msvc_environment():
    if os.name != 'nt':
        raise RuntimeError('Native builds currently require Windows x64.')
    environment = os.environ.copy()
    if environment.get('VSCMD_ARG_TGT_ARCH', '').lower() == 'x64' and shutil.which('cl', path=environment.get('PATH')):
        return environment
    installer = Path(environment.get('ProgramFiles(x86)', 'C:/Program Files (x86)')) / 'Microsoft Visual Studio/Installer/vswhere.exe'
    if not installer.is_file():
        raise RuntimeError('Install Visual Studio C++ x64 tools, or start an x64 Developer PowerShell.')
    installation = run([str(installer), '-latest', '-products', '*', '-requires',
                        'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath'],
                       installer.parent, environment, True).stdout.strip()
    devcmd = Path(installation) / 'Common7/Tools/VsDevCmd.bat'
    if not installation or not devcmd.is_file() or any(char in str(devcmd) for char in '"%!\r\n'):
        raise RuntimeError('Cannot locate a supported Visual Studio x64 developer environment.')
    comspec = environment.get('COMSPEC', 'C:/Windows/System32/cmd.exe')
    command = f'"{comspec}" /u /d /s /c ""{devcmd}" -no_logo -arch=x64 -host_arch=x64 >nul && set"'
    result = subprocess.run(command, env=environment, capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)
    if result.returncode:
        raise RuntimeError('VsDevCmd failed; run from an x64 Developer PowerShell.')
    # Do not log this output: it contains the caller's environment.
    for line in result.stdout.decode('utf-16-le').splitlines():
        key, separator, value = line.partition('=')
        if separator and key:
            for existing in list(environment):
                if existing.casefold() == key.casefold():
                    del environment[existing]
            environment[key] = value
    return environment


def native_environment(toolchain):
    environment = msvc_environment()
    if toolchain == 'clang-cl':
        path = next(value for key, value in environment.items() if key.casefold() == 'path')
        if not shutil.which('clang-cl', path=path):
            raise RuntimeError('Install the Visual Studio C++ Clang tools for Windows, or select --toolchain msvc.')
    return environment


def add_toolchain_option(parser):
    parser.add_argument('--toolchain', choices=WINDOWS_TOOLCHAINS, default='clang-cl')


def windows_triplet(toolchain, config):
    suffix = 'mtd' if config == 'Debug' else 'staticcrt'
    return f'windows-x64-{toolchain.replace("-", "")}-{suffix}'


def windows_preset(toolchain, config):
    return 'win-x64-' + config.lower() + ('-msvc' if toolchain == 'msvc' else '')


def native_stage_dir(root, toolchain, config):
    return root / 'build/native/stage/windows-x86_64' / toolchain / config


def checked_dependencies(dll, environment):
    exports = run(['dumpbin', '/nologo', '/exports', str(dll)], dll.parent, environment, True).stdout
    actual = set(re.findall(r'\b(rn_\w+)\b', exports))
    expected = {'rn_get_abi_version', 'rn_query_abi', 'rn_init_env', 'rn_destroy_env', 'rn_compile_shader_pack',
                'rn_create_runtime', 'rn_destroy_runtime', 'rn_create_renderer', 'rn_destroy_renderer',
                'rn_replace_shader_packs', 'rn_set_active_world_renderer',
                'rn_register_material', 'rn_destroy_material', 'rn_register_pipeline', 'rn_destroy_pipeline', 'rn_create_buffer', 'rn_destroy_buffer', 'rn_create_query_pool', 'rn_destroy_query_pool', 'rn_sync_query_pool',
                'rn_query_device_info', 'rn_wait_submit', 'rn_submit_frame', 'rn_flush_renderer', 'rn_drain_telemetry',
                'rn_create_swapchain', 'rn_resize_swapchain', 'rn_destroy_swapchain',
                'rn_create_texture', 'rn_upload_texture', 'rn_destroy_texture', 'rn_poll_capture',
                'rn_upsert_model_mesh', 'rn_remove_model_mesh'}
    if actual != expected:
        raise RuntimeError(f'ABI {ABI_VERSION} export mismatch: missing={sorted(expected - actual)}, extra={sorted(actual - expected)}')
    return classify_dependencies(dll, environment)


def classify_dependencies(dll, environment, *, compiler=False):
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
        if compiler and (lower in {'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll'} or lower.startswith('api-ms-win-crt-')):
            continue
        if lower.startswith(('vcruntime', 'msvcp', 'ucrtbase', 'api-ms-win-crt-')):
            raise RuntimeError(f'{name} is a dynamic CRT dependency; rebuild with /MTd (Debug) or /MT (Release).')
        if lower not in system and not lower.startswith(('api-ms-win-', 'ext-ms-win-')):
            raise RuntimeError(f'Unclassified DLL dependency {name}. Add an explicit packaging rule before distribution.')
    return names


def file_entry(root, path):
    return {'path': path.relative_to(root).as_posix(), 'size': path.stat().st_size, 'sha256': digest(path)}


def collect_licenses(radray, destination, profiler=False):
    names = ('fmt', 'magic_enum', 'eigen', 'sigslot', 'stdexec', 'spdlog', 'xxHash', 'yyjson',
             'pugixml', 'mimalloc', 'Vulkan-Headers', 'volk', 'VulkanMemoryAllocator',
             'DirectX-Headers', 'D3D12MemoryAllocator')
    roots = [('RadRay', radray), *[(name, radray / 'third_party' / name) for name in names]]
    license_dir = Path(__file__).resolve().parents[1] / 'native/licenses'
    roots.extend((name, license_dir / name) for name in ('radray_dxc', 'spirv_reflect'))
    if profiler:
        roots.append(('tracy', radray / 'third_party/tracy'))
    files = []
    for name, source in roots:
        if not source.is_dir():
            raise RuntimeError(f'Missing license source {source}; explicitly restore RadRay third-party sources first.')
        candidates = [path for path in source.iterdir() if path.is_file() and
                      path.name.upper().startswith(('LICENSE', 'LICENCE', 'COPYING', 'COPYRIGHT', 'NOTICE', 'THIRDPARTYNOTICES'))]
        for directory_name in ('LICENSES', 'licenses'):
            directory = source / directory_name
            if directory.is_dir():
                candidates.extend(path for path in directory.rglob('*') if path.is_file())
        candidates = sorted(set(candidates))
        if not candidates:
            raise RuntimeError(f'No license files found for {name}; supply its upstream license before packaging.')
        for path in candidates:
            target = destination / 'licenses' / name / path.relative_to(source)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(path, target)
            files.append(file_entry(destination, target))
    return files


def check_manifest(manifest):
    if (manifest.get('schemaVersion') != 2 or manifest.get('platform') != 'windows-x86_64'
            or manifest.get('abiVersion') != ABI_VERSION or manifest.get('abiInfoSize') != 240
            or manifest.get('configuration') not in ('Debug', 'Release')
            or manifest.get('crt') != ('MTd' if manifest.get('configuration') == 'Debug' else 'MT')
            or not isinstance(manifest.get('radrayDirty'), bool)):
        raise RuntimeError('Unsupported native manifest.')
    for key, length in (('buildId', 64), ('radrayCommit', 40)):
        if not re.fullmatch('[0-9a-f]{' + str(length) + '}', manifest.get(key, '')):
            raise RuntimeError(f'Invalid native manifest {key}.')
    if [entry['path'] for entry in manifest.get('files', [])] != ['rayniumruntime.dll']:
        raise RuntimeError('Expected rayniumruntime.dll as the main library.')
    if [entry['path'] for entry in manifest.get('companions', [])] != ['dxcompiler.dll']:
        raise RuntimeError('Expected dxcompiler.dll in the companion list.')
    if not manifest.get('licenses'):
        raise RuntimeError('Native license files are missing.')
    seen = set()
    for entry in manifest['files'] + manifest['companions'] + manifest['licenses']:
        path = entry['path']
        if (not isinstance(path, str) or '\\' in path or ':' in path or path.startswith('/')
                or any(part in ('', '.', '..') for part in path.split('/')) or path.casefold() in seen
                or not isinstance(entry['size'], int) or not 0 < entry['size'] <= 1024**3
                or not re.fullmatch('[0-9a-f]{64}', entry['sha256'])):
            raise RuntimeError('Invalid native payload file entry.')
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
    dll = binary / 'bin/rayniumruntime.dll'
    revision = run(['git', '-C', str(radray), 'rev-parse', 'HEAD'], root, environment, True).stdout.strip()
    dirty = bool(run(['git', '-C', str(radray), 'status', '--porcelain', '--untracked-files=normal'], root, environment, True).stdout.strip())
    compiler_id = 'Clang' if toolchain == 'clang-cl' else 'MSVC'
    if (metadata.get('radrayCommit') != revision or metadata.get('radrayDirty') != dirty
            or metadata.get('configuration') != config or not metadata['toolchain'].startswith(compiler_id + '-')):
        raise RuntimeError('Native source identity changed; configure and build before staging.')
    dependencies = checked_dependencies(dll, environment)
    compiler = binary / 'bin/dxcompiler.dll'
    compiler_dependencies = classify_dependencies(compiler, environment, compiler=True)
    stage = native_stage_dir(root, toolchain, config)
    stage.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.stage-', dir=stage) as directory:
        temporary = Path(directory)
        shutil.copyfile(dll, temporary / dll.name)
        metadata['files'] = [file_entry(temporary, temporary / dll.name)]
        shutil.copyfile(compiler, temporary / compiler.name)
        metadata['companions'] = [file_entry(temporary, temporary / compiler.name)]
        metadata['companionDependencies'] = {compiler.name: compiler_dependencies}
        metadata['licenses'] = collect_licenses(radray, temporary, metadata.get('profilerEnabled', False))
        metadata['systemDependencies'] = dependencies
        write_json(temporary / 'native-manifest.json', metadata)
        verify_snapshot(temporary)
        content = digest(temporary / 'native-manifest.json')
        destination = stage / content
        if destination.exists():
            if digest(destination / 'native-manifest.json') != content:
                raise RuntimeError(f'Existing native snapshot has an invalid identity: {destination}')
            verify_snapshot(destination)
        else:
            # Only complete snapshots are published; temporary files never become current.
            os.replace(temporary, destination)
            temporary.mkdir()
        pointer = stage / (temporary.name + '.json')
        write_json(pointer, {'schemaVersion': 1, 'contentId': content})
        os.replace(pointer, stage / 'current.json')
    print(f'Native snapshot: {destination}')


def package_mod(root, toolchain, input_jar, output_jar):
    snapshot = current_snapshot(native_stage_dir(root, toolchain, 'Release'))
    manifest = verify_snapshot(snapshot)
    if manifest['configuration'] != 'Release' or manifest['radrayDirty'] or manifest.get('profilerEnabled') is not False:
        raise RuntimeError('Distribution requires a clean Release native build without profiler instrumentation.')
    locked = read_json(root / 'native/radray.lock.json')['commit']
    if manifest['radrayCommit'] != locked:
        raise RuntimeError('Distribution requires the pinned RadRay commit.')
    if input_jar.resolve() == output_jar.resolve():
        raise RuntimeError('Native distribution must not overwrite the Java-only JAR.')
    output_jar.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.package-', dir=output_jar.parent) as directory:
        temporary = Path(directory) / output_jar.name
        with zipfile.ZipFile(input_jar) as source, zipfile.ZipFile(temporary, 'w', zipfile.ZIP_DEFLATED) as target:
            names = set()
            for item in source.infolist():
                if item.filename in names or item.filename.startswith(('natives/', 'META-INF/licenses/raynium-native/')):
                    raise RuntimeError(f'Duplicate/reserved JAR path: {item.filename}')
                if re.search(r'(?i)^META-INF/[^/]+\.(SF|RSA|DSA|EC)$', item.filename):
                    raise RuntimeError('Cannot merge native files into a signed JAR.')
                names.add(item.filename)
                target.writestr(item, source.read(item))
            if 'fabric.mod.json' not in names:
                raise RuntimeError('Input is not a Fabric mod JAR.')
            target.write(snapshot / 'native-manifest.json', 'natives/windows-x86_64/native-manifest.json')
            for entry in manifest['files'] + manifest['companions']:
                target.write(snapshot / entry['path'], 'natives/windows-x86_64/' + entry['path'])
            for entry in manifest['licenses']:
                target.write(snapshot / entry['path'], 'META-INF/licenses/raynium-native/' + entry['path'][len('licenses/'):])
        verify_package(temporary)
        os.replace(temporary, output_jar)
    print(f'Native mod: {output_jar}')


def verify_package(path):
    from shader_pack import (COMMON_SHADER_HEADERS, INPUT_INDEX_PATH, SRP_DEFAULT_PATH, SRP_PROGRAMS_PATH,
                             read_pack, verify_srp_default, verify_vanilla_inputs)

    with zipfile.ZipFile(path) as archive:
        names = archive.namelist()
        for header in RADRAY_SHADER_HEADERS:
            include = f'assets/radray/raynium/shaders/{header}.hlsli'
            if include not in names or not archive.read(include).strip():
                raise RuntimeError(f'Missing or empty packaged RadRay shader include: {header}')
        for header in COMMON_SHADER_HEADERS:
            include = f'assets/raynium/raynium/shaders/common/{header}.hlsli'
            if include not in names or not archive.read(include).strip():
                raise RuntimeError(f'Missing or empty packaged Raynium shader include: {header}')
        verify_vanilla_inputs(archive.read(INPUT_INDEX_PATH), archive.read(SRP_PROGRAMS_PATH))
        verify_srp_default(read_pack(archive.read(SRP_DEFAULT_PATH)), archive.read(SRP_PROGRAMS_PATH))
        for name in names:
            if name.endswith('.rnsp') and name != SRP_DEFAULT_PATH:
                read_pack(archive.read(name))
        if len(names) != len(set(names)) or 'fabric.mod.json' not in names:
            raise RuntimeError('Invalid or duplicate mod JAR entries.')
        if json.loads(archive.read('fabric.mod.json'))['id'] != 'raynium':
            raise RuntimeError('Input is not the Raynium mod.')
        manifest = json.loads(archive.read('natives/windows-x86_64/native-manifest.json'))
        check_manifest(manifest)
        if manifest['configuration'] != 'Release' or manifest['radrayDirty'] or manifest.get('profilerEnabled') is not False:
            raise RuntimeError('Packaged native payload is not a clean Release build without profiler instrumentation.')
        for entry in manifest['files'] + manifest['companions'] + manifest['licenses']:
            name = ('META-INF/licenses/raynium-native/' + entry['path'][len('licenses/'):]
                    if entry['path'].startswith('licenses/') else 'natives/windows-x86_64/' + entry['path'])
            data = archive.read(name)
            if len(data) != entry['size'] or hashlib.sha256(data).hexdigest() != entry['sha256']:
                raise RuntimeError(f'Packaged payload mismatch: {name}')
    print(f'Package structure and hashes OK: {path.name}')


def build_vulkan_test_layer(root, radray, toolchain, environment):
    output = root / 'build/native/vulkan-surface-test' / toolchain
    output.mkdir(parents=True, exist_ok=True)
    headers = radray / 'third_party/Vulkan-Headers/include'
    compiler = 'clang-cl' if toolchain == 'clang-cl' else 'cl'
    run([compiler, '/nologo', '/std:c++20', '/EHsc', '/MT', '/LD', '/I' + str(headers),
         str(root / 'native/tests/vulkan_surface_layer.cpp'), '/link', '/OUT:surface_test.dll', '/EXPORT:vkNegotiateLoaderLayerInterfaceVersion'], output, environment)
    write_json(output / 'surface_test.json', {
        'file_format_version': '1.2.0',
        'layer': {'name': 'VK_LAYER_RAYNIUM_surface_test', 'type': 'GLOBAL',
                  'library_path': str(output / 'surface_test.dll'), 'api_version': '1.3.0',
                  'implementation_version': '1', 'description': 'Raynium surface test fixture'},
    })


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('command', choices=('configure', 'build', 'stage', 'package', 'verify', 'vulkan-test-layer', 'd3d12-test-gate'))
    parser.add_argument('--config', choices=('Debug', 'Release'), default='Debug')
    add_toolchain_option(parser)
    parser.add_argument('--parallel', type=int, default=8)
    parser.add_argument('--radray-source', type=Path)
    parser.add_argument('--profiler', action='store_true')
    parser.add_argument('--input-jar', type=Path)
    parser.add_argument('--output-jar', type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    radray = (args.radray_source or root / 'external/RadRay').resolve()
    binary = root / 'build/native' / windows_triplet(args.toolchain, args.config) / args.config
    if args.parallel < 1:
        parser.error('--parallel must be positive')
    if args.command == 'vulkan-test-layer':
        build_vulkan_test_layer(root, radray, args.toolchain, native_environment(args.toolchain))
    elif args.command == 'package':
        if args.input_jar is None or args.output_jar is None:
            parser.error('package requires --input-jar and --output-jar')
        package_mod(root, args.toolchain, args.input_jar, args.output_jar)
    elif args.command == 'verify':
        if args.input_jar is None:
            parser.error('verify requires --input-jar')
        verify_package(args.input_jar)
    else:
        environment = native_environment(args.toolchain)
        if args.command == 'configure':
            run(['cmake', '--preset', windows_preset(args.toolchain, args.config), '-DRADRAY_SOURCE_DIR=' + str(radray),
                 '-DRAYNIUM_ENABLE_PROFILER=' + ('ON' if args.profiler else 'OFF')], root / 'native', environment)
        elif args.command in ('build', 'd3d12-test-gate'):
            target = 'rayniumruntime' if args.command == 'build' else 'raynium_d3d12_queue_gate'
            run(['cmake', '--build', str(binary), '--target', target, '--parallel', str(args.parallel)], root, environment)
        else:
            stage_native(root, binary, radray, args.toolchain, args.config, environment)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.CalledProcessError, zipfile.BadZipFile) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
