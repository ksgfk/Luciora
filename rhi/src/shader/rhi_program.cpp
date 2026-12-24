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
    auto stage = reflection.Compute ? Stage::Compute : reflection.Pixel ? Stage::Pixel
                                                                        : Stage::Vertex;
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
                                                                                            : (b.Writable ? Kind::RWTexture : Kind::Texture);
        if (found != entries.end()) {
            Require(found->Name == b.Name.c_str() && found->Binding.Kind == kind && found->Binding.Count == b.Count && found->BufferByteSize == b.Bytes);
            found->Binding.Stages |= stage;
            continue;
        }
        gpu::BindingDescriptor binding{b.Slot, kind, b.Count, stage};
        if (d.D3D12) {
            auto cls = (kind == Kind::RWRawBuffer || kind == Kind::RWTexture) ? Register::UAV : kind == Kind::CBuffer ? Register::CBV
                                                                                              : kind == Kind::Sampler ? Register::Sampler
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
constexpr uint32_t kMagic = 0x3843504c;
void WriteString(Buffer& data, std::string_view value) {
    Require(value.size() <= 65535);
    Number(data, uint32_t(value.size()));
    Append(data, std::as_bytes(std::span{value}));
    while (data.size() % 4) data.push_back(std::byte{});
}
std::string ReadString(Reader& reader) {
    auto n = reader.Read();
    Require(n <= 65535);
    auto bytes = reader.Take(n);
    Require(std::ranges::find(bytes, std::byte{}) == bytes.end());
    reader.Take((4 - n % 4) % 4);
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}
void WriteReflection(Buffer& data, const compiler::Reflection& reflection) {
    Number(data, reflection.Pixel);
    WriteString(data, reflection.Entry);
    Number(data, uint32_t(reflection.Vertices.size()));
    for (auto v : reflection.Vertices) {
        Number(data, v.Location);
        Number(data, v.Width);
        Number(data, uint32_t(v.Component));
    }
    Number(data, uint32_t(reflection.Bindings.size()));
    for (const auto& [id, b] : reflection.Bindings) {
        WriteString(data, b.Name);
        Number(data, uint32_t(b.Kind));
        Number(data, b.Set);
        Number(data, b.Slot);
        Number(data, b.Count);
        Number(data, b.Bytes);
        Number(data, b.Attachment.value_or(UINT32_MAX));
        Number(data, b.Writable);
    }
}
compiler::Reflection ReadReflection(Reader& reader, bool pixel) {
    Require(reader.Read() == uint32_t(pixel));
    compiler::Reflection result{ReadString(reader), pixel, {}, {}};
    auto vertices = reader.Read();
    Require(!result.Entry.empty() && vertices <= 256 && (!pixel || !vertices));
    for (uint32_t i = 0; i < vertices; ++i) {
        auto location = reader.Read(), width = reader.Read(), type = reader.Read();
        Require(location < 256 && width >= 1 && width <= 4 && type <= uint32_t(compiler::Scalar::Boolean));
        result.Vertices.push_back({location, width, compiler::Scalar(type)});
    }
    auto count = reader.Read();
    Require(count <= 4096);
    for (uint32_t i = 0; i < count; ++i) {
        auto& b = result.Bindings[i];
        b.Name = ReadString(reader);
        auto kind = reader.Read();
        b.Set = reader.Read();
        b.Slot = reader.Read();
        b.Count = reader.Read();
        b.Bytes = reader.Read();
        auto attachment = reader.Read(), writable = reader.Read();
        Require(kind <= uint32_t(Resource::Push) && writable <= 1 && b.Count && b.Count <= 65536);
        b.Kind = Resource(kind);
        if (attachment != UINT32_MAX) b.Attachment = attachment;
        b.Writable = writable != 0;
    }
    return result;
}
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
            if (words.empty()) {
                Number(data, 0);
                continue;
            }
            auto reflection = compiler::ReflectSpirv(words);
            Require(reflection.has_value() && !reflection->Compute);
            std::vector<std::byte> dxil;
            Bytes code = std::as_bytes(words);
            if (d3d) {
                dxil = compiler::TranslateDxil(words);
                Require(compiler::ValidateDxil(dxil));
                code = dxil;
                reflection->Entry = "main";
            }
            Number(data, uint32_t(code.size()));
            WriteReflection(data, *reflection);
            Append(data, code);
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
            auto reflection = ReadReflection(reader, i != 0);
            auto offset = uint32_t(reader.Pos);
            auto code = reader.Take(size);
            Merge(i == 2 ? local : regular, reflection, code, offset);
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
        else if (program.RenderState != "{}") pass.RenderState = program.RenderState.c_str();
        shaders.back().Passes.push_back(std::move(pass));
        auto& family = result.Families.emplace_back();
        family.D3D12 = d3d;
        for (auto* stage : {&program.Vertex, &program.Pixel})
            if (!stage->Spirv.empty() || !stage->Dxil.empty()) Merge(family, stage->Interface, d3d ? Bytes{stage->Dxil} : std::as_bytes(std::span{stage->Spirv}), 0);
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
