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
from native import check_manifest, digest, license_bytes, package_mod, rhi_payload, verify_package, write_json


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

    def manifest(self, platform):
        def entry(name):
            return {'path': name, 'size': 64, 'sha256': 'a' * 64}

        return {
            'schemaVersion': 4, 'abiVersion': 12, 'abiInfoSize': 76, 'platform': platform.id,
            'configuration': 'Debug', 'crt': platform.crt('Debug'), 'toolchain': 'Clang-22',
            'profilerEnabled': False, 'buildId': 'a' * 64,
            'files': [entry(platform.scene_library_name)],
            'licenses': [entry('licenses/LICENSE')],
        }

    def test_rhi_manifest_requires_the_exact_release_compiler_set(self):
        for platform, host in PLATFORMS.items():
            def entry(name):
                return dict(path=name, size=1, sha256='e' * 64)

            manifest = dict(schemaVersion=3, abiVersion=79, abiInfoSize=248, platform=platform,
                            crt=host.crt('Release'), buildId='c' * 64, radrayDirty=False,
                            radrayCommit='a' * 40, luisaCommit='b' * 40, profilerEnabled=False,
                            configuration='Release', toolchain='Clang-22.1.3',
                            files=[entry(host.runtime_library_name)],
                            companions=[entry(name) for name in host.compiler_companions])
            self.assertEqual(len(rhi_payload(manifest, platform)), 7)
            for changes in (dict(abiVersion=73), dict(radrayDirty=True), dict(luisaCommit=''),
                            dict(profilerEnabled=True), dict(configuration='Debug'),
                            dict(toolchain=''), dict(auditControl='no-tag-load'), dict(extra=1),
                            dict(companions=manifest['companions'][:-1]),
                            dict(companions=[entry('../other'), *manifest['companions'][1:]])):
                with self.subTest(platform=platform, changes=changes), self.assertRaises(RuntimeError):
                    rhi_payload({**manifest, **changes}, platform)
            without_toolchain = {k: v for k, v in manifest.items() if k != 'toolchain'}
            with self.subTest(platform=platform, missing='toolchain'), self.assertRaises(RuntimeError):
                rhi_payload(without_toolchain, platform)

    def test_scene_manifests(self):
        for platform in PLATFORMS.values():
            with self.subTest(platform=platform.id):
                check_manifest(self.manifest(platform))

    def test_rejects_wrong_abi_and_missing_components(self):
        for platform in PLATFORMS.values():
            for key, value in (('abiVersion', 8), ('abiVersion', True), ('abiInfoSize', 248),
                               ('crt', 'static'), ('buildId', 'x'), ('files', []),
                               ('extra', []), ('licenses', []), ('profilerEnabled', 'false')):
                with self.subTest(platform=platform.id, key=key, value=value), self.assertRaises(RuntimeError):
                    check_manifest({**self.manifest(platform), key: value})

    def test_rejects_invalid_file_records(self):
        for platform in PLATFORMS.values():
            for group, field, value in (('files', 'path', 'other.dll'), ('files', 'path', 'other.so'),
                                        ('files', 'sha256', 'g' * 64), ('files', 'size', 0),
                                        ('licenses', 'path', 'licenses/../other'), ('licenses', 'sha256', None)):
                manifest = self.manifest(platform)
                manifest[group][0][field] = value
                with self.subTest(group=group, field=field, value=value), self.assertRaises(RuntimeError):
                    check_manifest(manifest)

    def test_rejects_duplicate_or_missing_licenses(self):
        for platform in PLATFORMS.values():
            manifest = self.manifest(platform)
            notice = manifest['licenses'].pop()
            with self.assertRaises(RuntimeError):
                check_manifest(manifest)
            manifest['licenses'].extend([notice, {**notice, 'path': notice['path'].lower()}])
            with self.assertRaises(RuntimeError):
                check_manifest(manifest)

    def test_packaged_metadata_and_payload_hashes(self):
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory() as directory:
            stage = Path(directory)
            snapshot = stage / 'payload'
            snapshot.mkdir()
            manifest = self.manifest(HOST)
            manifest.update(configuration='Release', crt=HOST.crt('Release'))
            for group in ('files', 'licenses'):
                for entry in manifest[group]:
                    path = snapshot / entry['path']
                    path.parent.mkdir(parents=True, exist_ok=True)
                    data = entry['path'].encode()
                    path.write_bytes(data)
                    entry.update(size=len(data), sha256=hashlib.sha256(data).hexdigest())
            write_json(snapshot / 'native-manifest.json', manifest)
            content = digest(snapshot / 'native-manifest.json')
            snapshot.rename(stage / content)
            write_json(stage / 'current.json', {'schemaVersion': 1, 'contentId': content})

            client = 'dev.luciora.client.LucioraClientMod'
            mod = {'schemaVersion': 1, 'id': 'luciora', 'environment': 'client', 'version': '1',
                   'entrypoints': {'client': [client]}}
            with zipfile.ZipFile(stage / 'input.jar', 'w') as archive:
                archive.writestr(client.replace('.', '/') + '.class', b'fixture')
                archive.writestr('fabric.mod.json', json.dumps(mod))
            package_mod(root, HOST.toolchains[0], stage / 'input.jar', stage / 'output.jar', [stage])
            with zipfile.ZipFile(stage / 'output.jar') as archive:
                files = {name: archive.read(name) for name in archive.namelist()}
            for extra in ('net/caffeinemc/mods/sodium/Stub.class', 'assets/sodium/shaders/test', 'META-INF/jars/sodium.jar'):
                with self.subTest(extra=extra):
                    with zipfile.ZipFile(stage / 'bundled.jar', 'w') as archive:
                        for path, contents in files.items():
                            archive.writestr(path, contents)
                        archive.writestr(extra, b'fixture')
                    with self.assertRaisesRegex(RuntimeError, 'bundled'):
                        verify_package(stage / 'bundled.jar')
            prefix = f'natives/{HOST.id}/'
            for name in ('fabric.mod.json', prefix + 'native-manifest.json', prefix + HOST.scene_library_name,
                         'META-INF/licenses/luciora-native/LICENSE'):
                with self.subTest(file=name):
                    data = files[name]
                    changed = data + b' ' if name.endswith('.json') else b'x' * len(data)
                    with zipfile.ZipFile(stage / 'changed.jar', 'w') as archive:
                        for path, contents in files.items():
                            archive.writestr(path, changed if name == path else contents)
                    with self.assertRaisesRegex(RuntimeError, 'mismatch'):
                        verify_package(stage / 'changed.jar')

            rhi_stage = stage / 'rhi-stage'
            licenses = rhi_stage / 'licenses'
            licenses.mkdir(parents=True)
            (licenses / 'RadRay.txt').write_text('MIT\n', encoding='utf-8')
            pins = load_lock(root)
            rhi_manifest = {
                'schemaVersion': 3, 'abiVersion': 79, 'abiInfoSize': 248, 'platform': HOST.id,
                'crt': HOST.crt('Release'), 'buildId': 'c' * 64, 'radrayDirty': False,
                'radrayCommit': pins['radray']['commit'],
                'luisaCommit': pins['luisa']['commit'],
                'profilerEnabled': False, 'configuration': 'Release', 'toolchain': 'Clang-22.1.3',
                'files': [], 'companions': [],
            }
            for group, names in (('files', (HOST.runtime_library_name,)), ('companions', HOST.compiler_companions)):
                for name in names:
                    data = name.encode()
                    (rhi_stage / name).write_bytes(data)
                    rhi_manifest[group].append({'path': name, 'size': len(data), 'sha256': hashlib.sha256(data).hexdigest()})
            for name in pins:
                wrong = {**rhi_manifest, name + 'Commit': '0' * 40}
                write_json(rhi_stage / 'native-manifest.json', wrong)
                with self.subTest(name=name), self.assertRaisesRegex(RuntimeError, f'Unexpected {name} revision'):
                    package_mod(root, HOST.toolchains[0], stage / 'input.jar', stage / 'full.jar', [stage], rhi_stage)
            write_json(rhi_stage / 'native-manifest.json', rhi_manifest)
            package_mod(root, HOST.toolchains[0], stage / 'input.jar', stage / 'full.jar', [stage], rhi_stage)
            with zipfile.ZipFile(stage / 'full.jar') as archive:
                full_files = {name: archive.read(name) for name in archive.namelist()}
            self.assertFalse(any(name.startswith('rhi/') for name in full_files))
            for name in (prefix + 'native-manifest.json', prefix + HOST.scene_library_name,
                         prefix + HOST.runtime_library_name,
                         *(prefix + lib for lib in HOST.compiler_companions)):
                self.assertIn(name, full_files)
            self.assertNotIn(prefix + 'scene-manifest.json', full_files)
            self.assertNotIn(prefix + 'runtime-manifest.json', full_files)
            for name in (prefix + 'native-manifest.json', prefix + HOST.runtime_library_name):
                with self.subTest(full_file=name):
                    data = full_files[name]
                    changed = data + b' ' if name.endswith('.json') else b'x' * len(data)
                    with zipfile.ZipFile(stage / 'changed-full.jar', 'w') as archive:
                        for path, contents in full_files.items():
                            archive.writestr(path, changed if name == path else contents)
                    with self.assertRaisesRegex(RuntimeError, 'mismatch'):
                        verify_package(stage / 'changed-full.jar')
            with zipfile.ZipFile(stage / 'legacy-rhi.jar', 'w') as archive:
                for path, contents in full_files.items():
                    archive.writestr(path, contents)
                archive.writestr(f'rhi/{HOST.id}/legacy.dll', b'fixture')
            with self.assertRaisesRegex(RuntimeError, 'Unlisted'):
                verify_package(stage / 'legacy-rhi.jar')
