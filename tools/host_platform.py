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


@dataclass(frozen=True)
class HostPlatform:
    os: str
    toolchains: tuple
    backends: tuple
    runtime_library_name: str
    compiler_library_name: str

    @property
    def id(self):
        return self.os + '-x86_64'

    @property
    def windows(self):
        return self.os == 'windows'

    def crt(self, config):
        if self.windows:
            return 'MDd' if config == 'Debug' else 'MD'
        return 'gnu'

    def triplet(self, toolchain, config):
        if self.windows:
            return f'windows-x64-{toolchain.replace("-", "")}'
        return f'linux-x64-{toolchain}'

    def preset(self, toolchain, config):
        prefix = 'win' if self.windows else 'linux'
        suffix = '' if toolchain == self.toolchains[0] else '-' + toolchain
        return f'{prefix}-x64-{config.lower()}{suffix}'

    def executable_name(self, name):
        return name + '.exe' if self.windows else name

    def shared_library_name(self, name):
        return name + '.dll' if self.windows else 'lib' + name + '.so'

    @property
    def compiler_companions(self):
        if self.windows:
            return (self.compiler_library_name,)
        return ('radray_shader_worker', self.compiler_library_name)

    @property
    def gradle_wrapper(self):
        return 'gradlew.bat' if self.windows else './gradlew'

    @property
    def library_dir(self):
        return 'bin' if self.windows else 'lib'


WINDOWS = HostPlatform('windows', ('clang-cl', 'msvc'), ('d3d12', 'vulkan'), 'lucioraruntime.dll', 'dxcompiler.dll')
LINUX = HostPlatform('linux', ('gcc', 'clang'), ('vulkan',), 'liblucioraruntime.so', 'libdxcompiler.so')
PLATFORMS = {host.id: host for host in (WINDOWS, LINUX)}


def current_host():
    arch = platform.machine().lower()
    system = platform.system().lower()
    if arch in ('amd64', 'x86_64') and system + '-x86_64' in PLATFORMS:
        return PLATFORMS[system + '-x86_64']
    raise RuntimeError(f'Unsupported native host: {system}/{arch}')


HOST = current_host()


def supported_backends():
    return HOST.backends


def add_toolchain_option(parser):
    parser.add_argument('--toolchain', choices=HOST.toolchains, default=HOST.toolchains[0])


def native_environment(toolchain):
    if toolchain not in HOST.toolchains:
        raise ValueError(f'Unsupported {HOST.id} toolchain: {toolchain}')
    environment = msvc_environment() if HOST.windows else os.environ.copy()
    compilers = {'gcc': ('gcc', 'g++'), 'clang': ('clang', 'clang++'), 'clang-cl': ('clang-cl',), 'msvc': ('cl',)}
    required = ['cmake', 'ninja', *compilers[toolchain]]
    if not HOST.windows:
        required.append('pkg-config')
    path = next(value for key, value in environment.items() if key.casefold() == 'path')
    for tool in required:
        if not shutil.which(tool, path=path):
            raise RuntimeError(f'Missing {tool} for {HOST.id} {toolchain}')
    return environment


def dxc_root(root, radray):
    isolated = root / 'build/native-dependencies' / HOST.id / 'SDKs/radray_dxc/extracted'
    return isolated if isolated.is_dir() else radray / 'SDKs/radray_dxc/extracted'


def dxc_environment(sdk, env):
    env = env.copy()
    key = next(key for key in env if key.casefold() == 'path') if HOST.windows else 'LD_LIBRARY_PATH'
    env[key] = os.pathsep.join(filter(None, (str(sdk / HOST.library_dir), env.get(key))))
    return env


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
        keys = {'VmHWM:': 'peakWorkingSetBytes', 'RssAnon:': 'sampledPrivateBytes'}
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
        return {'peakWorkingSetBytes': values.PeakWorkingSetSize, 'peakCommitBytes': values.PeakPagefileUsage,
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
