"""Read and write the six RNSP v2 segments. Family layout payloads are RadRay binaries."""
from dataclasses import dataclass
import json
import struct
import zlib


HEADER = struct.Struct('<4s3IQ2I')
RANGE = struct.Struct('<2I')
SHADER = struct.Struct('<4I')
PASS = struct.Struct('<4IQ')
CODE = struct.Struct('<II16s')
STAGE = struct.Struct('<5I')
U32 = struct.Struct('<I')
TOOLCHAIN = 0x1090216
LIMIT = 64 << 20


def require(condition, message):
    if not condition:
        raise ValueError('Invalid RNSP v2: ' + message)


def stage_digest(blob):
    import xxhash
    return xxhash.xxh3_128_intdigest(blob).to_bytes(16, 'little')


@dataclass
class ShaderFamilyPack:
    shaders: list  # (id, tag pairs, passes), each pass = (mode, JSON state, family, keyword mask)
    families: list  # WriteShaderFamilyLayoutBinary payloads
    code: list  # (target, stage bytes)
    stages: list  # (family, variant, stage, entry, code index)


class Cursor:
    def __init__(self, data):
        self.data = memoryview(data)
        self.pos = 0

    def __bool__(self):
        return self.pos < len(self.data)

    def take(self, size):
        require(0 <= size <= len(self.data) - self.pos, 'short segment')
        start = self.pos
        self.pos += size
        return self.data[start:self.pos]

    def read(self, record):
        return record.unpack(self.take(record.size))

    def u32(self):
        return self.read(U32)[0]

    def string(self):
        return bytes(self.take(self.u32())).decode('utf-8')

    def flag(self):
        value = self.take(1)[0]
        require(value <= 1, 'layout boolean')
        return bool(value)

    def optional_words(self, count):
        present = self.flag()
        if present:
            self.take(4 * count)
        return present


def family_interfaces(data, vulkan_slots=None):
    """Walk RadRay layout wire v1 in VisitLayoutFields order and resolve each target interface."""
    c = Cursor(data)
    require(c.read(struct.Struct('<3I')) == (0x4C535252, 1, 3), 'family layout header')
    bindings, pushes, declarations = {}, {}, {}
    for _ in range(c.u32()):
        c.string()  # group name
        group = c.u32()
        for _ in range(c.u32()):
            binding_name = c.string()
            ident, kind, count, stages = c.read(struct.Struct('<4I'))
            d3d = c.optional_words(4)
            vk = c.read(struct.Struct('<3I')) if c.flag() else None
            targets = (d3d, vk is not None)
            if vk is not None and vulkan_slots is not None:
                vulkan_slots[group, ident] = vk[:2]
            if c.flag():  # immutable SamplerDescriptor
                c.take(8 * 4)
                c.optional_words(1)
                c.take(4 * 4)
                c.flag()
            c.optional_words(1)  # TypeIndex
            c.u32()  # BufferByteSize
            require(count and any(targets) and (group, ident) not in bindings, 'layout binding')
            bindings[group, ident] = (stages, targets)
            declarations[group, ident] = (binding_name, kind, group, ident)
    for _ in range(c.u32()):
        c.string()
        ident, size, stages = c.read(struct.Struct('<3I'))
        targets = (c.optional_words(2), c.optional_words(1))
        c.optional_words(1)
        require(size and any(targets) and ident not in pushes, 'layout push constant')
        pushes[ident] = (stages, targets, size)
    for _ in range(c.u32()):  # ShaderTypeRecord
        c.string()
        c.optional_words(1)
        c.take(8 * 4)  # kind through matrix stride
        c.optional_words(1)
        c.take(3 * 4)  # scalar kind, rows, columns
        c.flag()
    variants = []
    names = set()
    for _ in range(c.u32()):
        name = c.string()
        require(name and name not in names, 'layout variant name')
        names.add(name)
        lanes = []
        for target in range(2):
            require(c.flag(), 'missing target interface')
            mask = c.u32()
            require(0 < mask <= 7, 'invalid target stages')
            attributes = []
            active = []
            constants = []
            for _ in range(c.u32()):
                semantic_name = c.string()
                semantic, location, component, width = c.read(struct.Struct('<4I'))
                require(mask & 1 and component <= 2 and 1 <= width <= 4, 'vertex input')
                attributes.append((semantic_name, semantic, component, width))
            for table in (bindings, pushes):
                used = set()
                for _ in range(c.u32()):
                    key = c.read(RANGE) if table is bindings else c.u32()
                    require(key not in used and key in table and table[key][0] & mask and table[key][1][target],
                            'inactive or duplicate interface binding')
                    used.add(key)
                    if table is bindings:
                        active.append(declarations[key])
                    else:
                        constants.append((key, pushes[key][2]))
            lanes.append((mask, attributes, active, constants))
        variants.append((name, lanes))
    require(variants and not c, 'empty family or trailing layout bytes')
    return variants


