"""Inspect and clean reproducible temporary files, stale build outputs and test caches."""

import argparse
from collections import defaultdict
from dataclasses import dataclass
import json
import os
from pathlib import Path
import re
import stat
import sys

from dependencies import load_lock
from host_platform import is_linked_dir_entry, is_linked_directory, remove_tree_safe

ROOT = Path(__file__).resolve().parents[1]

STANDARD_BUILD_DIRS = frozenset({
    'benchmarks', 'classes', 'cmake', 'generated', 'libs', 'loom', 'loom-cache',
    'native', 'native-dependencies', 'probes', 'processIncludeJars', 'reports',
    'resources', 'rhi', 'test-results', 'tmp',
})
STANDARD_BUILD_NATIVE_ENTRIES = frozenset({'stage', 'launch-spec.json'})
GRADLE_BUILD_DIRS = (
    'classes', 'generated', 'libs', 'processIncludeJars', 'reports',
    'resources', 'test-results', 'tmp',
)
RUN_CACHE_DIRS = ('.luciora', '.lwjgl', 'screenshots', 'logs', 'crash-reports')
CRASH_FILE_PATTERNS = ('hs_err_pid*', 'replay_pid*', '*.hprof')
ROOT_SCRATCH_PATTERNS = (*CRASH_FILE_PATTERNS, '*.lcsa')
SNAPSHOT_ID_RE = re.compile(r'^[0-9a-f]{64}$')
SKIP_PYCACHE_ROOTS = frozenset({'.git', '.gradle', 'benchmarks', 'build', 'external', 'run', 'runs'})


@dataclass(frozen=True)
class Category:
    name: str
    default: bool
    deep: bool
    summary: str


CATEGORIES = (
    Category('rhi-build', True, True,
             'RHI SDK intermediate build trees and stale/unlocked SDK installs under build/rhi/'),
    Category('benchmark-sandbox', True, True,
             'Per-session game/ sandboxes under benchmarks/*/*/game/ (keeps JSON, CSV, logs, .tracy and .jfr)'),
    Category('legacy-benchmarks', True, True,
             'Legacy benchmark outputs under build/benchmarks/ (canonical location is benchmarks/)'),
    Category('probes', True, True,
             'Scene gate probe outputs under build/probes/'),
    Category('runs-extra', True, True,
             'Ad-hoc experiment run directories under runs/ (keeps runs/scene/)'),
    Category('runs-cache', True, True,
             'Shader caches, screenshots, logs and crash dumps inside runs/scene/ (keeps saves/ and config/)'),
    Category('build-scratch', True, True,
             'Non-standard ad-hoc directories and loose files under build/, build/native/ and build/native-dependencies/'),
    Category('stage-old', True, True,
             'Superseded native stage snapshots under build/native/stage/ (keeps current.json targets)'),
    Category('misc', True, True,
             'Root/run logs, crash dumps, Python __pycache__ and .gradle/luisa-pre-migration-stages/'),
    Category('cmake', False, True,
             'Luciora CMake/Ninja build trees under build/cmake/ (keeps installed RHI SDKs)'),
    Category('gradle-build', False, True,
             'Gradle compiled outputs under build/ (keeps Loom caches, native stages and RHI SDKs)'),
    Category('benchmarks-all', False, False,
             'Benchmark run directories under benchmarks/ (including raw CSV, .tracy and .jfr)'),
    Category('runs-all', False, False,
             'All directories under runs/, including runs/scene/saves/LucioraSceneProbe'),
    Category('rhi-sdk', False, False,
             'Currently locked RHI SDK installs under build/rhi/ (requires tools/dependencies.py install to rebuild)'),
)
CATEGORY_MAP = {category.name: category for category in CATEGORIES}
DEFAULT_CATEGORIES = tuple(category.name for category in CATEGORIES if category.default)
DEEP_CATEGORIES = tuple(category.name for category in CATEGORIES if category.deep)


@dataclass(frozen=True)
class CleanTarget:
    category: str
    path: Path
    size: int
    is_dir: bool
    note: str = ''


