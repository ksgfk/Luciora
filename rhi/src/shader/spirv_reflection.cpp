#include <luciora/shader/spirv_reflection.h>
#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <source_location>
#include <spirv-tools/libspirv.hpp>
#define SPV_ENABLE_UTILITY_CODE
#include <spirv/unified1/spirv.h>

namespace luciora::compiler {
namespace {
void Require(bool ok, std::source_location where = std::source_location::current()) {
    if (!ok) throw std::invalid_argument("Invalid or unsupported SPIR-V interface at line " + std::to_string(where.line()));
}
std::string Name(Words words) {
    const auto* ptr = reinterpret_cast<const char*>(words.data());
    auto end = std::find(ptr, ptr + words.size_bytes(), '\0');
    Require(end != ptr + words.size_bytes() && end - ptr <= 4096);
    return {ptr, end};
}
}  // namespace
uint32_t Instruction::operator[](size_t index) const {
    Require(index < Args.size());
    return Args[index];
}
Module::Module(uint32_t bound) : _defs(bound) {}
const Instruction& Module::Def(uint32_t id) const {
    Require(id < _defs.size() && _defs[id].Op);
    return _defs[id];
}
uint32_t Module::Literal(uint32_t id) const {
    auto& i = Def(id);
    Require(i.Op == SpvOpConstant && i.Args.size() == 3);
    return i[2];
}
uint32_t Module::Decoration(uint32_t id, uint32_t kind, uint32_t fallback, uint32_t member) const {
    auto it = _decorations.find({id, member, kind});
    return it == _decorations.end() ? fallback : it->second;
}
uint32_t Module::Width(uint32_t type) const {
    const auto& t = Def(type);
    return t.Op == SpvOpTypeVector ? t[2] : 1;
}
Scalar Module::Component(uint32_t type) const {
    const auto& t = Def(type);
    if (t.Op == SpvOpTypeVector) return Component(t[1]);
    if (t.Op == SpvOpTypeBool) return Scalar::Boolean;
    if ((t.Op != SpvOpTypeInt && t.Op != SpvOpTypeFloat) || t[1] != 32) throw std::invalid_argument("Unsupported scalar type " + std::to_string(t.Op));
    return t.Op == SpvOpTypeFloat ? Scalar::Float : t[2] ? Scalar::Signed
                                                         : Scalar::Unsigned;
}
uint32_t Module::Size(uint32_t type, uint32_t stride, unsigned depth) const {
    Require(depth < 32);
    const auto& t = Def(type);
    uint64_t size = 0;
    if (t.Op == SpvOpTypeStruct) {
        for (uint32_t k = 1; k < t.Args.size(); ++k) {
            uint64_t offset = Decoration(type, SpvDecorationOffset, UINT32_MAX, k - 1);
            size = std::max(size, offset + Size(t[k], Decoration(type, SpvDecorationMatrixStride, 0, k - 1), depth + 1));
        }
    } else if (t.Op == SpvOpTypeArray)
        size = uint64_t(Decoration(type, SpvDecorationArrayStride, 0)) * Literal(t[2]);
    else if (t.Op == SpvOpTypeMatrix)
        size = uint64_t(stride) * t[2];
    else {
        (void)Component(type);
        size = 4 * Width(type);
    }
    Require(size && size <= 65536);
    return uint32_t(size);
}
bool ValidateSpirv(Words words) {
    if (words.size() < 5 || words.size() > 4194304 || words[0] != SpvMagicNumber || words[3] > 1048576) return false;
    spvtools::SpirvTools tools(SPV_ENV_VULKAN_1_2);
    tools.SetMessageConsumer([](spv_message_level_t, const char*, const spv_position_t& at, const char* msg) {
        std::fprintf(stderr, "SPIR-V instruction %zu: %s\n", at.index, msg);
    });
    return tools.Validate(words.data(), words.size());
}

Module Module::Create(Words words) {
    Require(ValidateSpirv(words));
    Module m(words[3]);
    std::map<uint32_t, std::string> names;
    auto& iface = m.Interface;
    for (size_t p = 5; p < words.size();) {
        uint32_t n = words[p] >> 16;
        Require(n > 0 && n <= words.size() - p);
        Instruction i{words[p] & 65535, words.subspan(p + 1, n - 1)};
        m.Code.push_back(i);
        p += n;
        bool result = false, typed = false;
        SpvHasResultAndType(SpvOp(i.Op), &result, &typed);
        if (result) m._defs.at(i[typed ? 1 : 0]) = i;
        if (i.Op == SpvOpEntryPoint) {
            Require(!m.EntryId && (i[0] == SpvExecutionModelVertex || i[0] == SpvExecutionModelFragment || i[0] == SpvExecutionModelGLCompute));
            m.EntryId = i[1];
            iface.Pixel = i[0] == SpvExecutionModelFragment;
            iface.Compute = i[0] == SpvExecutionModelGLCompute;
            iface.Entry = Name(i.Args.subspan(2));
        } else if (i.Op == SpvOpName)
            names[i[0]] = Name(i.Args.subspan(1));
        else if (i.Op == SpvOpDecorate || i.Op == SpvOpMemberDecorate) {
            size_t k = i.Op == SpvOpDecorate ? 1 : 2;
            m._decorations[{i[0], k == 1 ? UINT32_MAX : i[1], i[k]}] = i.Args.size() > k + 1 ? i[k + 1] : 1;
        }
    }
    Require(m.EntryId && !iface.Entry.empty());
    for (auto i : m.Code) {
        if (i.Op != SpvOpVariable) continue;
        auto id = i[1], storage = i[2], type = m.Def(i[0])[2];
        if (storage == SpvStorageClassInput && !iface.Pixel) {
            auto location = m.Decoration(id, SpvDecorationLocation);
            if (location != UINT32_MAX) iface.Vertices.push_back({location, m.Width(type), m.Component(type)});
        }
        if (storage != SpvStorageClassUniform && storage != SpvStorageClassPushConstant && storage != SpvStorageClassStorageBuffer &&
            storage != SpvStorageClassUniformConstant) continue;
        Binding b;
        b.Set = m.Decoration(id, SpvDecorationDescriptorSet);
        b.Slot = m.Decoration(id, SpvDecorationBinding);
        if (m.Def(type).Op == SpvOpTypeArray) {
            b.Count = m.Literal(m.Def(type)[2]);
            type = m.Def(type)[1];
        }
        auto t = m.Def(type);
        b.Name = names[id];
        if (t.Op == SpvOpTypeStruct && !names[type].empty()) b.Name = names[type];
        if (b.Name.empty()) b.Name = "resource_" + std::to_string(b.Set) + "_" + std::to_string(b.Slot);
        Require(b.Count && b.Count <= 65536);
        if (storage == SpvStorageClassUniform || storage == SpvStorageClassPushConstant) {
            b.Kind = storage == SpvStorageClassPushConstant || b.Name == "LcPush" ? Resource::Push : Resource::Uniform;
            b.Bytes = m.Size(type);
            if (storage == SpvStorageClassPushConstant) {
                b.Set = 3;
                b.Slot = 0;
            }
        } else if (storage == SpvStorageClassStorageBuffer) {
            b.Kind = Resource::Raw;
            b.Writable = !m.Decoration(id, SpvDecorationNonWritable, 0);
            if (t.Op == SpvOpTypeStruct) {
                bool readOnly = true;
                for (uint32_t k = 1; k < t.Args.size(); ++k) readOnly &= m.Decoration(type, SpvDecorationNonWritable, 0, k - 1) != 0;
                b.Writable &= !readOnly;
            }
        } else if (t.Op == SpvOpTypeSampler)
            b.Kind = Resource::Sampler;
        else {
            if (t.Op == SpvOpTypeSampledImage) t = m.Def(t[1]);
            Require(t.Op == SpvOpTypeImage);
            b.Kind = t[2] == SpvDimBuffer ? Resource::Texel : Resource::Texture;
            if (t[2] == SpvDimCube)
                b.Shape = ImageShape::Cube;
            else if (t[4])
                b.Shape = ImageShape::Array;
            b.Comparison = t[3] == 1;
            if (t[2] == SpvDimSubpassData) b.Attachment = m.Decoration(id, SpvDecorationInputAttachmentIndex);
        }
        Require(b.Set < 4 && b.Slot < 65535);
        iface.Bindings.emplace(id, std::move(b));
    }
    return m;
}
std::optional<Reflection> ReflectSpirv(Words words) {
    try {
        return Module::Create(words).Interface;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "SPIR-V reflection: %s\n", e.what());
        return {};
    }
}
}  // namespace luciora::compiler
