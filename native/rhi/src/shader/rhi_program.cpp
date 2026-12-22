#include <luciora/shader/rhi_program.h>
#include <luciora/shader/spirv_dxil_translator.h>
#include <radray/logger.h>
#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace luciora {
namespace {
namespace gpu = radray::gpu;
using Stage = gpu::ShaderStage;
using Kind = gpu::BindingKind;
using Register = gpu::BindingRegisterClass;
using Resource = compiler::Resource;
using Bytes = std::span<const radray::byte>;
using Buffer = radray::vector<radray::byte>;
void Require(bool valid) {
    if (!valid) throw std::invalid_argument("Invalid RHI program or incompatible stage interface");
}

void Merge(RhiProgramData& d, const compiler::Reflection& reflection, Bytes code, uint32_t offset) {
    auto stage = reflection.Pixel ? Stage::Pixel : Stage::Vertex;
    Require(!code.empty() && code.size() <= kProgramMaxSize);
    d.Interface.Stages |= stage;
    d.Code.push_back({stage, reflection.Entry.c_str(), {code.begin(), code.end()}, offset, uint32_t(code.size()), radray::HashData128(code.data(), code.size())});
    for (auto v : reflection.Vertices) d.Interface.VertexInputs.push_back({"TEXCOORD", v.Location, v.Location, v.Component, v.Width});
    for (const auto& [id, b] : reflection.Bindings) {
        if (b.Kind == Resource::Push) {
            auto& pushes = d.SharedLayout.PushConstants;
            if (pushes.empty()) {
                gpu::PushConstantDescriptor p{.Size = b.Bytes, .Stages = stage};
                if (d.D3D12)
                    p.D3D12 = {{b.Slot, b.Set}};
                else
                    p.Vulkan = {{0}};
                pushes.push_back({p});
                d.Interface.ActivePushConstants.push_back(0);
            } else {
                Require(pushes[0].Push.Size == b.Bytes);
                pushes[0].Push.Stages |= stage;
            }
            continue;
        }
        auto& groups = d.SharedLayout.Groups;
        auto group = std::ranges::find(groups, b.Set, &RhiGroup::GroupSlot);
        if (group == groups.end()) {
            groups.push_back({b.Set, {}});
            group = groups.end() - 1;
        }
        auto& entries = group->Bindings;
        auto found = std::ranges::find_if(entries, [&](const auto& e) { return e.Binding.BindingId == b.Slot; });
        Kind kind = b.Kind == Resource::Uniform ? Kind::CBuffer : b.Kind == Resource::Texel ? Kind::TypedBuffer
                                                              : b.Kind == Resource::Raw     ? (b.Writable ? Kind::RWRawBuffer : Kind::RawBuffer)
                                                              : b.Kind == Resource::Sampler ? Kind::Sampler
                                                                                            : Kind::Texture;
        if (found != entries.end()) {
            Require(found->Name == b.Name.c_str() && found->Binding.Kind == kind && found->Binding.Count == b.Count && found->BufferByteSize == b.Bytes);
            found->Binding.Stages |= stage;
            continue;
        }
        gpu::BindingDescriptor binding{b.Slot, kind, b.Count, stage};
        if (d.D3D12) {
            auto cls = kind == Kind::RWRawBuffer ? Register::UAV : kind == Kind::CBuffer ? Register::CBV
                                                               : kind == Kind::Sampler   ? Register::Sampler
                                                                                         : Register::SRV;
            binding.D3D12 = {{cls, b.Slot, b.Set}};
            if (b.Set == 3 && (b.Name == "LcDrawBases" || b.Name == "LcDrawParams")) d.UsesD3D12DrawBases = true;
        } else
            binding.Vulkan = gpu::VulkanBindingDescriptor{.Set = b.Set, .Binding = b.Slot, .InputAttachmentIndex = b.Attachment};
        entries.push_back({b.Name.c_str(), binding, b.Bytes});
        d.Interface.ActiveBindings.push_back({b.Set, b.Slot});
    }
}
void Append(Buffer& data, Bytes bytes) {
    Require(bytes.size() <= kProgramMaxSize && data.size() <= kProgramMaxSize - bytes.size());
    data.insert(data.end(), bytes.begin(), bytes.end());
}
void Number(Buffer& data, uint32_t value) { Append(data, std::as_bytes(std::span{&value, 1})); }
struct Reader {
    Bytes Data;
    size_t Pos{};
    Bytes Take(size_t size) {
        Require(size <= Data.size() - Pos);
        auto bytes = Data.subspan(Pos, size);
        Pos += size;
        return bytes;
    }
    uint32_t Read() {
        uint32_t value;
        std::memcpy(&value, Take(4).data(), 4);
        return value;
    }
};
constexpr uint32_t kMagic = 0x3743504c;
}  // namespace
bool CompileProgram(std::string_view id, bool d3d, std::span<const ProgramInput> inputs, Buffer& bytes) try {
    Require(!id.empty() && id.size() < 4096 && !inputs.empty() && inputs.size() <= 2);
    Buffer data;
    Number(data, kMagic);
    Number(data, d3d);
    Number(data, uint32_t(inputs.size()));
    Number(data, uint32_t(id.size()));
    Append(data, std::as_bytes(std::span{id.data(), id.size()}));
    data.resize((data.size() + 3) & ~size_t{3});
    for (auto& input : inputs) {
        Require(!input.Vertex.empty() && !input.Pixel.empty());
        for (auto words : {input.Vertex, input.Pixel, d3d ? compiler::Words{} : input.Local}) {
            Require(words.size() <= 4194304);
            Number(data, uint32_t(words.size_bytes()));
            if (words.empty()) continue;
            Require(compiler::ValidateSpirv(words));
            Append(data, std::as_bytes(words));
            if (d3d) {
                auto dxil = compiler::TranslateDxil(words);
                Require(!dxil.empty());
                Number(data, uint32_t(dxil.size()));
                Append(data, dxil);
            }
        }
    }
    bytes.swap(data);
    return true;
} catch (const std::exception& e) {
    RADRAY_ERR_LOG("Program compilation failed: {}", e.what());
    return false;
}

