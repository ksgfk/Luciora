import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from dependencies import check_source, git, load_lock, luisa_seed, restore_source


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

    def test_copy_uses_pinned_gitlinks_and_preserves_both_worktrees(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            (root / 'local.properties').write_text('luisaSourceDir=local source\n', encoding='utf-8')
            seed = luisa_seed(root)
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
            git(seed, 'update-index', '--cacheinfo', f'160000,{new_module},src/ext/library')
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