def read_pack(data):
    require(80 <= len(data) <= LIMIT, 'size')
    magic, version, total, crc, toolchain, flags, reserved = HEADER.unpack_from(data)
    require((magic, version, total, toolchain, flags, reserved) == (b'RNSP', 2, len(data), TOOLCHAIN, 0, 0),
            'header or toolchain')
    checksum = zlib.crc32(bytes(4), zlib.crc32(data[:12]))
    require(zlib.crc32(memoryview(data)[16:], checksum) == crc, 'whole-pack CRC32')
    ranges = list(RANGE.iter_unpack(data[32:80]))
    end = 80
    for offset, size in sorted(ranges):
        require(size and end <= offset and offset % 8 == 0 and offset + size <= len(data), 'range or overlap')
        end = offset + size
    strings, shaders, passes, families, code, stages = [Cursor(memoryview(data)[a:a+b]) for a, b in ranges]
    pool = bytes(strings.data)
    require(pool.endswith(bytes(1)), 'unterminated string')
    names = {}
    start = 0
    for value in pool[:-1].split(bytes(1)):
        names[start] = value.decode('utf-8')
        start += len(value) + 1

    def string(offset):
        require(offset in names, 'unknown string')
        return names[offset]

    result = ShaderFamilyPack([], [], [], [])
    expected_stages = set()
    while families:
        length, = families.read(U32)
        layout = bytes(families.take(length))
        for variant, (_, lanes) in enumerate(family_interfaces(layout)):
            for target, (mask, _, _, _) in enumerate(lanes):
                for stage in range(3):
                    if mask & (1 << stage):
                        expected_stages.add((len(result.families), variant, stage, target))
        result.families.append(layout)
    seen_code = set()
    while code:
        target, length, digest = code.read(CODE)
        blob = bytes(code.take(length))
        require(target < 2 and length and stage_digest(blob) == digest, 'stage bytecode')
        require(blob.startswith((b'DXBC', b'\x03\x02\x23\x07')[target]), 'bytecode target')
        require((target, digest) not in seen_code, 'duplicate stage bytecode')
        seen_code.add((target, digest))
        result.code.append((target, blob))
    used_stages = set()
    while stages:
        family, variant, stage, entry, index = stages.read(STAGE)
        require(family < len(result.families) and index < len(result.code) and stage < 3 and string(entry), 'stage binding')
        key = (family, variant, stage, result.code[index][0])
        require(key not in used_stages, 'duplicate stage binding')
        used_stages.add(key)
        result.stages.append((family, variant, stage, string(entry), index))
    require(used_stages == expected_stages, 'stage bindings differ from target interfaces')
    next_pass = 0
    ids = set()
    while shaders:
        ident, first, count, tags = shaders.read(SHADER)
        ident = string(ident)
        require(ident and ident not in ids and first == next_pass and count, 'shader or pass slice')
        ids.add(ident)
        pairs = [tuple(string(off) for off in shaders.read(RANGE)) for _ in range(tags)]
        require(len(dict(pairs)) == len(pairs) and all(k and v for k, v in pairs), 'tags')
        records = []
        for _ in range(count):
            mode, state, family, reserved, mask = passes.read(PASS)
            require(not reserved and family < len(result.families) and string(mode) and isinstance(json.loads(string(state)), dict), 'pass')
            records.append((string(mode), string(state), family, mask))
        require(len({(mode, mask) for mode, _, _, mask in records}) == count, 'duplicate pass light mode and mask')
        next_pass += count
        result.shaders.append((ident, pairs, records))
    require(not passes and result.shaders and result.families and result.stages, 'unused passes or empty pack')
    return result


def write_pack(pack):
    segments = [bytearray() for _ in range(6)]
    strings, shaders, passes, families, code, stages = segments
    offsets = {}

    def intern(name):
        if name not in offsets:
            offsets[name] = len(strings)
            strings.extend(name.encode('utf-8') + bytes(1))
        return offsets[name]

    for ident, tags, records in pack.shaders:
        shaders.extend(SHADER.pack(intern(ident), len(passes) // PASS.size, len(records), len(tags)))
        for key, value in tags:
            shaders.extend(RANGE.pack(intern(key), intern(value)))
        for mode, state, family, mask in records:
            passes.extend(PASS.pack(intern(mode), intern(state), family, 0, mask))
    for layout in pack.families:
        families.extend(U32.pack(len(layout)))
        families.extend(layout)
    unique = {}
    remap = []
    for target, blob in pack.code:
        digest = stage_digest(blob)
        key = (target, digest)
        if key not in unique:
            unique[key] = len(unique), blob
            code.extend(CODE.pack(target, len(blob), digest))
            code.extend(blob)
        index, original = unique[key]
        require(original == blob, 'stage digest collision')
        remap.append(index)
    for family, variant, stage, entry, index in pack.stages:
        stages.extend(STAGE.pack(family, variant, stage, intern(entry), remap[index]))
    result = bytearray(80)
    for i, segment in enumerate(segments):
        result.extend(bytes(-len(result) % 8))
        require(len(result) + len(segment) <= LIMIT, 'size')
        RANGE.pack_into(result, 32 + i * RANGE.size, len(result), len(segment))
        result.extend(segment)
    HEADER.pack_into(result, 0, b'RNSP', 2, len(result), 0, TOOLCHAIN, 0, 0)
    U32.pack_into(result, 12, zlib.crc32(result))
    read_pack(result)
    return bytes(result)