bool ReadProgram(Bytes bytes, RhiPackage& output) try {
    Require(bytes.size() <= kProgramMaxSize);
    Reader reader{bytes};
    Require(reader.Read() == kMagic);
    auto dx = reader.Read(), count = reader.Read(), size = reader.Read();
    Require(dx <= 1 && count >= 1 && count <= 2 && size > 0 && size < 4096);
    auto name = reader.Take(size);
    Require(std::ranges::find(name, std::byte{}) == name.end());
    reader.Take((4 - size % 4) % 4);
    RhiPackage result;
    auto& shader = result.Shaders.emplace_back();
    shader.Id.assign(reinterpret_cast<const char*>(name.data()), name.size());
    for (uint32_t variant = 0; variant < count; variant++) {
        RhiProgramData regular{}, local{};
        regular.D3D12 = dx != 0;
        for (unsigned i = 0; i < 3; i++) {
            size = reader.Read();
            if (i == 2 && !size) continue;
            Require(size > 0 && size % 4 == 0 && size <= 16777216 && (!dx || i != 2));
            auto offset = uint32_t(reader.Pos);
            auto spv = reader.Take(size);
            std::vector<uint32_t> words(size / 4);
            std::memcpy(words.data(), spv.data(), size);
            auto reflection = compiler::ReflectSpirv(words);
            Require(reflection && reflection->Pixel == (i != 0));
            Bytes code = spv;
            if (dx) {
                code = reader.Take(reader.Read());
                Require(compiler::ValidateDxil(code));
                reflection->Entry = "main";
            }
            Merge(i == 2 ? local : regular, *reflection, code, offset);
            if (!i && !dx) local = regular;
        }
        auto family = uint32_t(result.Families.size());
        result.Families.push_back(std::move(regular));
        int32_t paired = -1;
        if (local.Code.size() == 2) {
            paired = int32_t(result.Families.size());
            result.Families.push_back(std::move(local));
        }
        if (!variant) shader.Passes.push_back({"luciora:immediate", family, 0, paired});
        shader.Passes.push_back({"luciora:vanilla_compat", family, variant, paired});
    }
    Require(reader.Pos == bytes.size());
    output = std::move(result);
    return true;
} catch (const std::exception& e) {
    RADRAY_ERR_LOG("Cannot load RHI program: {}", e.what());
    return false;
}