def format_size(num_bytes):
    value = float(num_bytes)
    for unit in ('B', 'KiB', 'MiB', 'GiB', 'TiB'):
        if value < 1024.0 or unit == 'TiB':
            return f'{int(value)} {unit}' if unit == 'B' else f'{value:.2f} {unit}'
        value /= 1024.0
    return f'{num_bytes} B'


def entry_size(path):
    """Measure disk usage without traversing symlinks or Windows directory junctions."""
    try:
        if is_linked_directory(path):
            return 0
        info = path.lstat()
    except OSError:
        return 0
    if stat.S_ISLNK(info.st_mode):
        return 0
    if not stat.S_ISDIR(info.st_mode):
        return info.st_size
    total = 0
    stack = [str(path)]
    while stack:
        current = stack.pop()
        try:
            with os.scandir(current) as entries:
                for entry in entries:
                    try:
                        if is_linked_dir_entry(entry) or entry.is_symlink():
                            continue
                        if entry.is_dir(follow_symlinks=False):
                            stack.append(entry.path)
                        else:
                            total += entry.stat(follow_symlinks=False).st_size
                    except OSError:
                        continue
        except OSError:
            continue
    return total


def safe_remove(path, root):
    """Delete a file, link or directory inside root without traversing into link targets."""
    resolved_root = root.resolve()
    parent_resolved = path.parent.resolve()
    if parent_resolved != resolved_root and resolved_root not in parent_resolved.parents:
        raise ValueError(f'Refusing to remove path outside workspace root: {path}')
    remove_tree_safe(path)


def _prune_empty_dirs(directory, stop_at):
    current = directory
    stop_resolved = stop_at.resolve()
    while current.exists() and current.resolve() != stop_resolved:
        if is_linked_directory(current):
            break
        try:
            if any(current.iterdir()):
                break
            current.rmdir()
        except OSError:
            break
        current = current.parent


def _sorted_by_mtime_desc(paths):
    def key(item):
        try:
            return item.lstat().st_mtime
        except OSError:
            return 0.0
    return sorted(paths, key=key, reverse=True)


def _locked_rhi_keep_names(root):
    entries = load_lock(root)
    return {
        'deps',
        'gpu-' + entries['radray']['commit'],
        'luisa-' + entries['luisa']['commit'],
    }


def _add_target(targets, seen, category, path, note=''):
    normalized = os.path.normcase(os.path.abspath(str(path)))
    if normalized in seen:
        return
    if not os.path.lexists(path):
        return
    seen.add(normalized)
    is_dir = not is_linked_directory(path) and not path.is_symlink() and path.is_dir()
    targets.append(CleanTarget(category, path, entry_size(path), is_dir, note))


def _collect_rhi(root, selected, targets, seen):
    rhi_root = root / 'build/rhi'
    if not rhi_root.is_dir():
        return
    keep_names = _locked_rhi_keep_names(root)
    for triplet in sorted(rhi_root.iterdir()):
        if not triplet.is_dir() or is_linked_directory(triplet):
            if 'rhi-build' in selected:
                _add_target(targets, seen, 'rhi-build', triplet, 'unexpected entry in build/rhi')
            continue
        for variant in sorted(triplet.iterdir()):
            if not variant.is_dir() or is_linked_directory(variant):
                if 'rhi-build' in selected:
                    _add_target(targets, seen, 'rhi-build', variant, 'unexpected entry in build/rhi')
                continue
            children = sorted(variant.iterdir())
            if not children:
                if 'rhi-build' in selected:
                    _add_target(targets, seen, 'rhi-build', variant, 'empty rhi variant directory')
                continue
            has_locked_sdk = any(child.name in keep_names and child.name != 'deps' for child in children)
            for child in children:
                is_locked = child.name in keep_names and (child.name != 'deps' or has_locked_sdk)
                if is_locked:
                    if 'rhi-sdk' in selected:
                        _add_target(targets, seen, 'rhi-sdk', child, 'locked RHI SDK install')
                elif 'rhi-build' in selected:
                    note = ('intermediate build tree'
                            if child.name in ('luisa', 'gpu', 'deps-build')
                            else 'stale/unlocked RHI artifact')
                    _add_target(targets, seen, 'rhi-build', child, note)


