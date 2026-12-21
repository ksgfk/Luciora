#include <luciora/shader/srp_shader_pack.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <tuple>

#include <radray/hash.h>
#include <luciora/shader/pass_state.h>
#include <radray/logger.h>

namespace luciora {
namespace {
constexpr uint32_t kShaderPackMagic = 0x5053434c;
enum Segment : size_t { Strings,
                        Shaders,
                        Passes,
                        Families,
                        Code,
                        Stages,
                        SegmentCount };

struct Range {
    uint32_t Offset, Size;
};
struct Header {
    uint32_t Magic, Version, Total, Crc;
    uint64_t Toolchain;
    uint32_t Flags, Reserved;
    radray::array<Range, SegmentCount> Directory;
};
struct ShaderRow {
    uint32_t Id, FirstPass, PassCount, TagCount;
};
struct PassRow {
    uint32_t Mode, State, Family;
    int32_t PixelLocalFamily;
    uint64_t Mask, Reserved;
};
struct CodeRow {
    uint32_t Target, Size;
    radray::Hash128 Digest;
};
struct StageRow {
    uint32_t Family, Variant, Stage, Entry, CodeIndex;
};
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(Header) == 80 && offsetof(Header, Directory) == 32 && offsetof(Header, Crc) == 12);
static_assert(sizeof(ShaderRow) == 16 && sizeof(PassRow) == 32 && sizeof(CodeRow) == 24 && sizeof(StageRow) == 20);

// Slicing-by-eight for the IEEE polynomial used by the LCSP writer and zlib.
consteval auto MakeCrcTable() {
    radray::array<radray::array<uint32_t, 256>, 8> table{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t crc = i;
        for (auto& slice : table) {
            for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
            slice[i] = crc;
        }
    }
    return table;
}

uint32_t UpdateCrc32(uint32_t crc, std::span<const radray::byte> bytes) noexcept {
    static constexpr auto kCrcTable = MakeCrcTable();
    const auto* current = bytes.data();
    size_t count = bytes.size();
    while (count >= 8) {
        uint64_t word;
        std::memcpy(&word, current, sizeof(word));
        word ^= crc;
        crc = kCrcTable[7][uint8_t(word)] ^ kCrcTable[6][uint8_t(word >> 8)] ^
              kCrcTable[5][uint8_t(word >> 16)] ^ kCrcTable[4][uint8_t(word >> 24)] ^
              kCrcTable[3][uint8_t(word >> 32)] ^ kCrcTable[2][uint8_t(word >> 40)] ^
              kCrcTable[1][uint8_t(word >> 48)] ^ kCrcTable[0][uint8_t(word >> 56)];
        current += 8;
        count -= 8;
    }
    for (size_t i = 0; i < count; ++i) crc = (crc >> 8) ^ kCrcTable[0][uint8_t(crc ^ std::to_integer<uint8_t>(current[i]))];
    return crc;
}

uint32_t ShaderPackCrc32(Header header, std::span<const radray::byte> bytes) noexcept {
    // The checksum field is logically zero during verification. Only copy the header.
    header.Crc = 0;
    const auto crc = UpdateCrc32(~0u, std::as_bytes(std::span{&header, 1}));
    return ~UpdateCrc32(crc, bytes.subspan(sizeof(Header)));
}

void AppendBytes(radray::vector<radray::byte>& dst, std::span<const radray::byte> bytes) {
    dst.insert(dst.end(), bytes.begin(), bytes.end());
}
template <class T>
void Append(radray::vector<radray::byte>& dst, const T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    AppendBytes(dst, std::as_bytes(std::span{&value, 1}));
}

bool Fail(std::string_view reason) {
    RADRAY_ERR_LOG("Invalid LCSP v3 pack: {}", reason);
    return false;
}

bool Valid(const SrpShaderPack& pack) {
    if (pack.Shaders.empty() || pack.Families.empty() || pack.Stages.empty()) return Fail("empty shader, family or stage table");
    for (const auto& code : pack.Bytecode) {
        const bool dxil = code.Target == radray::shader::ShaderTarget::DXIL;
        if ((!dxil && code.Target != radray::shader::ShaderTarget::SPIRV) || code.Bytes.size() < 4 ||
            std::memcmp(code.Bytes.data(), dxil ? "DXBC" : "\x03\x02\x23\x07", 4) != 0) return Fail("bytecode target");
    }
    radray::set<uint32_t> paired, ordinary;
    radray::set<std::string_view> ids;
    for (const auto& shader : pack.Shaders) {
        if (shader.Id.empty() || !ids.insert(shader.Id).second || shader.Passes.empty()) return Fail("shader ID or pass slice");
        for (const auto& [key, value] : shader.Tags)
            if (key.empty() || value.empty()) return Fail("empty material tag");
        radray::set<std::pair<std::string_view, uint64_t>> modes;
        for (const auto& pass : shader.Passes) {
            if (!modes.emplace(pass.LightMode, pass.KeywordMask).second) return Fail("duplicate pass light mode and mask");
            if (pass.LightMode.empty() || pass.Family >= pack.Families.size() ||
                !SrpPassStateTemplate::Parse(pass.RenderState, pack.Families[pass.Family])) return Fail("pass family, state or light mode");
            ordinary.insert(pass.Family);
            if (pass.PixelLocalFamily < -1) return Fail("invalid pixel-local family index");
            if (pass.PixelLocalFamily >= 0) {
                const auto index = uint32_t(pass.PixelLocalFamily);
                if (index >= pack.Families.size() || index == pass.Family) return Fail("invalid pixel-local family");
                paired.insert(index);
                const auto& a = pack.Families[pass.Family].Variants;
                const auto& b = pack.Families[index].Variants;
                if (a.size() != b.size()) return Fail("pixel-local variant count");
                const auto& sampled = pack.Families[pass.Family].SharedLayout.Groups;
                for (const auto& group : pack.Families[index].SharedLayout.Groups) {
                    const auto origin = std::ranges::find(sampled, group.GroupSlot, &radray::shader::ShaderBindingGroupDesc::GroupSlot);
                    if (origin == sampled.end()) return Fail("unpaired pixel-local group");
                    for (const auto& binding : group.Bindings) {
                        const auto src = std::ranges::find(origin->Bindings, binding.Name, &radray::shader::ShaderBindingDesc::Name);
                        if (src == origin->Bindings.end() || src->Binding.BindingId != binding.Binding.BindingId ||
                            src->Binding.Kind != binding.Binding.Kind || src->Binding.Count != binding.Binding.Count ||
                            src->BufferByteSize != binding.BufferByteSize || !src->Binding.Vulkan || !binding.Binding.Vulkan ||
                            src->Binding.Vulkan->InputAttachmentIndex) return Fail("incompatible pixel-local binding");
                    }
                }
                for (size_t i = 0; i < a.size(); ++i) {
                    if (a[i].Name != b[i].Name || !a[i].DXIL || !a[i].SPIRV || !b[i].SPIRV || b[i].DXIL ||
                        a[i].SPIRV->Stages != b[i].SPIRV->Stages || a[i].SPIRV->VertexInputs != b[i].SPIRV->VertexInputs ||
                        !std::ranges::is_permutation(a[i].SPIRV->ActiveBindings, b[i].SPIRV->ActiveBindings) || !std::ranges::is_permutation(a[i].SPIRV->ActivePushConstants, b[i].SPIRV->ActivePushConstants)) {
                        RADRAY_ERR_LOG("Incompatible pixel-local variant {} / {} / {} ({} vs {} bindings)", shader.Id, pass.LightMode, a[i].Name,
                                       a[i].SPIRV ? a[i].SPIRV->ActiveBindings.size() : 0, b[i].SPIRV ? b[i].SPIRV->ActiveBindings.size() : 0);
                        return Fail("incompatible pixel-local variant");
                    }
                }
            }
        }
    }
    radray::set<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>> bindings;
    for (const auto& stage : pack.Stages) {
        if (stage.Family >= pack.Families.size() || stage.Bytecode >= pack.Bytecode.size() || stage.Entry.empty() ||
            stage.Variant >= pack.Families[stage.Family].Variants.size() || uint32_t(stage.Stage) > 2) return Fail("stage binding");
        if (!bindings.emplace(stage.Family, stage.Variant, uint32_t(pack.Bytecode[stage.Bytecode].Target), uint32_t(stage.Stage)).second)
            return Fail("duplicate stage binding");
    }
    constexpr radray::array<radray::gpu::ShaderStage, 3> kStages{radray::gpu::ShaderStage::Vertex, radray::gpu::ShaderStage::Pixel, radray::gpu::ShaderStage::Compute};
    for (uint32_t f = 0; f < pack.Families.size(); ++f) {
        const auto& family = pack.Families[f];
        if (family.Variants.empty()) return Fail("empty family");
        if (ordinary.contains(f) == paired.contains(f)) return Fail("ambiguous or unowned shader family");
        for (uint32_t v = 0; v < family.Variants.size(); ++v) {
            const auto& variant = family.Variants[v];
            for (uint32_t t = 0; t < 2; ++t) {
                const auto& iface = t == 0 ? variant.DXIL : variant.SPIRV;
                if (t == 0 && paired.contains(f)) {
                    for (uint32_t i = 0; i < kStages.size(); ++i)
                        if (bindings.contains({f, v, t, i})) return Fail("unexpected pixel-local DXIL");
                    continue;
                }
                if (!iface) return Fail("missing target interface");
                for (uint32_t i = 0; i < kStages.size(); ++i)
                    if (iface->Stages.HasFlag(kStages[i]) != bindings.contains({f, v, t, i})) return Fail("stage/interface mismatch");
            }
        }
    }
    return true;
}

class Cursor {
public:
    explicit Cursor(std::span<const radray::byte> bytes) : _bytes(bytes) {}
    bool Empty() const { return _bytes.empty(); }
    std::span<const radray::byte> Take(size_t n) {
        if (n > _bytes.size()) return {};
        auto part = _bytes.first(n);
        _bytes = _bytes.subspan(n);
        return part;
    }
    template <class T>
    bool Read(T& value) {
        auto part = Take(sizeof(T));
        if (part.empty()) return false;
        std::memcpy(&value, part.data(), sizeof(T));
        return true;
    }

private:
    std::span<const radray::byte> _bytes;
};

bool Decode(std::span<const radray::byte> bytes, SrpShaderPack& pack, radray::vector<uint32_t>* offsets) {
    Header h;
    if (bytes.size() > kShaderPackMaxSize || !Cursor(bytes).Read(h) ||
        h.Magic != kShaderPackMagic || h.Version != 3 || h.Total != bytes.size() ||
        h.Toolchain != radray::shader::kShaderToolchainIdentity || h.Flags || h.Reserved) return Fail("header");
    if (ShaderPackCrc32(h, bytes) != h.Crc) return Fail("whole-pack CRC32");
    auto sorted = h.Directory;
    std::sort(sorted.begin(), sorted.end(), [](Range a, Range b) { return a.Offset < b.Offset; });
    size_t end = sizeof(Header);
    for (const auto range : sorted) {
        if (!range.Size || range.Offset % 8 || range.Offset < end || range.Offset > bytes.size() ||
            range.Size > bytes.size() - range.Offset) return Fail("segment bounds or overlap");
        end = size_t(range.Offset) + range.Size;
    }
    auto segment = [&](Segment id) { return bytes.subspan(h.Directory[id].Offset, h.Directory[id].Size); };
    auto pool = segment(Strings);
    radray::map<uint32_t, std::string_view> strings;
    for (size_t i = 0; i < pool.size();) {
        const auto* start = reinterpret_cast<const char*>(pool.data() + i);
        const auto* zero = static_cast<const char*>(std::memchr(start, 0, pool.size() - i));
        if (!zero) return Fail("unterminated string");
        const size_t length = size_t(zero - start);
        strings.emplace(uint32_t(i), std::string_view{start, length});
        i += length + 1;
    }
    size_t stringBytes = 0;
    auto readString = [&](uint32_t offset, radray::string& out) {
        auto it = strings.find(offset);
        if (it == strings.end() || it->second.size() > kShaderPackMaxSize - stringBytes) return false;
        stringBytes += it->second.size();
        out.assign(it->second);
        return true;
    };
    Cursor shaderRows(segment(Shaders)), passRows(segment(Passes));
    uint32_t nextPass = 0;
    while (!shaderRows.Empty()) {
        ShaderRow row;
        auto& shader = pack.Shaders.emplace_back();
        if (!shaderRows.Read(row) || !readString(row.Id, shader.Id) || row.FirstPass != nextPass) return Fail("shader record");
        for (uint32_t i = 0; i < row.TagCount; ++i) {
            Range tag;
            radray::string key, value;
            if (!shaderRows.Read(tag) || !readString(tag.Offset, key) || !readString(tag.Size, value) ||
                !shader.Tags.emplace(std::move(key), std::move(value)).second) return Fail("tag pair");
        }
        for (uint32_t i = 0; i < row.PassCount; ++i) {
            PassRow src;
            auto& pass = shader.Passes.emplace_back();
            if (!passRows.Read(src) || src.Reserved || !readString(src.Mode, pass.LightMode) || !readString(src.State, pass.RenderState)) return Fail("pass record");
            pass.Family = src.Family;
            pass.PixelLocalFamily = src.PixelLocalFamily;
            pass.KeywordMask = src.Mask;
            ++nextPass;
        }
    }
    if (!passRows.Empty()) return Fail("unowned pass");
    Cursor layouts(segment(Families));
    while (!layouts.Empty()) {
        uint32_t length;
        if (!layouts.Read(length) || !length ||
            !radray::shader::ReadShaderFamilyLayoutBinary(layouts.Take(length), pack.Families.emplace_back())) return Fail("family layout");
    }
    Cursor codes(segment(Code));
    radray::set<std::pair<uint32_t, radray::Hash128>> seen;
    radray::vector<CodeRow> records;
    while (!codes.Empty()) {
        CodeRow row;
        if (!codes.Read(row) || row.Target > 1 || !row.Size || !seen.emplace(row.Target, row.Digest).second) return Fail("bytecode record");
        auto body = codes.Take(row.Size);
        if (body.empty() || radray::HashData128(body.data(), body.size()) != row.Digest) return Fail("bytecode hash");
        if (offsets) offsets->push_back(uint32_t(body.data() - bytes.data()));
        records.push_back(row);
        pack.Bytecode.push_back({radray::shader::ShaderTarget(row.Target), {body.begin(), body.end()}});
    }
    Cursor stages(segment(Stages));
    while (!stages.Empty()) {
        StageRow row;
        if (!stages.Read(row) || row.Stage > 2 || row.CodeIndex >= pack.Bytecode.size()) return Fail("stage record");
        const auto& code = records[row.CodeIndex];
        SrpStageBinding stage{row.Family, row.Variant, radray::shader::ShaderStage(row.Stage), {}, row.CodeIndex, code.Size, code.Digest};
        if (!readString(row.Entry, stage.Entry)) return Fail("stage entry point");
        pack.Stages.push_back(std::move(stage));
    }
    return Valid(pack);
}
}  // namespace

