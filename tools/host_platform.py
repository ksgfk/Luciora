"""Host capabilities and OS primitives shared by build and validation tools."""
from contextlib import contextmanager
from dataclasses import dataclass
import ctypes
import os
import socket
from pathlib import Path
import platform
import shutil
import signal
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
    def compiler_companions(self):
        return tuple(self.shared_library_name('luisa-' + name) for name in
                     ('core', 'ast', 'runtime', 'dsl', 'xir', 'ext-dxil-builder'))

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

    def executable_name(self, name):
        return name + '.exe' if self.windows else name

    def shared_library_name(self, name):
        return name + '.dll' if self.windows else 'lib' + name + '.so'

    @property
    def gradle_wrapper(self):
        return 'gradlew.bat' if self.windows else './gradlew'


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


def add_toolchain_option(parser):
    parser.add_argument('--toolchain', choices=HOST.toolchains, default=HOST.toolchains[0])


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


def unlink_directory(link):
    if link.is_symlink():
        link.unlink()
    elif HOST.windows and (link.stat(follow_symlinks=False).st_reparse_tag == 0xA0000003):
        link.rmdir()
    else:
        raise ValueError(f'Expected a linked directory: {link}')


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


def capture_connected(pid, port):
    if not HOST.windows:
        sockets = set()
        for fd in Path(f'/proc/{pid}/fd').glob('*'):
            try:
                sockets.add(os.readlink(fd))
            except OSError:
                continue
        for table in ('tcp', 'tcp6'):
            try:
                rows = Path(f'/proc/{pid}/net/{table}').read_text().splitlines()[1:]
            except OSError:
                continue
            for row in rows:
                fields = row.split()
                if fields[3] == '01' and int(fields[2].rsplit(':', 1)[1], 16) == port and f'socket:[{fields[9]}]' in sockets:
                    return True
        return False
    # A read-only TCP table query avoids depending on Tracy's buffered console output.
    # MIB_TCPTABLE_OWNER_PID: count, then six DWORDs per IPv4 row.
    size = ctypes.c_ulong(0)
    query = ctypes.WinDLL('iphlpapi').GetExtendedTcpTable
    query.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulong), ctypes.c_int,
                      ctypes.c_ulong, ctypes.c_int, ctypes.c_ulong]
    query.restype = ctypes.c_ulong
    for _ in range(4):
        table = ctypes.create_string_buffer(size.value) if size.value else None
        status = query(table, ctypes.byref(size), False, socket.AF_INET, 5, 0)
        if status == 122:  # ERROR_INSUFFICIENT_BUFFER; table may grow between calls.
            continue
        if status:
            raise OSError(status, 'Cannot inspect Tracy TCP connection')
        rows = memoryview(table).cast('B')
        count = int.from_bytes(rows[:4], 'little')
        for index in range(count):
            offset = 4 + index * 24
            state, local_address, local_port, remote_address, remote_port, owner = [
                int.from_bytes(rows[offset + i:offset + i + 4], 'little') for i in range(0, 24, 4)]
            if owner == pid and state == 5 and socket.ntohs(remote_port & 0xffff) == port:
                return True
        return False
    return False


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
