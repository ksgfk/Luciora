"""Host capabilities and OS primitives shared by build and validation tools."""
from contextlib import contextmanager
from dataclasses import dataclass
import ctypes
import os
from pathlib import Path
import platform
import re
import shutil
import signal
import stat
import subprocess
import sys

COMPILERS = {'gcc': ('gcc', 'g++'), 'clang': ('clang', 'clang++'),
             'clang-cl': ('clang-cl', 'clang-cl'), 'msvc': ('cl', 'cl')}


@dataclass(frozen=True)
class HostPlatform:
    os: str
    toolchains: tuple
    scene_library_name: str
    runtime_library_name: str

    @property
    def id(self):
        return self.os + '-x86_64'

    @property
    def windows(self):
        return self.os == 'windows'

    @property
    def luisa_adapter_library_name(self):
        return self.shared_library_name('luciora-luisa-rt-adapter')

    @property
    def shared_suffix(self):
        return '.dll' if self.windows else '.so'

    def crt(self, config):
        if self.windows:
            return 'MDd' if config == 'Debug' else 'MD'
        return 'gnu'

    def triplet(self, toolchain):
        if self.windows:
            return f'windows-x64-{toolchain.replace("-", "")}'
        return f'linux-x64-{toolchain}'

    def cmake_compilers(self, toolchain, config):
        cc, cxx = COMPILERS[toolchain]
        options = dict(CMAKE_C_COMPILER=cc, CMAKE_CXX_COMPILER=cxx, CMAKE_BUILD_TYPE=config)
        if self.windows:
            options['CMAKE_MSVC_RUNTIME_LIBRARY'] = 'MultiThreaded' + ('Debug' if config == 'Debug' else '') + 'DLL'
        if toolchain == 'gcc':
            options['CMAKE_CXX_FLAGS'] = '-fno-gnu-unique'
        return options

    def preset(self, toolchain, config):
        prefix = 'win' if self.windows else 'linux'
        suffix = '' if toolchain == self.toolchains[0] else '-' + toolchain
        return f'{prefix}-x64-{config.lower()}{suffix}'

    def shared_library_name(self, name):
        return name + '.dll' if self.windows else 'lib' + name + '.so'


WINDOWS = HostPlatform('windows', ('clang-cl', 'msvc'), 'luciora-scene.dll', 'luciora-runtime.dll')
LINUX = HostPlatform('linux', ('gcc', 'clang'), 'libluciora-scene.so', 'libluciora-runtime.so')
PLATFORMS = {host.id: host for host in (WINDOWS, LINUX)}


def current_host():
    arch = platform.machine().lower()
    system = platform.system().lower()
    if arch in ('amd64', 'x86_64') and system + '-x86_64' in PLATFORMS:
        return PLATFORMS[system + '-x86_64']
    raise RuntimeError(f'Unsupported native host: {system}/{arch}')


HOST = current_host()


def read_local_properties(root):
    properties = Path(root) / 'local.properties'
    values = {}
    if properties.is_file():
        for line in properties.read_text(encoding='utf-8-sig').splitlines():
            stripped = line.strip()
            if not stripped or stripped.startswith('#'):
                continue
            key, sep, value = line.partition('=')
            if sep and key.strip() and value.strip():
                values[key.strip()] = value.strip()
    return values


def local_property(root, key, default=None):
    return read_local_properties(root).get(key, default)


def default_toolchain(root):
    toolchain = local_property(root, 'lucioraNativeToolchain', HOST.toolchains[0])
    if toolchain not in HOST.toolchains:
        raise ValueError(f'Unsupported {HOST.id} toolchain in local.properties: {toolchain}')
    return toolchain


def default_parallel(root):
    raw = local_property(root, 'parallel', '8')
    try:
        parallel = int(raw)
    except ValueError as failure:
        raise ValueError(f'Invalid parallel value in local.properties: {raw!r}') from failure
    if parallel < 1:
        raise ValueError(f'parallel in local.properties must be positive: {parallel}')
    return parallel


def add_toolchain_option(parser, root=None):
    default = default_toolchain(root) if root is not None else HOST.toolchains[0]
    parser.add_argument('--toolchain', choices=HOST.toolchains, default=default)