const SrpStageBinding* SrpShaderPack::PixelLocalFragment(const SrpShaderPass& pass, uint32_t variant) const noexcept {
    if (pass.PixelLocalFamily < 0) return nullptr;
    for (const auto& stage : Stages) {
        if (stage.Family == uint32_t(pass.PixelLocalFamily) && stage.Variant == variant && stage.Stage == radray::shader::ShaderStage::Pixel) return &stage;
    }
    return nullptr;
}

bool ReadSrpShaderPack(std::span<const radray::byte> bytes, SrpShaderPack& output, radray::vector<uint32_t>* payloadOffsets) {
    SrpShaderPack parsed;
    radray::vector<uint32_t> offsets;
    if (!Decode(bytes, parsed, payloadOffsets ? &offsets : nullptr)) return false;
    if (payloadOffsets) *payloadOffsets = std::move(offsets);
    output = std::move(parsed);
    return true;
}

bool WriteSrpShaderPack(const SrpShaderPack& pack, radray::vector<radray::byte>& output) {
    if (!Valid(pack)) return false;
    radray::array<radray::vector<radray::byte>, SegmentCount> segments;
    radray::map<std::string_view, uint32_t> strings;
    auto intern = [&](std::string_view value) {
        auto& pool = segments[Strings];
        auto [it, added] = strings.try_emplace(value, uint32_t(pool.size()));
        if (added) {
            AppendBytes(pool, std::as_bytes(std::span{value.data(), value.size()}));
            pool.push_back(radray::byte{});
        }
        return it->second;
    };
    for (const auto& shader : pack.Shaders) {
        Append(segments[Shaders], ShaderRow{intern(shader.Id), uint32_t(segments[Passes].size() / sizeof(PassRow)), uint32_t(shader.Passes.size()), uint32_t(shader.Tags.size())});
        for (const auto& [key, value] : shader.Tags) Append(segments[Shaders], Range{intern(key), intern(value)});
        for (const auto& pass : shader.Passes)
            Append(segments[Passes], PassRow{intern(pass.LightMode), intern(pass.RenderState), pass.Family, pass.PixelLocalFamily, pass.KeywordMask, 0});
    }
    for (const auto& family : pack.Families) {
        auto layout = radray::shader::WriteShaderFamilyLayoutBinary(family);
        if (!layout || layout->size() > kShaderPackMaxSize) return Fail("invalid reflected layout");
        Append(segments[Families], uint32_t(layout->size()));
        AppendBytes(segments[Families], *layout);
    }
    radray::map<std::pair<uint32_t, radray::Hash128>, std::pair<uint32_t, size_t>> hashes;
    radray::vector<uint32_t> remap;
    for (size_t i = 0; i < pack.Bytecode.size(); ++i) {
        const auto& code = pack.Bytecode[i];
        if (uint32_t(code.Target) > 1 || code.Bytes.empty() || code.Bytes.size() > kShaderPackMaxSize) return Fail("invalid bytecode");
        CodeRow row{uint32_t(code.Target), uint32_t(code.Bytes.size()), radray::HashData128(code.Bytes.data(), code.Bytes.size())};
        auto [it, added] = hashes.try_emplace({row.Target, row.Digest}, uint32_t(hashes.size()), i);
        if (added) {
            Append(segments[Code], row);
            AppendBytes(segments[Code], code.Bytes);
        } else if (pack.Bytecode[it->second.second].Bytes != code.Bytes) {
            return Fail("bytecode digest collision");
        }
        remap.push_back(it->second.first);
    }
    for (const auto& stage : pack.Stages)
        Append(segments[Stages], StageRow{stage.Family, stage.Variant, uint32_t(stage.Stage), intern(stage.Entry), remap[stage.Bytecode]});
    Header h{kShaderPackMagic, 3, 0, 0, radray::shader::kShaderToolchainIdentity, 0, 0, {}};
    radray::vector<radray::byte> result(sizeof(h));
    for (size_t i = 0; i < segments.size(); ++i) {
        result.resize((result.size() + 7) & ~size_t(7));
        if (result.size() > kShaderPackMaxSize || segments[i].size() > kShaderPackMaxSize - result.size()) return Fail("pack exceeds 64 MiB");
        h.Directory[i] = {uint32_t(result.size()), uint32_t(segments[i].size())};
        AppendBytes(result, segments[i]);
    }
    h.Total = uint32_t(result.size());
    h.Crc = ShaderPackCrc32(h, result);
    std::memcpy(result.data(), &h, sizeof(h));
    output = std::move(result);
    return true;
}
}  // namespace luciora
