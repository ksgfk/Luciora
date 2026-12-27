import json
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from dependencies import (SHARED_DEPS, cache_matches, check_source, default_lto_enabled, git, load_lock,
                          local_source_dir, resolve_lto, resolve_source_dir, restore, restore_source,
                          sdk_dir, shared_deps_prefixes)


class DependencyTest(unittest.TestCase):
    def test_single_lock_requires_both_full_revisions(self):
        root = Path(__file__).resolve().parents[2]
        entries = load_lock(root)
        self.assertEqual(set(entries), {'radray', 'luisa'})
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'dependencies.lock.json'
            for broken in ({'luisa': entries['luisa']},
                           {**entries, 'radray': {**entries['radray'], 'commit': 'master'}},
                           {**entries, 'luisa': {**entries['luisa'], 'commit': 'abc1234'}}):
                path.write_text(json.dumps({'schemaVersion': 1, 'dependencies': broken}), encoding='utf-8')
                with self.assertRaises(ValueError):
                    load_lock(path.parent)

    @staticmethod
    def commit(source, text):
        (source / 'file.txt').write_text(text, encoding='utf-8')
        git(source, 'add', 'file.txt')
        git(source, '-c', 'user.name=Test', '-c', 'user.email=test@example.com',
            '-c', 'commit.gpgSign=false', 'commit', '--quiet', '-m', text)
        return git(source, 'rev-parse', 'HEAD')

    def test_local_source_dirs_verify_in_place_without_creating_external(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            local_luisa = root / 'local-luisa'
            module = local_luisa / 'src/ext/library'
            for repo in (local_luisa, module):
                subprocess.run(['git', 'init', '--quiet', str(repo)], check=True)
                git(repo, 'config', 'core.autocrlf', 'false')
            pinned = self.commit(module, 'pinned')
            git(local_luisa, 'config', '-f', '.gitmodules', 'submodule.lib.path', 'src/ext/library')
            git(local_luisa, 'config', '-f', '.gitmodules', 'submodule.lib.url', 'https://example.invalid/lib.git')
            git(local_luisa, 'add', '.gitmodules')
            git(local_luisa, 'update-index', '--add', '--cacheinfo', f'160000,{pinned},src/ext/library')
            revision = self.commit(local_luisa, 'first')
            git(local_luisa, 'submodule', '--quiet', 'init')

            local_radray = root / 'local-radray'
            subprocess.run(['git', 'init', '--quiet', str(local_radray)], check=True)
            git(local_radray, 'config', 'core.autocrlf', 'false')
            radray_rev = self.commit(local_radray, 'radray')

            self.assertIsNone(local_source_dir(root, 'luisa'))
            self.assertEqual(resolve_source_dir(root, 'luisa'), root / 'external/LuisaCompute')
            self.assertEqual(resolve_source_dir(root, 'radray'), root / 'external/RadRay')

            (root / 'local.properties').write_text(
                f'# comment\nluisaSourceDir={local_luisa.as_posix()}\nradraySourceDir={local_radray.as_posix()}\n',
                encoding='utf-8')
            self.assertEqual(resolve_source_dir(root, 'luisa'), local_luisa)
            self.assertEqual(resolve_source_dir(root, 'radray'), local_radray)

            entry = {'repository': 'https://example.invalid/luisa.git', 'commit': revision}
            restore(root, 'luisa', entry, False)
            self.assertFalse((root / 'external').exists())

            with self.assertRaisesRegex(ValueError, 'Expected clean'):
                restore(root, 'luisa', {**entry, 'commit': '0' * 40}, False)
            self.assertFalse((root / 'external').exists())

            (local_luisa / 'file.txt').write_text('dirty edit', encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'Expected clean'):
                restore(root, 'luisa', entry, False)
            self.assertEqual((local_luisa / 'file.txt').read_text(encoding='utf-8'), 'dirty edit')
            self.assertFalse((root / 'external').exists())

            check_source(local_radray, radray_rev)

    def test_external_fallback_restores_pinned_gitlinks_and_preserves_dirty_guard(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            seed = root / 'seed'
            module = seed / 'src/ext/library'
            target = root / 'external/LuisaCompute'
            for repo in (seed, module):
                subprocess.run(['git', 'init', '--quiet', str(repo)], check=True)
                git(repo, 'config', 'core.autocrlf', 'false')
            pinned = self.commit(module, 'pinned')
            git(seed, 'config', '-f', '.gitmodules', 'submodule.lib.path', 'src/ext/library')
            git(seed, 'config', '-f', '.gitmodules', 'submodule.lib.url', 'https://example.invalid/lib.git')
            git(seed, 'add', '.gitmodules')
            git(seed, 'update-index', '--add', '--cacheinfo', f'160000,{pinned},src/ext/library')
            revision = self.commit(seed, 'first')
            new_module = self.commit(module, 'later')
            git(seed, 'update-index', '--add', '--cacheinfo', f'160000,{new_module},src/ext/library')
            latest = self.commit(seed, 'second')
            (seed / 'file.txt').write_text('local edit', encoding='utf-8')
            entry = {'repository': 'https://example.invalid/luisa.git', 'commit': revision}

            restore_source(target, entry, seed)
            check_source(target, revision)
            self.assertEqual(git(target / 'src/ext/library', 'rev-parse', 'HEAD'), pinned)
            self.assertEqual(git(seed, 'rev-parse', 'HEAD'), latest)
            self.assertEqual(git(module, 'rev-parse', 'HEAD'), new_module)
            self.assertEqual((seed / 'file.txt').read_text(encoding='utf-8'), 'local edit')
            restore_source(target, entry, root / 'missing')
            (target / 'file.txt').write_text('keep', encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'dirty'):
                restore_source(target, {**entry, 'commit': latest}, seed)
            self.assertEqual((target / 'file.txt').read_text(encoding='utf-8'), 'keep')
            (target / 'file.txt').write_text('first', encoding='utf-8')
            restore_source(target, {**entry, 'commit': latest}, seed)
            self.assertEqual(git(target / 'src/ext/library', 'rev-parse', 'HEAD'), new_module)

    def test_sdk_dir_routes_lto_and_nolto_variants(self):
        root = Path(__file__).resolve().parents[2]
        self.assertTrue(default_lto_enabled(root))
        default_release = SimpleNamespace(config='Release', profiler=False, toolchain='clang-cl')
        self.assertTrue(resolve_lto(root, default_release))
        self.assertEqual(sdk_dir(root, default_release).name, 'Release')
        nolto_release = SimpleNamespace(config='Release', profiler=False, toolchain='clang-cl', lto=False)
        self.assertFalse(resolve_lto(root, nolto_release))
        self.assertEqual(sdk_dir(root, nolto_release).name, 'Release-nolto')
        prof_nolto = SimpleNamespace(config='Release', profiler=True, toolchain='clang-cl', lto=False)
        self.assertEqual(sdk_dir(root, prof_nolto).name, 'Release-profiler-nolto')
        debug_lto = SimpleNamespace(config='Debug', profiler=False, toolchain='clang-cl', lto=True)
        self.assertFalse(resolve_lto(root, debug_lto))
        self.assertEqual(sdk_dir(root, debug_lto).name, 'Debug')

    def test_shared_deps_prefixes_and_luisa_cache_invalidation(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            base = root / 'sdk'
            prefixes = shared_deps_prefixes(base, 'windows-x64-clangcl', 'Release')
            self.assertEqual(
                [path.relative_to(base).as_posix() for path in prefixes],
                [f'deps/{pkg}/windows-x64-clangcl/Release' for pkg in SHARED_DEPS],
            )
            project = root / 'luisa-project'
            source = root / 'luisa-src'
            deps = base / 'deps'
            binary = root / 'build'
            binary.mkdir()
            cache = binary / 'CMakeCache.txt'
            cache.write_text(
                f'CMAKE_HOME_DIRECTORY:INTERNAL={project.as_posix()}\n'
                f'LUISA_SOURCE_DIR:PATH={source.as_posix()}\n'
                f'LUCIORA_SHARED_DEPS_ROOT:PATH={deps.as_posix()}\n'
                'LUISA_COMPUTE_USE_SYSTEM_SPDLOG:BOOL=ON\n',
                encoding='utf-8',
            )
            self.assertTrue(cache_matches(binary, project, source, deps))
            self.assertFalse(cache_matches(binary, project, source, root / 'other-deps'))
            cache.write_text(
                f'CMAKE_HOME_DIRECTORY:INTERNAL={project.as_posix()}\n'
                f'LUISA_SOURCE_DIR:PATH={source.as_posix()}\n'
                f'LUCIORA_SHARED_DEPS_ROOT:PATH={deps.as_posix()}\n'
                'LUISA_COMPUTE_USE_SYSTEM_SPDLOG:BOOL=OFF\n',
                encoding='utf-8',
            )
            self.assertFalse(cache_matches(binary, project, source, deps))