def inspect_exports(library, environment):
    if HOST.windows:
        exports = run(['dumpbin', '/nologo', '/exports', str(library)], library.parent, environment, True).stdout
        return set(re.findall(r'^\s*\d+\s+[0-9A-F]+\s+[0-9A-F]+\s+(\S+)', exports, re.MULTILINE | re.IGNORECASE))
    exports = run(['nm', '-D', '--defined-only', '--format=posix', str(library)], library.parent, environment, True).stdout
    actual = set()
    for line in exports.splitlines():
        name, kind, *_ = line.split()
        if name in {'_edata', '_end', '__bss_start'} and kind in {'A', 'B', 'D'}:
            continue
        actual.add(name)
    symbols = run(['readelf', '-Ws', str(library)], library.parent, environment, True).stdout
    if re.search(r'\sUNIQUE\s', symbols):
        raise RuntimeError(f'GNU unique symbol in unloadable library: {library}')
    return actual


def classify_shared_dependencies(library, environment, config, *, allowed_local=(), allowed_system=()):
    local_set = {name.lower() for name in allowed_local}
    extra_system = {name.lower() for name in allowed_system}
    if not HOST.windows:
        dynamic = run(['readelf', '-d', str(library)], library.parent, environment, True).stdout
        names = sorted(set(re.findall(r'\(NEEDED\).*?\[([^\]]+)\]', dynamic)))
        base = {'libc.so.6', 'libm.so.6', 'libdl.so.2', 'libpthread.so.0', 'librt.so.1',
                'libgcc_s.so.1', 'libatomic.so.1', 'libstdc++.so.6', 'ld-linux-x86-64.so.2'}
        allowed = base | extra_system | {name for name in allowed_local}
        if not names or set(names) - allowed:
            raise RuntimeError(f'Unclassified ELF dependencies in {library}: {sorted(set(names) - allowed)}')
        return names
    text = run(['dumpbin', '/nologo', '/dependents', str(library)], library.parent, environment, True).stdout
    names = sorted(set(re.findall(r'^\s*([\w.-]+\.dll)\s*$', text, re.MULTILINE | re.IGNORECASE)))
    if not names:
        raise RuntimeError('dumpbin returned no DLL dependencies; cannot classify the payload.')
    system = {'kernel32.dll', 'kernelbase.dll', 'ntdll.dll'} | extra_system
    release_crt = {'vcruntime140.dll', 'vcruntime140_1.dll', 'msvcp140.dll', 'msvcp140_1.dll', 'msvcp140_2.dll',
                   'msvcp140_atomic_wait.dll', 'ucrtbase.dll'}
    debug_crt = {'vcruntime140d.dll', 'vcruntime140_1d.dll', 'msvcp140d.dll', 'msvcp140_1d.dll', 'msvcp140_2d.dll',
                 'msvcp140d_atomic_wait.dll', 'ucrtbased.dll'}
    for name in names:
        lower = name.lower()
        if lower in local_set:
            continue
        if lower in release_crt or lower.startswith('api-ms-win-crt-') or (config == 'Debug' and lower in debug_crt):
            continue
        if lower.startswith(('vcruntime', 'msvcp', 'ucrtbase')):
            raise RuntimeError(f'{library.name} imports an unsupported {config} CRT: {name}')
        if lower not in system and not lower.startswith(('api-ms-win-', 'ext-ms-win-')):
            raise RuntimeError(f'Unclassified DLL dependency {name} in {library.name}. Add an explicit packaging rule before distribution.')
    return names


def native_environment(toolchain):
    if toolchain not in HOST.toolchains:
        raise ValueError(f'Unsupported {HOST.id} toolchain: {toolchain}')
    environment = msvc_environment() if HOST.windows else os.environ.copy()
    required = ['cmake', 'ninja', *COMPILERS[toolchain]]
    path = next(value for key, value in environment.items() if key.casefold() == 'path')
    for tool in required:
        if not shutil.which(tool, path=path):
            raise RuntimeError(f'Missing {tool} for {HOST.id} {toolchain}')
    return environment


