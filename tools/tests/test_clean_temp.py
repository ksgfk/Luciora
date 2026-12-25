import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from contextlib import redirect_stdout

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import clean_temp
from host_platform import (HOST, is_linked_dir_entry, is_linked_directory, link_directory,
                           remove_tree_safe, unlink_directory)


def _touch(path, content=b'x'):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(content)
    return path


class CleanTempTest(unittest.TestCase):
    RADRAY_COMMIT = 'a' * 40
    LUISA_COMMIT = 'b' * 40
    OLD_COMMIT = 'c' * 40

    def _write_lock(self, root):
        lock = {
            'schemaVersion': 1,
            'dependencies': {
                'radray': {'repository': 'https://example.invalid/RadRay.git', 'commit': self.RADRAY_COMMIT},
                'luisa': {'repository': 'https://example.invalid/LuisaCompute.git', 'commit': self.LUISA_COMMIT},
            },
        }
        (root / 'dependencies.lock.json').write_text(json.dumps(lock), encoding='utf-8')

    def test_default_safe_clean_preserves_locked_sdks_active_stage_and_saves(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self._write_lock(root)

            # Locked RHI SDK installs (must be preserved by default)
            rel_rhi = root / 'build/rhi/windows-x64-clangcl/Release'
            locked_gpu = _touch(rel_rhi / f'gpu-{self.RADRAY_COMMIT}/lib/radray.lib', b'1' * 32)
            locked_luisa = _touch(rel_rhi / f'luisa-{self.LUISA_COMMIT}/bin/luisa-core.dll', b'2' * 32)
            locked_deps = _touch(rel_rhi / 'deps/fmt/fmt.lib', b'3' * 16)

            # RHI intermediate build trees and stale installs (must be removed)
            build_luisa = _touch(rel_rhi / 'luisa/CMakeFiles/a.obj', b'4' * 64)
            build_gpu = _touch(rel_rhi / 'gpu/CMakeFiles/b.obj', b'5' * 64)
            build_deps = _touch(rel_rhi / 'deps-build/fmt/c.obj', b'6' * 64)
            stale_gpu = _touch(rel_rhi / f'gpu-{self.OLD_COMMIT}/lib/old.lib', b'7' * 64)
            stale_compiler = _touch(rel_rhi / 'compiler/x.obj', b'8' * 64)
            stale_linux = _touch(root / f'build/rhi/linux-x64-gcc/Release/{self.OLD_COMMIT}/lib.a', b'9' * 64)
            stale_linux_host = _touch(root / 'build/rhi/linux-x64-gcc/Release/host/x.o', b'0' * 64)

            # Native stages: active kept, superseded + leftover .stage-* removed
            stage = root / 'build/native/stage/windows-x86_64/clang-cl/Release'
            active_id = '1' * 64
            old_id = '2' * 64
            _touch(stage / 'current.json', json.dumps({'schemaVersion': 1, 'contentId': active_id}).encode())
            active_dll = _touch(stage / active_id / 'luciora-scene.dll', b'active')
            old_dll = _touch(stage / old_id / 'luciora-scene.dll', b'old')
            leftover = _touch(stage / '.stage-temp/part', b'tmp')

            # Build scratch vs standard build outputs
            scratch_dir = _touch(root / 'build/m2p11prof/data.bin', b'scratch')
            scratch_file = _touch(root / 'build/debug.log', b'log')
            legacy_native = _touch(root / 'build/native/scene/old.dll', b'legacy')
            legacy_deps = _touch(root / 'build/native-dependencies/windows-x86_64/old.txt', b'legacy')
            lock_file = _touch(root / 'build/native-dependencies/dependencies.lock', b'')
            launch_spec = _touch(root / 'build/native/launch-spec.json', b'{}')
            cmake_file = _touch(root / 'build/cmake/windows-x64-clangcl/Release/build.ninja', b'ninja')
            gradle_jar = _touch(root / 'build/libs/luciora.jar', b'jar')

            # Runs and user saves
            user_save = _touch(root / 'run/saves/Tideworn/level.dat', b'world')
            user_cfg = _touch(root / 'run/config/luciora.json', b'{}')
            user_shot = _touch(root / 'run/screenshots/nice.png', b'png')
            run_log = _touch(root / 'run/logs/latest.log', b'log')
            scene_save = _touch(root / 'runs/scene/saves/LucioraSceneProbe/level.dat', b'probe')
            scene_opt = _touch(root / 'runs/scene/options.txt', b'opt')
            scene_cache = _touch(root / 'runs/scene/.luciora/shader-cache/a.bin', b'cache')
            scene_crash = _touch(root / 'runs/scene/hs_err_pid123.log', b'crash')
            extra_run = _touch(root / 'runs/scene-d3d12/.luciora/a.bin', b'extra')

            # Canonical benchmarks/ results (kept by default, including .tracy/.jfr; only game/ sandbox is cleaned)
            bench_session = root / 'benchmarks/20261225-run/1-vanilla-modern-d3d12'
            bench_verified = _touch(bench_session / 'verified.json', b'{}')
            bench_tracy = _touch(bench_session / 'frame.tracy', b'tracy-data')
            bench_jfr = _touch(bench_session / 'frame.jfr', b'jfr-data')
            bench_csv = _touch(bench_session / 'flight.csv', b'csv-data')
            bench_sandbox = _touch(bench_session / 'game/.luciora/natives/dxcompiler.dll', b'dll')
            legacy_bench = _touch(root / 'build/benchmarks/old-run/summary.json', b'old')

            # Misc and gradle caches
            loom_cache = _touch(root / '.gradle/loom-cache/launch.cfg', b'loom')
            pre_mig = _touch(root / '.gradle/luisa-pre-migration-stages/old.dll', b'old')
            pycache = _touch(root / 'tools/__pycache__/foo.pyc', b'pyc')

            # Dry-run must not delete anything
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = clean_temp.main([], root=root)
            self.assertEqual(rc, 0)
            self.assertIn('[DRY-RUN]', buf.getvalue())
            self.assertTrue(build_luisa.exists())
            self.assertTrue(extra_run.exists())

            # Apply safe default cleanup
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = clean_temp.main(['--apply'], root=root)
            self.assertEqual(rc, 0)
            self.assertIn('[CLEANED]', buf.getvalue())

            # Preserved items
            for kept in (locked_gpu, locked_luisa, locked_deps, active_dll, lock_file, launch_spec,
                         cmake_file, gradle_jar, user_save, user_cfg, user_shot, scene_save,
                         scene_opt, loom_cache, bench_verified, bench_tracy, bench_jfr, bench_csv):
                self.assertTrue(kept.exists(), f'Expected to preserve {kept}')

            # Removed items
            for gone in (build_luisa, build_gpu, build_deps, stale_gpu, stale_compiler, stale_linux,
                         stale_linux_host, old_dll, leftover, scratch_dir, scratch_file, legacy_native,
                         legacy_deps, run_log, scene_cache, scene_crash, extra_run, pre_mig, pycache,
                         bench_sandbox, legacy_bench):
                self.assertFalse(gone.exists(), f'Expected to remove {gone}')
            # Empty stale RHI triplet pruned
            self.assertFalse((root / 'build/rhi/linux-x64-gcc').exists())

            # Deep mode removes cmake and gradle-build but still preserves locked RHI SDKs and saves
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = clean_temp.main(['--deep', '--apply'], root=root)
            self.assertEqual(rc, 0)
            self.assertFalse(cmake_file.exists())
            self.assertFalse(gradle_jar.exists())
            self.assertTrue(locked_gpu.exists())
            self.assertTrue(locked_luisa.exists())
            self.assertTrue(scene_save.exists())

            # Explicit benchmarks-all removes canonical benchmarks/ directories
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = clean_temp.main(['--only', 'benchmarks-all', '--apply'], root=root)
            self.assertEqual(rc, 0)
            self.assertFalse(bench_tracy.exists())
            self.assertFalse(bench_jfr.exists())

            # Explicit rhi-sdk removes locked SDKs and prunes empty parents
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = clean_temp.main(['--only', 'rhi-sdk', '--apply'], root=root)
            self.assertEqual(rc, 0)
            self.assertFalse(locked_gpu.exists())
            self.assertFalse(locked_luisa.exists())
            self.assertFalse(locked_deps.exists())
            self.assertFalse((root / 'build/rhi/windows-x64-clangcl').exists())

    def test_linked_saves_mount_is_unlinked_without_deleting_real_saves(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self._write_lock(root)
            real_saves = root / 'run/saves'
            world_file = _touch(real_saves / 'Tideworn/level.dat', b'precious-world-data')

            crashed_bench = root / 'build/benchmarks/crashed-run/round-1/game'
            crashed_bench.mkdir(parents=True)
            _touch(crashed_bench / 'bench.log', b'log')
            link_directory(real_saves, crashed_bench / 'saves')

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = clean_temp.main(['--only', 'legacy-benchmarks', '--apply'], root=root)
            self.assertEqual(rc, 0)
            self.assertFalse((root / 'build/benchmarks/crashed-run').exists())
            self.assertTrue(world_file.is_file())
            self.assertEqual(world_file.read_bytes(), b'precious-world-data')

            # Also verify linked saves inside canonical benchmarks/*/*/game/ is unlinked safely
            canon_sandbox = root / 'benchmarks/crashed-canon/1-vanilla-modern-d3d12/game'
            canon_sandbox.mkdir(parents=True)
            link_directory(real_saves, canon_sandbox / 'saves')
            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = clean_temp.main(['--only', 'benchmark-sandbox', '--apply'], root=root)
            self.assertEqual(rc, 0)
            self.assertFalse(canon_sandbox.exists())
            self.assertTrue(world_file.is_file())
            self.assertEqual(world_file.read_bytes(), b'precious-world-data')

    def test_keep_recent_benchmarks_probes_and_stages(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self._write_lock(root)

            for index, mtime in enumerate((1000, 2000, 3000), start=1):
                bench = root / f'build/benchmarks/run-{index}'
                _touch(bench / 'summary.json', b'{}')
                os.utime(bench, (mtime, mtime))

                probe = root / f'build/probes/probe-{index}'
                _touch(probe / 'out.log', b'ok')
                os.utime(probe, (mtime, mtime))

            stage = root / 'build/native/stage/windows-x86_64/clang-cl/Debug'
            active = 'a' * 64
            older = 'b' * 64
            newer = 'c' * 64
            _touch(stage / 'current.json', json.dumps({'schemaVersion': 1, 'contentId': active}).encode())
            _touch(stage / active / 'luciora-scene.dll', b'active')
            _touch(stage / older / 'luciora-scene.dll', b'older')
            _touch(stage / newer / 'luciora-scene.dll', b'newer')
            os.utime(stage / older, (1000, 1000))
            os.utime(stage / newer, (2000, 2000))

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = clean_temp.main([
                    '--only', 'legacy-benchmarks,probes,stage-old',
                    '--keep-benchmarks', '1',
                    '--keep-probes', '2',
                    '--keep-stage', '1',
                    '--apply',
                ], root=root)
            self.assertEqual(rc, 0)
            self.assertFalse((root / 'build/benchmarks/run-1').exists())
            self.assertFalse((root / 'build/benchmarks/run-2').exists())
            self.assertTrue((root / 'build/benchmarks/run-3').exists())
            self.assertFalse((root / 'build/probes/probe-1').exists())
            self.assertTrue((root / 'build/probes/probe-2').exists())
            self.assertTrue((root / 'build/probes/probe-3').exists())
            self.assertTrue((stage / active).exists())
            self.assertFalse((stage / older).exists())
            self.assertTrue((stage / newer).exists())

    def test_file_symlink_vs_directory_link_distinction(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            real_dir = root / 'real_dir'
            real_nested = _touch(real_dir / 'keep.bin', b'keep-dir-data')
            real_file = _touch(root / 'real_file.txt', b'keep-file-data')

            sandbox = root / 'sandbox'
            sandbox.mkdir()

            # Directory junction / linked directory must be detected as a linked directory.
            dir_link = sandbox / 'dir_link'
            link_directory(real_dir, dir_link)
            self.assertTrue(is_linked_directory(dir_link))
            with os.scandir(sandbox) as entries:
                by_name = {entry.name: entry for entry in entries}
                self.assertTrue(is_linked_dir_entry(by_name['dir_link']))
            self.assertEqual(clean_temp.entry_size(dir_link), 0)

            # Regular file symlink must NOT be treated as a linked directory, and unlink_directory must reject it.
            file_link = sandbox / 'file_link.txt'
            dangling_file_link = sandbox / 'dangling_file.txt'
            dir_symlink = sandbox / 'dir_symlink'
            dangling_dir_symlink = sandbox / 'dangling_dir_symlink'
            symlinks_supported = True
            try:
                file_link.symlink_to(real_file)
            except OSError:
                symlinks_supported = False

            if symlinks_supported:
                dangling_file_link.symlink_to(root / 'missing_file.txt')
                dir_symlink.symlink_to(real_dir, target_is_directory=True)
                dangling_dir_symlink.symlink_to(root / 'missing_dir', target_is_directory=True)

                self.assertFalse(is_linked_directory(file_link))
                self.assertFalse(is_linked_directory(dangling_file_link))
                self.assertTrue(is_linked_directory(dir_symlink))
                if HOST.windows:
                    self.assertTrue(is_linked_directory(dangling_dir_symlink))

                with os.scandir(sandbox) as entries:
                    by_name = {entry.name: entry for entry in entries}
                    self.assertFalse(is_linked_dir_entry(by_name['file_link.txt']))
                    self.assertFalse(is_linked_dir_entry(by_name['dangling_file.txt']))
                    self.assertTrue(is_linked_dir_entry(by_name['dir_symlink']))
                    if HOST.windows:
                        self.assertTrue(is_linked_dir_entry(by_name['dangling_dir_symlink']))

                with self.assertRaises(ValueError):
                    unlink_directory(file_link)
                self.assertTrue(os.path.lexists(file_link))
                self.assertEqual(clean_temp.entry_size(file_link), 0)
                self.assertEqual(clean_temp.entry_size(sandbox), 0)

                # Removing a standalone file symlink via safe_remove deletes only the link.
                standalone_link = root / 'standalone_link.txt'
                standalone_link.symlink_to(real_file)
                clean_temp.safe_remove(standalone_link, root)
                self.assertFalse(os.path.lexists(standalone_link))
                self.assertTrue(real_file.is_file())
                self.assertEqual(real_file.read_bytes(), b'keep-file-data')

                # Removing the whole sandbox cleans all link kinds without touching real targets.
                clean_temp.safe_remove(sandbox, root)
                self.assertFalse(os.path.lexists(sandbox))
                self.assertTrue(real_nested.is_file())
                self.assertEqual(real_nested.read_bytes(), b'keep-dir-data')
                self.assertTrue(real_file.is_file())
                self.assertEqual(real_file.read_bytes(), b'keep-file-data')
            else:
                unlink_directory(dir_link)
                self.assertFalse(os.path.lexists(dir_link))
                self.assertTrue(real_nested.is_file())
                remove_tree_safe(sandbox)
                self.assertFalse(os.path.lexists(sandbox))


if __name__ == '__main__':
    unittest.main()