def _collect_kept_dir(root, rel_dir, category, keep_recent, targets, seen):
    folder = root / rel_dir
    if not folder.is_dir():
        return
    entries = list(folder.iterdir())
    dirs = _sorted_by_mtime_desc([entry for entry in entries if entry.is_dir() and not is_linked_directory(entry)])
    files = [entry for entry in entries if not entry.is_dir() or is_linked_directory(entry)]
    for entry in dirs[keep_recent:]:
        _add_target(targets, seen, category, entry)
    for entry in files:
        _add_target(targets, seen, category, entry)


def _collect_runs(root, selected, targets, seen):
    runs_root = root / 'runs'
    if not runs_root.is_dir():
        return
    if 'runs-all' in selected:
        for entry in sorted(runs_root.iterdir()):
            _add_target(targets, seen, 'runs-all', entry)
        return
    for entry in sorted(runs_root.iterdir()):
        if entry.name == 'scene':
            if 'runs-cache' in selected and entry.is_dir() and not is_linked_directory(entry):
                for name in RUN_CACHE_DIRS:
                    _add_target(targets, seen, 'runs-cache', entry / name)
                for pattern in CRASH_FILE_PATTERNS:
                    for match in sorted(entry.glob(pattern)):
                        _add_target(targets, seen, 'runs-cache', match)
        elif 'runs-extra' in selected:
            _add_target(targets, seen, 'runs-extra', entry)


def _collect_build_scratch(root, targets, seen):
    build_root = root / 'build'
    if not build_root.is_dir():
        return
    for entry in sorted(build_root.iterdir()):
        if entry.is_dir() and not is_linked_directory(entry):
            if entry.name not in STANDARD_BUILD_DIRS:
                _add_target(targets, seen, 'build-scratch', entry, 'non-standard build directory')
        else:
            _add_target(targets, seen, 'build-scratch', entry, 'loose file in build/')

    native_root = build_root / 'native'
    if native_root.is_dir():
        for entry in sorted(native_root.iterdir()):
            if entry.name not in STANDARD_BUILD_NATIVE_ENTRIES:
                _add_target(targets, seen, 'build-scratch', entry, 'legacy build/native entry')

    deps_root = build_root / 'native-dependencies'
    if deps_root.is_dir():
        for entry in sorted(deps_root.iterdir()):
            if entry.name != 'dependencies.lock':
                _add_target(targets, seen, 'build-scratch', entry, 'legacy build/native-dependencies entry')


