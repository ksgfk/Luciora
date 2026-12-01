from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from native import license_bytes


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