bool CreateBuiltins(bool d3d, RhiPackage& output) try {
    RhiPackage result;
    for (auto& program : compiler::CompileBuiltins(d3d)) {
        auto& shaders = result.Shaders;
        if (shaders.empty() || shaders.back().Id != program.Id.c_str()) shaders.push_back({program.Id.c_str(), {}});
        RhiPass pass{program.Mode.c_str(), uint32_t(result.Families.size())};
        if (program.Mode == "luciora:ui_mirror") pass.RenderState = R"({"blend":"premultiplied","cull":"none","colorWriteMask":"rgba"})";
        shaders.back().Passes.push_back(std::move(pass));
        auto& family = result.Families.emplace_back();
        family.D3D12 = d3d;
        for (auto* stage : {&program.Vertex, &program.Pixel})
            Merge(family, stage->Interface, d3d ? Bytes{stage->Dxil} : std::as_bytes(std::span{stage->Spirv}), 0);
    }
    output = std::move(result);
    return true;
} catch (const std::exception& e) {
    RADRAY_ERR_LOG("Builtin shader compilation failed: {}", e.what());
    return false;
}

const RhiStageCode* RhiPackage::PixelLocalFragment(const RhiPass& pass, uint32_t variant) const {
    if (variant || pass.PixelLocalFamily < 0) return nullptr;
    return &Families.at(pass.PixelLocalFamily).Code.at(1);
}
RhiShaderProgram::RhiShaderProgram(RhiProgramData data, Objects objects) : _data(std::move(data)), _objects(std::move(objects)) {}
radray::shared_ptr<RhiShaderProgram> RhiShaderProgram::Create(gpu::Device& device, const RhiProgramData& desc) {
    if (desc.D3D12 != (device.GetBackend() == gpu::GpuBackend::D3D12)) return {};
    Objects objects;
    RhiProgramData data = desc;
    for (auto& s : data.Code) {
        auto object = device.CreateShader({s.Bytes, desc.D3D12 ? gpu::ShaderBlobCategory::DXIL : gpu::ShaderBlobCategory::SPIRV, s.Stage}).Release();
        if (!object) return {};
        objects.push_back(std::move(object));
        Buffer{}.swap(s.Bytes);
    }
    return radray::shared_ptr<RhiShaderProgram>(new RhiShaderProgram(std::move(data), std::move(objects)));
}
const RhiLayout& RhiShaderProgram::GetLayoutDesc() const noexcept { return _data.SharedLayout; }
const RhiProgramData& RhiShaderProgram::GetFamilyDesc() const noexcept { return _data; }
const RhiInterface* RhiShaderProgram::GetVariantInterface(uint32_t index) const noexcept { return index ? nullptr : &_data.Interface; }
gpu::GpuBackend RhiShaderProgram::GetBackend() const noexcept { return _data.D3D12 ? gpu::GpuBackend::D3D12 : gpu::GpuBackend::Vulkan; }
std::optional<RhiBindingLocation> RhiShaderProgram::FindBinding(std::string_view name) const {
    for (auto& group : _data.SharedLayout.Groups)
        for (auto& entry : group.Bindings)
            if (entry.Name == name)
                return RhiBindingLocation{{group.GroupSlot, entry.Binding.BindingId}, entry.Binding.Kind, entry.Binding.Count, entry.BufferByteSize};
    return {};
}
std::optional<gpu::ShaderEntry> RhiShaderProgram::GetStage(uint32_t index, Stage stage) const {
    if (!index)
        for (size_t k = 0; k < _data.Code.size(); k++)
            if (_data.Code[k].Stage == stage) return gpu::ShaderEntry{_objects[k].get(), _data.Code[k].Entry};
    return {};
}
}  // namespace luciora
