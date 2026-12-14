import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from shader_pack import SRP_BUILD_PATH, SRP_PROGRAMS_PATH, program_interface, read_pack, verify_srp_default, write_pack

# Wire offsets are used only to construct corrupt inputs for the native reader.
RANGE = struct.Struct('<2I')
CODE = struct.Struct('<II16s')
STAGE = struct.Struct('<5I')
U32 = struct.Struct('<I')


class SrpShaderPackTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        resource = Path(__file__).resolve().parents[2] / SRP_BUILD_PATH
        cls.data = resource.read_bytes()

    def check_native_reader(self, data, expected):
        exe = os.environ.get('LUCIORA_SHADER_PACK_TOOL')
        if exe:
            with tempfile.TemporaryDirectory() as folder:
                path = Path(folder) / 'input.lcsp'
                path.write_bytes(data)
                proc = subprocess.run([exe, '--verify', str(path)], capture_output=True, timeout=30)
                self.assertEqual(expected, proc.returncode == 0, proc.stderr[-1000:])

    def test_native_output_round_trip(self):
        root = Path(__file__).resolve().parents[2] / 'src/client/resources'
        parsed = read_pack(self.data)
        verify_srp_default(parsed, (root / SRP_PROGRAMS_PATH).read_bytes())
        rebuilt = write_pack(parsed)
        self.assertEqual(self.data, rebuilt)
        self.check_native_reader(rebuilt, True)

    def test_lighting_uses_matching_interfaces_and_one_eye_path(self):
        resource = Path(__file__).resolve().parents[2] / 'src/client/resources' / SRP_PROGRAMS_PATH
        catalog = resource.read_bytes()
        pack = read_pack(self.data)
        passes = next(entries for shader, _, entries in pack.shaders if shader == 'luciora:urp_lighting')
        family = next(index for mode, _, index, _ in passes if mode == 'luciora:local_lighting')
        variants = {v['Name']: v for v in pack.families[family]['Variants']}
        direct = variants['RESOLVE=DIRECT']
        indirect = variants['RESOLVE=INDIRECT']
        direct['Name'] = 'STALE'
        with self.assertRaisesRegex(ValueError, 'URP variants.*local_lighting'):
            verify_srp_default(pack, catalog)
        direct['Name'] = 'RESOLVE=DIRECT'
        indirect['SPIRV'] = direct['SPIRV']
        with self.assertRaisesRegex(ValueError, 'interfaces disagree.*local_lighting'):
            verify_srp_default(pack, catalog)
        indirect['DXIL'] = direct['DXIL']
        with self.assertRaisesRegex(ValueError, 'eye path bindings.*local_lighting'):
            verify_srp_default(pack, catalog)

    def test_pixel_local_pairs_preserve_variant_interfaces(self):
        self.assertEqual(3, U32.unpack_from(self.data, 4)[0])
        pack = read_pack(self.data)
        self.assertTrue(pack.pairs)
        for main, local in pack.pairs.items():
            first, second = pack.families[main], pack.families[local]
            self.assertEqual(len(first['Variants']), len(second['Variants']))
            for a, b in zip(first['Variants'], second['Variants']):
                self.assertIn('DXIL', a)
                self.assertNotIn('DXIL', b)
                self.assertEqual((a['Name'], a['SPIRV']), (b['Name'], b['SPIRV']))
        composite = next(f for shader, _, passes in pack.shaders if shader == 'luciora:oit_fullscreen'
                         for mode, _, f, mask in passes if mode == 'luciora:immediate' and not mask)
        groups = pack.families[pack.pairs[composite]]['SharedLayout']['Groups']
        inputs = {b['Name']: b['Binding']['Vulkan']['InputAttachmentIndex']
                  for g in groups for b in g['Bindings'] if 'InputAttachmentIndex' in b['Binding'].get('Vulkan', {})}
        self.assertEqual({'DepthBoundsSampler': 0, 'AccumulateSampler': 1, 'Bins1': 3}, inputs)

    def test_catalog_preserves_active_push_bytes_and_sparse_vertex_semantics(self):
        lane = (3, [('TEXCOORD', 2, 0, 2)], [], [(1, 16)])
        program = program_interface('Default', [lane, lane], {2: 'UV0'})
        self.assertEqual({'UV0': {'location': 2, 'type': 'vec2'}}, program['inputs'])
        self.assertEqual(16, program['pushBytes'])
        with self.assertRaisesRegex(ValueError, 'dual-target'):
            program_interface('Default', [lane, (*lane[:3], [])], {2: 'UV0'})
        multiple = (*lane[:3], [(0, 4), (1, 16)])
        with self.assertRaisesRegex(ValueError, 'one push constant block'):
            program_interface('Default', [multiple, multiple], {2: 'UV0'})

    def test_catalog_image_type_must_match_compiled_bytes(self):
        resource = Path(__file__).resolve().parents[2] / 'src/client/resources' / SRP_PROGRAMS_PATH
        pack = read_pack(self.data)
        for shader, name, field, value in [('luciora:panorama', 'Sampler0', 'type', 'sampler2D'),
                                           ('luciora:clouds', 'CloudFaces', 'texelFormat', 'R32_SINT')]:
            with self.subTest(shader=shader):
                catalog = json.loads(resource.read_bytes())
                entry = next(p for p in catalog.values() if p['material']['shader'] == shader and name in p['resources'])
                entry['resources'][name][field] = value
                with self.assertRaisesRegex(ValueError, 'SPIR-V image declaration'):
                    verify_srp_default(pack, json.dumps(catalog))

    def test_corrupted_containers(self):
        for case in ('CRC', 'toolchain', 'overlap', 'wrong target', 'unknown variant', 'mislabeled bytecode',
                     'invalid pair', 'self pair', 'old version'):
            with self.subTest(case=case):
                data = bytearray(self.data)
                code, _ = RANGE.unpack_from(data, 64)
                stages, _ = RANGE.unpack_from(data, 72)
                if case == 'CRC':
                    data[-1] ^= 1
                elif case == 'toolchain':
                    data[16] ^= 1
                elif case == 'overlap':
                    U32.pack_into(data, 40, U32.unpack_from(data, 32)[0])
                elif case == 'old version':
                    U32.pack_into(data, 4, 2)
                elif case in ('invalid pair', 'self pair'):
                    passes, _ = RANGE.unpack_from(data, 48)
                    first = U32.unpack_from(data, passes + 8)[0]
                    U32.pack_into(data, passes + 12, 0x7fffffff if case == 'invalid pair' else first)
                elif case == 'unknown variant':
                    U32.pack_into(data, stages + 4, 0xffffffff)
                elif case == 'wrong target':
                    parsed = read_pack(self.data)
                    first = STAGE.unpack_from(data, stages)
                    target = parsed.code[first[4]][0]
                    other = next(i for i, (lane, _) in enumerate(parsed.code) if lane != target)
                    U32.pack_into(data, stages + 16, other)
                elif case == 'mislabeled bytecode':
                    target, _, _ = CODE.unpack_from(data, code)
                    U32.pack_into(data, code, 1 - target)
                if case != 'CRC':
                    U32.pack_into(data, 12, 0)
                    U32.pack_into(data, 12, zlib.crc32(data))
                with self.assertRaises(ValueError):
                    read_pack(data)
                self.check_native_reader(data, False)