@contextmanager
def file_lock(path, *, java_lock=False):
    with path.open('a+b') as lock:
        lock.seek(0)
        if HOST.windows:
            import msvcrt
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            # Java FileChannel.tryLock uses POSIX record locks, independent of flock.
            if java_lock:
                fcntl.lockf(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield


def link_directory(target, link):
    if HOST.windows:
        import _winapi
        _winapi.CreateJunction(str(target), str(link))
    else:
        link.symlink_to(target.resolve(), target_is_directory=True)


def _is_windows_linked_dir_stat(info):
    attrs = getattr(info, 'st_file_attributes', 0)
    if not (attrs & stat.FILE_ATTRIBUTE_DIRECTORY):
        return False
    return getattr(info, 'st_reparse_tag', 0) in (0xA0000003, 0xA000000C)


def is_linked_dir_entry(entry):
    try:
        if HOST.windows:
            return _is_windows_linked_dir_stat(entry.stat(follow_symlinks=False))
        return entry.is_symlink() and entry.is_dir(follow_symlinks=True)
    except OSError:
        return False


def is_linked_directory(path):
    try:
        if HOST.windows:
            return _is_windows_linked_dir_stat(os.stat(path, follow_symlinks=False))
        return path.is_symlink() and path.is_dir()
    except OSError:
        return False


def unlink_directory(link):
    if not is_linked_directory(link):
        raise ValueError(f'Expected a linked directory: {link}')
    if HOST.windows:
        link.rmdir()
    else:
        link.unlink()


def _make_writable_and_retry(func, path, _exc):
    try:
        os.chmod(path, stat.S_IWRITE | stat.S_IREAD)
    except OSError:
        return
    func(path)


def remove_tree_safe(path):
    """Delete a file, link or directory without traversing into symlink or junction targets."""
    if not os.path.lexists(path):
        return
    if is_linked_directory(path):
        unlink_directory(path)
        return
    info = path.lstat()
    if stat.S_ISLNK(info.st_mode) or not stat.S_ISDIR(info.st_mode):
        try:
            path.unlink()
        except PermissionError:
            os.chmod(path, stat.S_IWRITE | stat.S_IREAD)
            path.unlink()
        return
    stack = [path]
    while stack:
        current = stack.pop()
        with os.scandir(current) as entries:
            for entry in entries:
                if is_linked_dir_entry(entry):
                    unlink_directory(Path(entry.path))
                elif entry.is_symlink():
                    Path(entry.path).unlink()
                elif entry.is_dir(follow_symlinks=False):
                    stack.append(Path(entry.path))
    if sys.version_info >= (3, 12):
        shutil.rmtree(path, onexc=_make_writable_and_retry)
    else:
        shutil.rmtree(path, onerror=_make_writable_and_retry)


def process_options():
    if not HOST.windows:
        return {'start_new_session': True}
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = subprocess.SW_HIDE
    return {'creationflags': subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.CREATE_NO_WINDOW,
            'startupinfo': startup}


def terminate_process_tree(process):
    if process is None or process.poll() is not None:
        return
    if HOST.windows:
        subprocess.run(['taskkill', '/PID', str(process.pid), '/T', '/F'], stdout=subprocess.DEVNULL,
                       stderr=subprocess.DEVNULL, check=False, **process_options())
    else:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
    process.wait(timeout=30)


def compiler_console():
    # Without a console, MSVC 19.52 emits UTF-8 while CMake detects the ANSI
    # codepage. A shared hidden console keeps /showIncludes dependency scanning consistent.
    if not HOST.windows:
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


def process_memory(pid):
    if not HOST.windows:
        try:
            rows = Path(f'/proc/{pid}/status').read_text().splitlines()
        except OSError:
            return None
        keys = {'VmRSS:': 'workingSetBytes', 'VmHWM:': 'peakWorkingSetBytes', 'RssAnon:': 'sampledPrivateBytes'}
        values = {}
        for row in rows:
            parts = row.split()
            if len(parts) == 3 and parts[0] in keys and parts[2] == 'kB':
                values[keys[parts[0]]] = int(parts[1]) * 1024
        return values
    class Counters(ctypes.Structure):
        _fields_ = [('cb', ctypes.c_ulong), ('PageFaultCount', ctypes.c_ulong)] + [
            (name, ctypes.c_size_t) for name in ('PeakWorkingSetSize', 'WorkingSetSize', 'QuotaPeakPagedPoolUsage',
                'QuotaPagedPoolUsage', 'QuotaPeakNonPagedPoolUsage', 'QuotaNonPagedPoolUsage', 'PagefileUsage', 'PeakPagefileUsage', 'PrivateUsage')]
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.OpenProcess.argtypes = [ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong]
    kernel.OpenProcess.restype = ctypes.c_void_p
    kernel.CloseHandle.argtypes = [ctypes.c_void_p]
    query = ctypes.WinDLL('psapi').GetProcessMemoryInfo
    query.argtypes = [ctypes.c_void_p, ctypes.POINTER(Counters), ctypes.c_ulong]
    query.restype = ctypes.c_int
    handle = kernel.OpenProcess(0x410, False, pid)
    if not handle:
        return None
    try:
        values = Counters(); values.cb = ctypes.sizeof(values)
        if not query(handle, ctypes.byref(values), values.cb):
            return None
        return {'workingSetBytes': values.WorkingSetSize, 'peakWorkingSetBytes': values.PeakWorkingSetSize, 'peakCommitBytes': values.PeakPagefileUsage,
                'sampledPrivateBytes': values.PrivateUsage}
    finally:
        kernel.CloseHandle(handle)


class _Value(ctypes.Structure):
    _fields_ = [('status', ctypes.c_ulong), ('value', ctypes.c_longlong)]


class _Item(ctypes.Structure):
    _fields_ = [('name', ctypes.c_wchar_p), ('value', _Value)]


class _PdhMemory:
    def __init__(self, pid):
        self.api = ctypes.WinDLL('pdh')
        handle = ctypes.c_void_p
        dword = ctypes.c_ulong
        self.api.PdhOpenQueryW.argtypes = [ctypes.c_wchar_p, ctypes.c_size_t, ctypes.POINTER(handle)]
        self.api.PdhAddEnglishCounterW.argtypes = [handle, ctypes.c_wchar_p, ctypes.c_size_t, ctypes.POINTER(handle)]
        self.api.PdhCollectQueryData.argtypes = [handle]
        self.api.PdhGetFormattedCounterArrayW.argtypes = [handle, dword, ctypes.POINTER(dword), ctypes.POINTER(dword), ctypes.c_void_p]
        self.api.PdhCloseQuery.argtypes = [handle]
        for name in ('PdhOpenQueryW', 'PdhAddEnglishCounterW', 'PdhCollectQueryData', 'PdhGetFormattedCounterArrayW', 'PdhCloseQuery'):
            getattr(self.api, name).restype = dword
        self.query = handle()
        self.counters = {}
        self.samples = 0
        status = self.api.PdhOpenQueryW(None, 0, ctypes.byref(self.query))
        if status: raise OSError(status, 'Cannot open GPU memory query')
        try:
            for name, counter in [('sampledGpuDedicatedBytes', 'Dedicated Usage'), ('sampledGpuSharedBytes', 'Shared Usage'),
                                  ('sampledGpuCommittedBytes', 'Total Committed')]:
                value = handle()
                status = self.api.PdhAddEnglishCounterW(self.query, f'\\GPU Process Memory(pid_{pid}_*)\\{counter}', 0, ctypes.byref(value))
                if status: raise OSError(status, 'Cannot add GPU memory counter: '+counter)
                self.counters[name] = value
        except BaseException:
            self.close()
            raise

    def sample(self):
        if self.api.PdhCollectQueryData(self.query): return {}
        result = {}
        for name, counter in self.counters.items():
            # The array contains one entry per adapter; a process can acquire adapters after startup.
            for _ in range(3):
                size, count = ctypes.c_ulong(), ctypes.c_ulong()
                status = self.api.PdhGetFormattedCounterArrayW(counter, 0x400, ctypes.byref(size), ctypes.byref(count), None)
                if status != 0x800007D2 or not size.value: break  # PDH_MORE_DATA
                buffer = ctypes.create_string_buffer(size.value)
                status = self.api.PdhGetFormattedCounterArrayW(counter, 0x400, ctypes.byref(size), ctypes.byref(count), buffer)
                if status == 0x800007D2: continue
                if status: break
                values = [item.value.value for item in (_Item*count.value).from_buffer(buffer) if item.value.status in (0, 1)]
                if values: result[name] = sum(values)
                break
        if result: self.samples += 1
        return result

    def close(self):
        if self.query:
            self.api.PdhCloseQuery(self.query)
            self.query = None


class _DrmMemory:
    def __init__(self, pid):
        self.directory = Path(f'/proc/{pid}/fdinfo')
        self.samples = 0

    def sample(self):
        seen = set()
        result = {}
        for fd in self.directory.glob('*'):
            try:
                fields = dict(line.split(':', 1) for line in fd.read_text().splitlines() if ':' in line)
            except OSError:
                continue
            key = (fields.get('drm-pdev'), fields.get('drm-client-id'))
            if key[1] is None or key in seen:
                continue
            seen.add(key)
            for field, label in [('drm-resident-vram', 'sampledGpuDedicatedBytes'), ('drm-resident-gtt', 'sampledGpuSharedBytes'),
                                 ('drm-resident-system', 'sampledGpuSharedBytes')]:
                parts = fields.get(field, '').split()
                if len(parts) == 2 and parts[0].isdigit() and parts[1] in ('B', 'KiB', 'MiB'):
                    scale = {'B': 1, 'KiB': 1024, 'MiB': 1024**2}[parts[1]]
                    result[label] = result.get(label, 0) + int(parts[0]) * scale
        if result:
            self.samples += 1
        return result

    def close(self):
        pass


GpuMemory = _PdhMemory if HOST.windows else _DrmMemory
