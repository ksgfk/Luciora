import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from dependencies import load_lock
from host_platform import HOST, PLATFORMS
from native import _can_preserve_runtime, check_manifest, digest, license_bytes, package_mod, verify_package, write_json


class NativeStageTest(unittest.TestCase):
    def test_license_preserves_source_bytes_across_checkouts(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory)
            subprocess.run(['git', 'init', '--quiet'], cwd=source, check=True)
            licenses = source / 'LICENSES'
            licenses.mkdir()
            path = licenses / 'notice.txt'
            upstream = b'Copyright\nTerms\n'
            path.write_bytes(upstream)
            subprocess.run(['git', '-c', 'core.autocrlf=false', 'add', 'LICENSES/notice.txt'],
                           cwd=source, check=True)

            self.assertEqual(license_bytes(path), upstream)
            path.write_bytes(upstream.replace(b'\n', b'\r\n'))
            self.assertEqual(license_bytes(path), upstream)
            edited = b'Changed terms\r\n'
            path.write_bytes(edited)
            self.assertEqual(license_bytes(path), edited)
            attachment = licenses / 'attachment'
            attachment.write_bytes(b'\x00\r\n')
            self.assertEqual(license_bytes(attachment), b'\x00\r\n')

    @staticmethod
    def entry(name):
        return {'path': name, 'size': 64, 'sha256': 'a' * 64}

    def manifest(self, platform, *, configuration='Debug', with_runtime=False, radray_commit='a' * 40, luisa_commit='b' * 40):
        licenses = [self.entry('licenses/LICENSE')]
        components = {
            'scene': {
                'abiVersion': 12, 'abiInfoSize': 76, 'buildId': 'a' * 64,
                'library': self.entry(platform.scene_library_name),
                'companions': [], 'systemDependencies': [],
            }
        }
        if with_runtime:
            licenses.append(self.entry('licenses/rhi/RadRay.txt'))
            companions = [
                platform.shared_library_name('luisa-core'),
                platform.luisa_adapter_library_name,
            ]
            components['runtime'] = {
                'abiVersion': 82, 'abiInfoSize': 248, 'buildId': 'c' * 64,
                'library': self.entry(platform.runtime_library_name),
                'companions': [self.entry(name) for name in companions],
                'systemDependencies': [],
                'dependencies': {
                    'radray': {'commit': radray_commit, 'dirty': False},
                    'luisa': {'commit': luisa_commit},
                },
            }
        return {
            'schemaVersion': 6,
            'platform': platform.id,
            'configuration': configuration,
            'crt': platform.crt(configuration),
            'toolchain': 'Clang-22.1.3',
            'profilerEnabled': False,
            'licenses': licenses,
            'components': components,
        }

    def test_schema_v6_manifests(self):
        for platform in PLATFORMS.values():
            with self.subTest(platform=platform.id, mode='scene'):
                check_manifest(self.manifest(platform))
            with self.subTest(platform=platform.id, mode='full'):
                check_manifest(self.manifest(platform, configuration='Release', with_runtime=True),
                               require_distribution=True)

    def test_rejects_wrong_abi_and_invalid_components(self):
        for platform in PLATFORMS.values():
            for key, value in (('schemaVersion', 5), ('crt', 'static'), ('profilerEnabled', 'false'), ('extra', 1)):
                with self.subTest(platform=platform.id, key=key), self.assertRaises(RuntimeError):
                    check_manifest({**self.manifest(platform), key: value})

            bad_scene = self.manifest(platform)
            bad_scene['components']['scene']['abiVersion'] = 8
            with self.subTest(platform=platform.id, case='scene-abi'), self.assertRaises(RuntimeError):
                check_manifest(bad_scene)

            bad_scene = self.manifest(platform)
            bad_scene['components']['scene']['companions'] = [self.entry(platform.shared_library_name('extra'))]
            with self.subTest(platform=platform.id, case='scene-companions'), self.assertRaises(RuntimeError):
                check_manifest(bad_scene)

            bad_rt = self.manifest(platform, configuration='Release', with_runtime=True)
            bad_rt['components']['runtime']['dependencies']['radray']['dirty'] = True
            with self.subTest(platform=platform.id, case='dirty-radray'), self.assertRaises(RuntimeError):
                check_manifest(bad_rt, require_distribution=True)

            bad_rt = self.manifest(platform, configuration='Release', with_runtime=True)
            bad_rt['components']['runtime']['companions'].reverse()
            with self.subTest(platform=platform.id, case='companion-order'), self.assertRaises(RuntimeError):
                check_manifest(bad_rt)

            bad_rt = self.manifest(platform, configuration='Release', with_runtime=True)
            bad_rt['components']['runtime']['companions'][0]['path'] = '../evil' + platform.shared_suffix
            with self.subTest(platform=platform.id, case='companion-traversal'), self.assertRaises(RuntimeError):
                check_manifest(bad_rt)

            bad_rt = self.manifest(platform, configuration='Release', with_runtime=True)
            bad_rt['licenses'] = [self.entry('licenses/LICENSE')]
            with self.subTest(platform=platform.id, case='missing-rhi-license'), self.assertRaises(RuntimeError):
                check_manifest(bad_rt)

    def test_rejects_duplicate_or_missing_licenses(self):
        for platform in PLATFORMS.values():
            manifest = self.manifest(platform)
            notice = manifest['licenses'].pop()
            with self.assertRaises(RuntimeError):
                check_manifest(manifest)
            manifest['licenses'].extend([notice, {**notice, 'path': notice['path'].lower()}])
            with self.assertRaises(RuntimeError):
                check_manifest(manifest)

    def _stage_snapshot(self, stage, manifest):
        snapshot = stage / 'payload'
        if snapshot.exists():
            for child in sorted(snapshot.rglob('*'), reverse=True):
                child.unlink() if child.is_file() else child.rmdir()
        snapshot.mkdir(parents=True, exist_ok=True)
        entries = list(manifest['licenses'])
        for comp in manifest['components'].values():
            entries.extend(comp['companions'])
            entries.append(comp['library'])
        for entry in entries:
            path = snapshot / entry['path']
            path.parent.mkdir(parents=True, exist_ok=True)
            data = entry['path'].encode()
            path.write_bytes(data)
            entry.update(size=len(data), sha256=hashlib.sha256(data).hexdigest())
        write_json(snapshot / 'native-manifest.json', manifest)
        content = digest(snapshot / 'native-manifest.json')
        destination = stage / content
        if not destination.exists():
            snapshot.rename(destination)
        else:
            for child in sorted(snapshot.rglob('*'), reverse=True):
                child.unlink() if child.is_file() else child.rmdir()
            snapshot.rmdir()
        write_json(stage / 'current.json', {'schemaVersion': 1, 'contentId': content})
        return destination

    def test_packaged_metadata_and_payload_hashes(self):
        root = Path(__file__).resolve().parents[2]
        pins = load_lock(root)
        with tempfile.TemporaryDirectory() as directory:
            stage = Path(directory) / 'scene-stage'
            stage.mkdir()
            manifest = self.manifest(HOST, configuration='Release')
            self._stage_snapshot(stage, manifest)

            client = 'dev.luciora.client.LucioraClientMod'
            mod = {'schemaVersion': 1, 'id': 'luciora', 'environment': 'client', 'version': '1',
                   'entrypoints': {'client': [client]}}
            input_jar = Path(directory) / 'input.jar'
            output_jar = Path(directory) / 'output.jar'
            with zipfile.ZipFile(input_jar, 'w') as archive:
                archive.writestr('META-INF/MANIFEST.MF', b'Manifest-Version: 1.0\n')
                archive.writestr(client.replace('.', '/') + '.class', b'fixture')
                archive.writestr('fabric.mod.json', json.dumps(mod))
                archive.writestr('luciora.accesswidener', b'accessWidener\tv2\tnamed\n')
                archive.writestr('luciora.client.mixins.json', b'{}')
                archive.writestr('client-luciora-refmap.json', b'{}')
                archive.writestr('assets/luciora/lang/en_us.json', b'{}')
            package_mod(root, HOST.toolchains[0], input_jar, output_jar, [stage])
            with zipfile.ZipFile(output_jar) as archive:
                files = {name: archive.read(name) for name in archive.namelist()}
            rejected_entries = (
                ('org/thirdparty/mod/Stub.class', 'third-party or foreign'),
                ('net/caffeinemc/mods/sodium/Stub.class', 'third-party or foreign'),
                ('assets/thirdparty/shaders/test', 'third-party or foreign'),
                ('data/thirdparty/tags/test.json', 'third-party or foreign'),
                ('thirdparty.mixins.json', 'third-party or foreign'),
                ('harness-luciora-refmap.json', 'third-party or foreign'),
                ('META-INF/jars/thirdparty.jar', 'nested JAR'),
                ('embedded.JAR', 'nested JAR'),
                ('dev/luciora/harness/SceneProbe.class', 'harness'),
                ('dev/luciora/HARNESS/SceneProbe.class', 'harness'),
                ('luciora-harness.mixins.json', 'harness'),
                ('luciora-harness-refmap.json', 'harness'),
                ('client-luciora-harness.mixins.json', 'harness'),
                ('dev/luciora/../evil/Leak.class', 'Invalid mod JAR entry path'),
                ('dev/luciora//Dup.class', 'Invalid mod JAR entry path'),
            )
            for extra, pattern in rejected_entries:
                bundled = Path(directory) / 'bundled.jar'
                with self.subTest(extra=extra):
                    with zipfile.ZipFile(bundled, 'w') as archive:
                        for path, contents in files.items():
                            archive.writestr(path, contents)
                        archive.writestr(extra, b'fixture')
                    with self.assertRaisesRegex(RuntimeError, pattern):
                        verify_package(bundled)
            prefix = f'natives/{HOST.id}/'
            for name in ('fabric.mod.json', prefix + 'native-manifest.json', prefix + HOST.scene_library_name,
                         'META-INF/licenses/luciora-native/LICENSE'):
                changed_jar = Path(directory) / 'changed.jar'
                with self.subTest(file=name):
                    data = files[name]
                    changed = data + b' ' if name.endswith('.json') else b'x' * len(data)
                    with zipfile.ZipFile(changed_jar, 'w') as archive:
                        for path, contents in files.items():
                            archive.writestr(path, changed if name == path else contents)
                    with self.assertRaisesRegex(RuntimeError, 'mismatch'):
                        verify_package(changed_jar)

            full_stage = Path(directory) / 'full-stage'
            full_stage.mkdir()
            for dep in pins:
                bad = self.manifest(
                    HOST, configuration='Release', with_runtime=True,
                    radray_commit='0' * 40 if dep == 'radray' else pins['radray']['commit'],
                    luisa_commit='0' * 40 if dep == 'luisa' else pins['luisa']['commit'],
                )
                self._stage_snapshot(full_stage, bad)
                with self.subTest(dep=dep), self.assertRaisesRegex(RuntimeError, f'Unexpected {dep} revision'):
                    package_mod(root, HOST.toolchains[0], input_jar, Path(directory) / 'full.jar', [full_stage])

            full_manifest = self.manifest(
                HOST, configuration='Release', with_runtime=True,
                radray_commit=pins['radray']['commit'], luisa_commit=pins['luisa']['commit'],
            )
            self._stage_snapshot(full_stage, full_manifest)
            full_jar = Path(directory) / 'full.jar'
            package_mod(root, HOST.toolchains[0], input_jar, full_jar, [full_stage])
            with zipfile.ZipFile(full_jar) as archive:
                full_files = {name: archive.read(name) for name in archive.namelist()}
            self.assertFalse(any(name.startswith('rhi/') for name in full_files))
            for name in (prefix + 'native-manifest.json', prefix + HOST.scene_library_name,
                         prefix + HOST.runtime_library_name,
                         *(prefix + entry['path'] for entry in full_manifest['components']['runtime']['companions']),
                         'META-INF/licenses/luciora-native/rhi/RadRay.txt'):
                self.assertIn(name, full_files)
            for name in (prefix + 'native-manifest.json', prefix + HOST.runtime_library_name,
                         'META-INF/licenses/luciora-native/rhi/RadRay.txt'):
                changed_full = Path(directory) / 'changed-full.jar'
                with self.subTest(full_file=name):
                    data = full_files[name]
                    changed = data + b' ' if name.endswith('.json') else b'x' * len(data)
                    with zipfile.ZipFile(changed_full, 'w') as archive:
                        for path, contents in full_files.items():
                            archive.writestr(path, changed if name == path else contents)
                    with self.assertRaisesRegex(RuntimeError, 'mismatch'):
                        verify_package(changed_full)
            legacy = Path(directory) / 'legacy-rhi.jar'
            with zipfile.ZipFile(legacy, 'w') as archive:
                for path, contents in full_files.items():
                    archive.writestr(path, contents)
                archive.writestr(f'rhi/{HOST.id}/legacy.dll', b'fixture')
            with self.assertRaisesRegex(RuntimeError, 'Unlisted'):
                verify_package(legacy)

    def test_can_preserve_runtime_checks_scene_and_license(self):
        with tempfile.TemporaryDirectory() as directory:
            stage = Path(directory) / 'stage'
            stage.mkdir()
            manifest = self.manifest(HOST, configuration='Release', with_runtime=True)
            snapshot = self._stage_snapshot(stage, manifest)
            scene_meta = {
                'abiVersion': manifest['components']['scene']['abiVersion'],
                'abiInfoSize': manifest['components']['scene']['abiInfoSize'],
                'buildId': manifest['components']['scene']['buildId'],
            }
            metadata = {
                'platform': manifest['platform'],
                'configuration': manifest['configuration'],
                'crt': manifest['crt'],
                'toolchain': manifest['toolchain'],
                'profilerEnabled': manifest['profilerEnabled'],
            }
            self.assertEqual(_can_preserve_runtime(stage, scene_meta, metadata, b'licenses/LICENSE'), (snapshot, None))
            self.assertEqual(
                _can_preserve_runtime(stage, scene_meta, metadata, b'changed license'),
                (None, 'LICENSE changed'),
            )
            self.assertEqual(
                _can_preserve_runtime(stage, {**scene_meta, 'buildId': 'f' * 64}, metadata, b'licenses/LICENSE'),
                (None, 'scene component changed'),
            )
