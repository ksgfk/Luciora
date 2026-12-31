"""Clean Luciora's generated files without starting Gradle, CMake or the game."""

import argparse
from fnmatch import fnmatch
import os
from pathlib import Path
import shutil
import stat
import sys


ROOT = Path(__file__).resolve().parents[1]
BUILD_CACHES = {'luciora_sdk', 'loom-cache'}
JVM_DUMPS = ('hs_err_pid*', 'replay_pid*', '*.hprof')


def is_link(path):
    # On Windows a directory junction need not be a symbolic link.
    info = path.lstat()
    return stat.S_ISLNK(info.st_mode) or (os.name == 'nt' and bool(info.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT))


def protected_paths(root):
    # A local checkout or game directory may have been placed under a build output.
    paths = [root / name for name in ('run', 'runs', 'external', 'benchmarks', '.idea', '.vscode')]
    paths.append(Path(os.environ.get('GRADLE_USER_HOME') or Path.home() / '.gradle'))
    for properties in (root / 'local.properties', root / 'gradle.properties'):
        if not properties.is_file():
            continue
        for line in properties.read_text(encoding='utf-8-sig').splitlines():
            key, _, value = line.partition('=')
            if key.strip() in ('gameRunDir', 'harnessRunDir', 'luisaSourceDir', 'radraySourceDir') and value.strip():
                paths.append(root / value.strip())
    return {path.resolve() for path in paths}


def python_caches(directory):
    for path in directory.iterdir():
        if path.name.startswith('.') or is_link(path) or not path.is_dir():
            continue
        if path.name == '__pycache__':
            yield path
        else:
            yield from python_caches(path)


def targets(root, full, protected):
    for path in root.iterdir():
        if is_link(path):
            continue
        if path.is_file():
            if any(fnmatch(path.name, pattern) for pattern in JVM_DUMPS):
                yield path
        elif path.name == 'build' and (not full or any(path in p.parents for p in protected)):
            for output in path.iterdir():
                if (full or output.name.lower() not in BUILD_CACHES) and not is_link(output):
                    yield output
        elif path.name in ('build', 'out', 'logs', 'crash-reports', '__pycache__') or (full and path.name == '.gradle'):
            yield path
        elif path.name in ('tools', 'src', 'native'):
            yield from python_caches(path)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument('--all', action='store_true', help='Also remove the SDK and project Gradle/Loom caches')
    parser.add_argument('--dry-run', action='store_true', help='List targets without deleting anything')
    args = parser.parse_args(argv)
    protected = protected_paths(ROOT)
    paths = sorted(targets(ROOT, args.all, protected))
    if not paths:
        print('Nothing to clean.')
    for path in paths:
        if any(path == p or path in p.parents or p in path.parents for p in protected):
            print('Keeping protected path:', path.relative_to(ROOT).as_posix())
            continue
        label = path.relative_to(ROOT).as_posix()
        if label == 'build':
            label += '/ (including luciora_sdk and loom-cache)'
        print('Would remove:' if args.dry_run else 'Removing:', label)
        if args.dry_run:
            continue
        if path.is_dir():
            shutil.rmtree(path)
        else:
            path.unlink()


if __name__ == '__main__':
    try:
        main()
    except OSError as failure:
        print(f'error: {failure}', file=sys.stderr)
        if isinstance(failure, PermissionError):
            print('Close the game and IDE, stop Gradle daemons with gradlew --stop, then retry.', file=sys.stderr)
        sys.exit(1)