def _read_current_snapshot_id(stage_dir):
    pointer = stage_dir / 'current.json'
    if not pointer.is_file():
        return None
    try:
        data = json.loads(pointer.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return None
    content = data.get('contentId') if isinstance(data, dict) else None
    return content if isinstance(content, str) and SNAPSHOT_ID_RE.fullmatch(content) else None


def _collect_stage_old(root, keep_extra, targets, seen):
    stage_root = root / 'build/native/stage'
    if not stage_root.is_dir():
        return
    for pointer in sorted(stage_root.rglob('current.json')):
        stage_dir = pointer.parent
        active_id = _read_current_snapshot_id(stage_dir)
        if active_id is None:
            continue
        superseded = []
        for entry in sorted(stage_dir.iterdir()):
            if entry.name in ('current.json', active_id):
                continue
            if entry.name.startswith('.stage-'):
                _add_target(targets, seen, 'stage-old', entry, 'leftover staging temp')
            elif entry.is_dir() and SNAPSHOT_ID_RE.fullmatch(entry.name):
                superseded.append(entry)
        for old in _sorted_by_mtime_desc(superseded)[keep_extra:]:
            _add_target(targets, seen, 'stage-old', old, 'superseded native snapshot')


def _collect_misc(root, targets, seen):
    _add_target(targets, seen, 'misc', root / 'logs', 'root logs')
    _add_target(targets, seen, 'misc', root / '.gradle/luisa-pre-migration-stages', 'pre-migration gradle backup')
    for pattern in ROOT_SCRATCH_PATTERNS:
        for match in sorted(root.glob(pattern)):
            _add_target(targets, seen, 'misc', match, 'root crash/scratch file')

    # Clean only logs and crash dumps in run/; never touch run/saves, config, options, mods or screenshots.
    run_dir = root / 'run'
    if run_dir.is_dir():
        for name in ('logs', 'crash-reports'):
            _add_target(targets, seen, 'misc', run_dir / name, 'run logs/crash-reports')
        for pattern in CRASH_FILE_PATTERNS:
            for match in sorted(run_dir.glob(pattern)):
                _add_target(targets, seen, 'misc', match, 'run crash dump')

    for current, dirs, _files in os.walk(root):
        rel_parts = Path(current).relative_to(root).parts
        if not rel_parts:
            dirs[:] = [name for name in dirs if name not in SKIP_PYCACHE_ROOTS]
        if '__pycache__' in dirs:
            _add_target(targets, seen, 'misc', Path(current) / '__pycache__', 'Python bytecode cache')
            dirs.remove('__pycache__')


def _collect_benchmark_sandboxes(root, targets, seen):
    bench_root = root / 'benchmarks'
    if not bench_root.is_dir():
        return
    for run_dir in sorted(bench_root.iterdir()):
        if not run_dir.is_dir() or is_linked_directory(run_dir):
            continue
        for session_dir in sorted(run_dir.iterdir()):
            if not session_dir.is_dir() or is_linked_directory(session_dir):
                continue
            sandbox = session_dir / 'game'
            if os.path.lexists(sandbox):
                _add_target(targets, seen, 'benchmark-sandbox', sandbox, 'benchmark game sandbox')


def collect_targets(root, selected, *, keep_benchmarks=0, keep_probes=0, keep_stage=0):
    targets = []
    seen = set()
    if 'rhi-build' in selected or 'rhi-sdk' in selected:
        _collect_rhi(root, selected, targets, seen)
    if 'benchmarks-all' in selected:
        _collect_kept_dir(root, 'benchmarks', 'benchmarks-all', keep_benchmarks, targets, seen)
    elif 'benchmark-sandbox' in selected:
        _collect_benchmark_sandboxes(root, targets, seen)
    if 'legacy-benchmarks' in selected:
        _collect_kept_dir(root, 'build/benchmarks', 'legacy-benchmarks', keep_benchmarks, targets, seen)
    if 'probes' in selected:
        _collect_kept_dir(root, 'build/probes', 'probes', keep_probes, targets, seen)
    if {'runs-all', 'runs-extra', 'runs-cache'} & selected:
        _collect_runs(root, selected, targets, seen)
    if 'build-scratch' in selected:
        _collect_build_scratch(root, targets, seen)
    if 'stage-old' in selected:
        _collect_stage_old(root, keep_stage, targets, seen)
    if 'misc' in selected:
        _collect_misc(root, targets, seen)
    if 'cmake' in selected:
        cmake_root = root / 'build/cmake'
        if cmake_root.is_dir():
            for entry in sorted(cmake_root.iterdir()):
                _add_target(targets, seen, 'cmake', entry)
    if 'gradle-build' in selected:
        for name in GRADLE_BUILD_DIRS:
            _add_target(targets, seen, 'gradle-build', root / 'build' / name)
    return targets


def parse_category_list(raw):
    items = []
    for chunk in raw:
        for name in chunk.split(','):
            name = name.strip()
            if not name:
                continue
            if name not in CATEGORY_MAP:
                raise ValueError(f'Unknown category {name!r}. Valid: {", ".join(CATEGORY_MAP)}')
            items.append(name)
    return items


def resolve_categories(args):
    if args.only:
        selected = set(parse_category_list(args.only))
    else:
        selected = set(DEEP_CATEGORIES if args.deep else DEFAULT_CATEGORIES)
    if args.include:
        selected.update(parse_category_list(args.include))
    if args.exclude:
        selected.difference_update(parse_category_list(args.exclude))
    return selected


def print_categories():
    print('Available categories (* = default safe, + = included in --deep):')
    for category in CATEGORIES:
        marker = '*' if category.default else ('+' if category.deep else ' ')
        print(f'  [{marker}] {category.name:18s}  {category.summary}')


def print_report(root, targets, *, verbose=False, applied=False, errors=()):
    by_category = defaultdict(list)
    for target in targets:
        by_category[target.category].append(target)

    total_bytes = sum(target.size for target in targets)
    mode = 'CLEANED' if applied else 'DRY-RUN'
    print(f'[{mode}] {len(targets)} target(s), {format_size(total_bytes)} total')
    if not targets:
        print('Nothing to clean for the selected categories.')
        return

    ordered = [category.name for category in CATEGORIES if category.name in by_category]
    for name in ordered:
        items = sorted(by_category[name], key=lambda item: (-item.size, str(item.path)))
        subtotal = sum(item.size for item in items)
        print(f'  {name:18s}  {format_size(subtotal):>10s}  ({len(items)} item(s))')
        shown = items if verbose else items[:5]
        for item in shown:
            rel = item.path.relative_to(root).as_posix() + ('/' if item.is_dir else '')
            suffix = f'  [{item.note}]' if verbose and item.note else ''
            print(f'    {format_size(item.size):>10s}  {rel}{suffix}')
        if not verbose and len(items) > len(shown):
            print(f'    ... and {len(items) - len(shown)} more (use --verbose to list all)')

    if errors:
        print(f'Warnings ({len(errors)} item(s) could not be removed):', file=sys.stderr)
        for path, message in errors:
            print(f'  {path}: {message}', file=sys.stderr)
    elif not applied:
        print('Run again with --apply to delete the listed targets.')


def execute_clean(root, targets):
    removed = []
    errors = []
    prune_candidates = set()
    for target in targets:
        try:
            safe_remove(target.path, root)
            removed.append(target)
            if target.category in ('rhi-build', 'rhi-sdk'):
                prune_candidates.add(target.path.parent)
        except OSError as failure:
            errors.append((target.path.relative_to(root).as_posix(), str(failure)))
    rhi_root = root / 'build/rhi'
    if rhi_root.is_dir():
        for directory in sorted(prune_candidates, key=lambda item: len(item.parts), reverse=True):
            _prune_empty_dirs(directory, rhi_root)
    return removed, errors


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--apply', action='store_true',
                        help='Actually delete matched files and directories (default is dry-run preview)')
    parser.add_argument('--deep', action='store_true',
                        help='Include cmake and gradle-build in addition to default safe categories')
    parser.add_argument('--only', action='append', default=[],
                        help='Clean only the given comma-separated categories')
    parser.add_argument('--include', action='append', default=[],
                        help='Add comma-separated categories to the selected set')
    parser.add_argument('--exclude', action='append', default=[],
                        help='Exclude comma-separated categories from the selected set')
    parser.add_argument('--keep-benchmarks', type=int, default=0,
                        help='Keep the N most recently modified directories in benchmarks/ or build/benchmarks/')
    parser.add_argument('--keep-probes', type=int, default=0,
                        help='Keep the N most recently modified directories in build/probes/')
    parser.add_argument('--keep-stage', type=int, default=0,
                        help='Keep N extra superseded snapshots per stage directory besides current.json')
    parser.add_argument('--verbose', action='store_true',
                        help='Print every matched path instead of top entries per category')
    parser.add_argument('--list-categories', action='store_true',
                        help='Show available cleanup categories and exit')
    return parser


def main(argv=None, root=ROOT):
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.list_categories:
        print_categories()
        return 0
    for flag, value in (('--keep-benchmarks', args.keep_benchmarks),
                        ('--keep-probes', args.keep_probes),
                        ('--keep-stage', args.keep_stage)):
        if value < 0:
            parser.error(f'{flag} must be non-negative')
    selected = resolve_categories(args)
    targets = collect_targets(
        root, selected,
        keep_benchmarks=args.keep_benchmarks,
        keep_probes=args.keep_probes,
        keep_stage=args.keep_stage,
    )
    if not args.apply:
        print_report(root, targets, verbose=args.verbose, applied=False)
        return 0
    removed, errors = execute_clean(root, targets)
    print_report(root, removed, verbose=args.verbose, applied=True, errors=errors)
    return 1 if errors else 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError) as failure:
        print(f'error: {failure}', file=sys.stderr)
        sys.exit(1)
