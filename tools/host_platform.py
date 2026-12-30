"""Host and toolchain support for the Luciora SDK and native builds."""

from contextlib import contextmanager
from dataclasses import dataclass
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
SDK = ROOT / 'build/luciora_sdk'
COMPILERS = {'clang-cl': ('clang-cl', 'clang-cl'), 'msvc': ('cl', 'cl'),
             'gcc': ('gcc', 'g++'), 'clang': ('clang', 'clang++')}


@dataclass(frozen=True)
class HostPlatform:
    os: str
    toolchains: tuple

    @property
    def windows(self):
        return self.os == 'windows'

    def triplet(self, toolchain):
        if toolchain not in self.toolchains:
            raise ValueError(f'Unsupported {self.os} toolchain: {toolchain}')
        return f'{self.os}-x64-{toolchain.replace("-", "")}'

    def static_library_name(self, name):
        return f'{name}.lib' if self.windows else f'lib{name}.a'

    def cmake_compilers(self, toolchain, config):
        cc, cxx = COMPILERS[toolchain]
        options = dict(CMAKE_C_COMPILER=cc, CMAKE_CXX_COMPILER=cxx, CMAKE_BUILD_TYPE=config)
        if self.windows:
            options['CMAKE_MSVC_RUNTIME_LIBRARY'] = 'MultiThreadedDebugDLL' if config == 'Debug' else 'MultiThreadedDLL'
        if toolchain == 'gcc':
            options['CMAKE_CXX_FLAGS'] = '-fno-gnu-unique'
        return options


def current_host():
    arch = platform.machine().lower()
    system = platform.system().lower()
    toolchains = {'windows': ('clang-cl', 'msvc'), 'linux': ('gcc', 'clang')}
    if arch not in ('amd64', 'x86_64') or system not in toolchains:
        raise RuntimeError(f'Unsupported native host: {system}/{arch}')
    return HostPlatform(system, toolchains[system])


HOST = current_host()


def add_build_arguments(parser):
    parser.add_argument('--config', choices=('Debug', 'Release'), required=True)
    parser.add_argument('--toolchain', choices=HOST.toolchains)
    parser.add_argument('--parallel', type=int)
    parser.add_argument('--clean', action='store_true', help='Rebuild from a clean build directory')
    parser.add_argument('--profiler', action='store_true', help='Use the RadRay profiler variant')
    lto = parser.add_mutually_exclusive_group()
    lto.add_argument('--lto', action='store_true', default=None, help='Enable LTO in Release (default)')
    lto.add_argument('--no-lto', dest='lto', action='store_false', help='Disable LTO and append -nolto')


def resolve_build_arguments(parser, args, props):
    args.toolchain = args.toolchain or props.get('lucioraNativeToolchain', HOST.toolchains[0])
    if args.toolchain not in HOST.toolchains:
        parser.error(f'Unsupported toolchain in local.properties: {args.toolchain}')
    if args.parallel is None:
        args.parallel = int(props.get('parallel', '8'))
    if args.parallel < 1:
        parser.error('--parallel must be positive')


def build_subdir(args):
    variant = args.config + ('-profiler' if args.profiler else '') + ('-nolto' if args.lto is False else '')
    return Path(HOST.triplet(args.toolchain)) / variant


def read_local_properties(root):
    properties = root / 'local.properties'
    values = {}
    if properties.is_file():
        for line in properties.read_text(encoding='utf-8-sig').splitlines():
            key, _, value = line.partition('=')
            if key.strip() and not key.lstrip().startswith(('#', '!')) and value.strip():
                values[key.strip()] = value.strip()
    return values


def run(arguments, cwd, environment=None, *, capture=False):
    env = os.environ if environment is None else environment
    executable = shutil.which(arguments[0], path=env.get('PATH'))
    if executable is None:
        raise RuntimeError(f'Required tool is not on PATH: {arguments[0]}')
    console = {}
    if HOST.windows:
        # MSVC /showIncludes and CMake must agree on the console code page.
        startup = subprocess.STARTUPINFO()
        startup.dwFlags = subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
        console = dict(creationflags=subprocess.CREATE_NEW_CONSOLE, startupinfo=startup)
    return subprocess.run([executable, *arguments[1:]], cwd=cwd, env=env, check=True,
                          stdout=subprocess.PIPE if capture else sys.stdout, stderr=sys.stderr,
                          encoding='utf-8', errors='replace', **console)


def msvc_environment():
    if os.environ.get('VSCMD_ARG_TGT_ARCH', '').lower() == 'x64' and shutil.which('cl'):
        return os.environ.copy()
    program_files = Path(os.environ.get('ProgramFiles(x86)', 'C:/Program Files (x86)'))
    installer = program_files / 'Microsoft Visual Studio/Installer/vswhere.exe'
    if not installer.is_file():
        raise RuntimeError('Install Visual Studio C++ x64 tools, or start an x64 Developer PowerShell.')
    installation = run([str(installer), '-latest', '-products', '*', '-requires',
                        'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath', '-utf8'],
                       installer.parent, capture=True).stdout.strip()
    devcmd = Path(installation) / 'Common7/Tools/VsDevCmd.bat'
    if not installation or not devcmd.is_file() or any(char in str(devcmd) for char in '"%!\r\n'):
        raise RuntimeError('Cannot locate a supported Visual Studio x64 developer environment.')
    comspec = os.environ.get('COMSPEC', 'C:/Windows/System32/cmd.exe')
    command = f'"{comspec}" /u /d /s /c ""{devcmd}" -no_logo -arch=x64 -host_arch=x64 >nul && set"'
    result = subprocess.run(command, capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)
    if result.returncode:
        raise RuntimeError('VsDevCmd failed; run from an x64 Developer PowerShell.')
    # Keep the captured environment private and normalize Windows' case-insensitive keys.
    env = {}
    for line in result.stdout.decode('utf-16-le').splitlines():
        key, sep, value = line.partition('=')
        if sep and key:
            env[key.upper()] = value
    return env


def native_environment(toolchain):
    env = msvc_environment() if HOST.windows else os.environ.copy()
    for tool in ('cmake', 'ninja', *COMPILERS[toolchain]):
        if not shutil.which(tool, path=env['PATH']):
            raise RuntimeError(f'Missing {tool} for {HOST.triplet(toolchain)}')
    return env


@contextmanager
def file_lock(path):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open('a+b') as lock:
        if HOST.windows:
            import msvcrt
            lock.seek(0)
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        yield
