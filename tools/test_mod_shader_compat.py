"""Run the synthetic Mod pixel tests and reject native validation warnings on either backend."""
from pathlib import Path
import re
import subprocess
import tempfile

from host_platform import supported_backends
from benchmark import ROOT, confirmed_backends, gradle_command, process_options


def check_log(log):
    native_log = log.read_text(encoding='utf-8', errors='replace')
    ready = confirmed_backends(native_log, validation=True)
    problems = [line.strip() for line in native_log.splitlines()
                if re.match(r'^\[[\d :.\-]+\]\[(?:warning|error|critical)\]', line)]
    if problems:
        raise RuntimeError(f'{len(problems)} native warnings or errors in {log}\n' + '\n'.join(problems[:8]))
    if ready != set(supported_backends()):
        raise RuntimeError(f'Missing validated device sessions in {log}: observed {sorted(ready)}')


def main():
    verification = ROOT / 'build/verification'
    verification.mkdir(parents=True, exist_ok=True)
    log = Path(tempfile.mkdtemp(prefix='mod-shader-', dir=verification)) / 'native.log'
    command = gradle_command('nativeTestDebug', '--tests', 'dev.luciora.bridge.NativeModShaderCompatTest',
                             '-Dluciora.rhi.validation=true', '-x', 'vulkanSurfaceTestDebug')
    print(f'Running synthetic Mod shader tests: {log}', flush=True)
    with log.open('wb') as output:
        completed = subprocess.run(command, cwd=ROOT, stdout=output, stderr=subprocess.STDOUT, **process_options())
    if completed.returncode:
        raise SystemExit(f'Mod shader pixel tests failed. See {log}')
    check_log(log)
    print(f'Pixel tests passed on {", ".join(supported_backends())} with zero native warnings and errors.')


if __name__ == '__main__':
    main()
