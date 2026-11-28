#include <raynium/legacy_shader_programs.h>

#include <algorithm>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <raynium/immediate_pipeline.h>
#include <raynium/mesh_pass.h>
#include <raynium/output_pass.h>

namespace raynium {
namespace {
radray::gpu::ShaderStages ToShaderStages(uint32_t mask) {
    radray::gpu::ShaderStages stages{};
    if (mask & (1u << uint8_t(radray::shader::ShaderStage::Vertex))) stages |= radray::gpu::ShaderStage::Vertex;
    if (mask & (1u << uint8_t(radray::shader::ShaderStage::Pixel))) stages |= radray::gpu::ShaderStage::Pixel;
    return stages;
}
}  // namespace

LegacyShaderPrograms::LegacyShaderPrograms(radray::vector<radray::byte> bytes)
    : _bytes(std::move(bytes)) {}

bool LegacyShaderPrograms::Create(std::span<const radray::byte> bytes, radray::unique_ptr<LegacyShaderPrograms>& result) {
    if (result) return false;
    auto owner = radray::unique_ptr<LegacyShaderPrograms>(new LegacyShaderPrograms({bytes.begin(), bytes.end()}));
    if (!bytes.empty() && !ReadShaderPack(owner->_bytes, owner->_entries)) return false;
    result = std::move(owner);
    return true;
}

RasterProgram* LegacyShaderPrograms::GetProgram(
    radray::gpu::Device& device,
    std::string_view name,
    std::span<const radray::byte> external) {
    const bool vk = device.GetBackend() == radray::gpu::GpuBackend::Vulkan;
    auto& cached = _programs[radray::string(name)];
    if (!cached) {
        auto program = radray::make_unique<RasterProgram>();
        const auto lane = vk ? radray::shader::ShaderTarget::SPIRV : radray::shader::ShaderTarget::DXIL;
        if (external.empty()) {
            if (!ShaderProgram::Create(_entries, name, lane, program->Program)) return nullptr;
        } else {
            program->ExternalBytes.assign(external.begin(), external.end());
            radray::vector<ShaderPackEntry> entries;
            if (!ReadShaderPack(program->ExternalBytes, entries) || entries.size() != 2 ||
                entries[0].Name != name || entries[1].Name != name || !ShaderProgram::Create(entries, name, lane, program->Program)) {
                return nullptr;
            }
        }
        const auto& artifact = program->Program->Artifact();
        if (artifact.RootConstants().size() > 1 || !artifact.Samplers().empty()) return nullptr;
        radray::vector<radray::gpu::PushConstantDescriptor> push;
        for (const auto& root : artifact.RootConstants()) {
            if (!vk || root.Offset || !root.Size || root.Size > device.GetCapabilities().Limits.MaxPushConstantBytes) return nullptr;
            program->PushBytes = root.Size;
            push.push_back({0, root.Size, ToShaderStages(root.StageMask), {}, radray::gpu::PushConstantDescriptor::VulkanLocation{0}});
        }
        radray::array<radray::vector<radray::gpu::BindingDescriptor>, 2> bindings;
        for (const auto& binding : artifact.Bindings()) {
            const auto kind = radray::shader::DecodeBindingKind(binding.Type);
            if (!vk && binding.Group == 3 && binding.Binding == 0 && kind == radray::gpu::BindingKind::CBuffer && binding.Count == 1) {
                const radray::gpu::BindingDescriptor desc{
                    0,
                    radray::gpu::BindingKind::CBuffer,
                    1,
                    radray::gpu::ShaderStage::Vertex,
                    radray::gpu::D3D12BindingDescriptor{radray::gpu::BindingRegisterClass::CBV, 0, 3},
                    {},
                };
                program->DrawBasesLayout = device.CreateBindingGroupLayout({{&desc, 1}}).Release();
                if (!program->DrawBasesLayout) return nullptr;
                continue;
            }
            if (!vk && binding.Group == 2 && binding.Binding == 0 && kind == radray::gpu::BindingKind::CBuffer && binding.Count == 1) {
                if (binding.TypeIndex >= artifact.Types().size() || !push.empty()) return nullptr;
                program->PushBytes = artifact.Types()[binding.TypeIndex].Size;
                if (!program->PushBytes || program->PushBytes > device.GetCapabilities().Limits.MaxPushConstantBytes) return nullptr;
                push.push_back({0, program->PushBytes, ToShaderStages(binding.StageMask), radray::gpu::PushConstantDescriptor::D3D12Location{0, 2}, {}});
                continue;
            }
            const bool cb = kind == radray::gpu::BindingKind::CBuffer;
            const bool texture = kind == radray::gpu::BindingKind::Texture;
            const bool texel = kind == radray::gpu::BindingKind::TypedBuffer;
            if (binding.Group != (cb ? 0u : 1u) || binding.Count != 1 ||
                (!cb && !texture && !texel && kind != radray::gpu::BindingKind::Sampler)) {
                RADRAY_ERR_LOG("Unsupported vanilla shader binding: {}", name);
                return nullptr;
            }
            const uint32_t logical = cb || vk ? binding.Binding : binding.Binding * 2 + (texture || texel ? 0u : 1u);
            bindings[binding.Group].push_back({
                logical,
                *kind,
                1,
                ToShaderStages(binding.StageMask),
                radray::gpu::D3D12BindingDescriptor{
                    cb ? radray::gpu::BindingRegisterClass::CBV : texture || texel ? radray::gpu::BindingRegisterClass::SRV
                                                                                   : radray::gpu::BindingRegisterClass::Sampler,
                    cb ? logical : logical / 2,
                    binding.Group,
                },
                radray::gpu::VulkanBindingDescriptor{binding.Group, logical},
            });
            if (cb || texture || texel) {
                program->Required[binding.Group].push_back(logical);
                if (logical < 64u)
                    program->RequiredMask[binding.Group] |= uint64_t{1} << logical;
                else
                    program->HasHighBindings = true;
            } else {
                program->Samplers.push_back(logical);
                if (logical < 64u)
                    program->SamplerMask |= uint64_t{1} << logical;
                else
                    program->HasHighBindings = true;
            }
        }
        radray::vector<radray::gpu::PipelineLayoutGroupDescriptor> groups;
        for (uint32_t group = 0; group < 2; ++group) {
            if (!bindings[group].empty()) {
                program->Groups[group] = device.CreateBindingGroupLayout({bindings[group]}).Release();
                if (!program->Groups[group]) return nullptr;
                groups.push_back({group, program->Groups[group].get()});
            }
        }
        if (program->DrawBasesLayout) groups.push_back({2, program->DrawBasesLayout.get()});
        program->Layout = device.CreatePipelineLayout({groups, push}).Release();
        const auto blob = vk ? radray::gpu::ShaderBlobCategory::SPIRV : radray::gpu::ShaderBlobCategory::DXIL;
        program->Vs = device.CreateShader({*artifact.FindStageBytecode(radray::shader::ShaderStage::Vertex), blob, radray::gpu::ShaderStage::Vertex}).Release();
        program->Ps = device.CreateShader({*artifact.FindStageBytecode(radray::shader::ShaderStage::Pixel), blob, radray::gpu::ShaderStage::Pixel}).Release();
        if (!program->Layout || !program->Vs || !program->Ps) return nullptr;
        cached = std::move(program);
    }
    return cached.get();
}

radray::unique_ptr<radray::gpu::GraphicsPipelineState> MeshPassResources::CreateLegacyTerrainPipeline(
    radray::gpu::Device& device,
    const ShaderProgram& program,
    radray::gpu::Shader* vs,
    radray::gpu::Shader* ps,
    radray::gpu::PipelineLayout* layout,
    uint32_t i,
    bool wireframe,
    radray::Nullable<radray::gpu::PipelineCache*> cache) {
    const radray::gpu::VertexBufferLayout layouts[]{
        {0, 28, radray::gpu::VertexStepMode::Vertex},
        {1, 16, radray::gpu::VertexStepMode::Instance},
    };
    const radray::gpu::VertexAttribute attributes[]{
        {0, 0, "POSITION", 0, radray::gpu::VertexFormat::FLOAT32X3, 0},
        {0, 12, "COLOR", 0, radray::gpu::VertexFormat::UNORM8X4, 1},
        {0, 16, "TEXCOORD", 0, radray::gpu::VertexFormat::FLOAT32X2, 2},
        {0, 24, "TEXCOORD", 1, radray::gpu::VertexFormat::UINT16X2, 3},
        {1, 0, "TEXCOORD", 2, radray::gpu::VertexFormat::SINT32X3, 4},
        {1, 12, "TEXCOORD", 3, radray::gpu::VertexFormat::UINT32, 5},
    };
    const radray::gpu::VertexAttribute alphaAttributes[]{
        attributes[0],
        attributes[1],
        attributes[2],
        {1, 0, "TEXCOORD", 2, radray::gpu::VertexFormat::SINT32X3, 3},
    };
    const bool alpha = i == OitBounds || i == OitTransmittance;
    const auto state = TerrainRasterState(i, wireframe);
    radray::gpu::VertexInputState input{};
    input = {
        layouts,
        alpha ? std::span<const radray::gpu::VertexAttribute>{alphaAttributes} : std::span<const radray::gpu::VertexAttribute>{attributes},
    };
    return device.CreateGraphicsPipelineState({
                                                  .PipelineLayout = layout,
                                                  .VS = radray::gpu::ShaderEntry{vs, program.Entry(radray::shader::ShaderStage::Vertex)},
                                                  .PS = radray::gpu::ShaderEntry{ps, program.Entry(radray::shader::ShaderStage::Pixel)},
                                                  .VertexInput = input,
                                                  .Primitive = state.Primitive,
                                                  .DepthStencil = state.DepthStencil,
                                                  .MultiSample = radray::gpu::MultiSampleState::Default(),
                                                  .ColorTargets = state.ColorTargets,
                                                  .Cache = cache,
                                              })
        .Release();
}
bool MeshPassResources::CreateLegacy(
    radray::gpu::Device& device,
    std::span<const radray::byte> shaders,
    radray::unique_ptr<MeshPassResources>& output,
    radray::Nullable<radray::gpu::PipelineCache*> cache) {
    RADRAY_PROFILE_SCOPE_N("Raynium.MeshPass.Create");
    if (output) RADRAY_ABORT("Pass resources output occupied");
    auto objects = radray::make_unique<Objects>();
    objects->Legacy = radray::make_unique<LegacyObjects>();
    auto& p = *objects->Legacy;
    const bool vk = device.GetBackend() == radray::gpu::GpuBackend::Vulkan;
    radray::vector<ShaderPackEntry> entries;
    if (!ReadShaderPack(shaders, entries)) return false;
    for (size_t i = 0; i < kTerrainPrograms.size(); ++i) {
        auto& program = p.Programs[i];
        if (!ShaderProgram::Create(entries, kTerrainPrograms[i], vk ? radray::shader::ShaderTarget::SPIRV : radray::shader::ShaderTarget::DXIL, program.Shader) ||
            !ValidateTerrainShader(program.Shader->Artifact(), kTerrainPrograms[i])) {
            return false;
        }
        const auto& artifact = program.Shader->Artifact();
        const auto blob = vk ? radray::gpu::ShaderBlobCategory::SPIRV : radray::gpu::ShaderBlobCategory::DXIL;
        program.Vs = device.CreateShader({*artifact.FindStageBytecode(radray::shader::ShaderStage::Vertex), blob, radray::gpu::ShaderStage::Vertex}).Release();
        program.Ps = device.CreateShader({*artifact.FindStageBytecode(radray::shader::ShaderStage::Pixel), blob, radray::gpu::ShaderStage::Pixel}).Release();
        if (!program.Vs || !program.Ps) {
            RADRAY_ERR_LOG("Cannot create terrain shader stages");
            return false;
        }
    }
    if (!SupportsTerrainTargets(device)) return false;
    const radray::gpu::BindingDescriptor passBinding{
        0,
        radray::gpu::BindingKind::CBuffer,
        1,
        radray::gpu::ShaderStage::Vertex | radray::gpu::ShaderStage::Pixel,
        radray::gpu::D3D12BindingDescriptor{radray::gpu::BindingRegisterClass::CBV, 0, 0},
        radray::gpu::VulkanBindingDescriptor{0, 0},
    };
    const radray::gpu::BindingDescriptor materialBindings[]{
        {1, radray::gpu::BindingKind::Texture, 1, radray::gpu::ShaderStage::Pixel, radray::gpu::D3D12BindingDescriptor{radray::gpu::BindingRegisterClass::SRV, 0, 1}, radray::gpu::VulkanBindingDescriptor{1, 1}},
        {2, radray::gpu::BindingKind::Texture, 1, radray::gpu::ShaderStage::Vertex, radray::gpu::D3D12BindingDescriptor{radray::gpu::BindingRegisterClass::SRV, 1, 1}, radray::gpu::VulkanBindingDescriptor{1, 2}},
        {3, radray::gpu::BindingKind::Sampler, 1, radray::gpu::ShaderStage::Pixel, radray::gpu::D3D12BindingDescriptor{radray::gpu::BindingRegisterClass::Sampler, 0, 1}, radray::gpu::VulkanBindingDescriptor{1, 3}},
        {4, radray::gpu::BindingKind::Sampler, 1, radray::gpu::ShaderStage::Vertex, radray::gpu::D3D12BindingDescriptor{radray::gpu::BindingRegisterClass::Sampler, 1, 1}, radray::gpu::VulkanBindingDescriptor{1, 4}},
    };
    p.PassGroupLayout = device.CreateBindingGroupLayout({{&passBinding, 1}}).Release();
    p.MaterialGroupLayout = device.CreateBindingGroupLayout({materialBindings}).Release();
    radray::array<radray::gpu::BindingDescriptor, 4> oitBindings;
    for (uint32_t i = 0; i < 4; ++i) {
        oitBindings[i] = {
            i,
            radray::gpu::BindingKind::Texture,
            1,
            radray::gpu::ShaderStage::Pixel,
            radray::gpu::D3D12BindingDescriptor{radray::gpu::BindingRegisterClass::SRV, i, 2},
            radray::gpu::VulkanBindingDescriptor{2, i},
        };
    }
    p.OitGroupLayout = device.CreateBindingGroupLayout({oitBindings}).Release();
    if (!p.OitGroupLayout || !p.PassGroupLayout || !p.MaterialGroupLayout) {
        RADRAY_ERR_LOG("Cannot create SOLID shaders or bindings");
        return false;
    }
    for (uint32_t i = 0; i < kTerrainPrograms.size(); ++i) {
        auto& program = p.Programs[i];
        radray::vector<radray::gpu::PipelineLayoutGroupDescriptor> groups;
        groups.push_back({0, p.PassGroupLayout.get()});
        groups.push_back({1, p.MaterialGroupLayout.get()});
        if (i >= OitTransmittance) groups.push_back({2, p.OitGroupLayout.get()});
        program.PipelineLayout = device.CreatePipelineLayout({groups, {}}).Release();
        if (!program.PipelineLayout) {
            RADRAY_ERR_LOG("Cannot create terrain pipeline layout");
            return false;
        }
        program.Pipeline = CreateLegacyTerrainPipeline(
            device, *program.Shader, program.Vs.get(), program.Ps.get(), program.PipelineLayout.get(), i, false, cache);
        if (!program.Pipeline) {
            RADRAY_ERR_LOG("Cannot create terrain pipeline: {}", kTerrainPrograms[i]);
            return false;
        }
    }
    const auto& solid = p.Programs[Solid];
    p.Wireframe = CreateLegacyTerrainPipeline(
        device, *solid.Shader, solid.Vs.get(), solid.Ps.get(), solid.PipelineLayout.get(), Solid, true, cache);
    for (uint32_t i = 0; i < p.Programs.size(); ++i) {
        using I = TerrainInput;
        auto& groups = objects->Groups[i];
        groups[0] = {p.PassGroupLayout, {{I::Frame, 0}}};
        groups[1] = {p.MaterialGroupLayout, {{I::Atlas, 1}, {I::Lightmap, 2}, {I::AtlasSampler, 3}, {I::LightSampler, 4}}};
        if (i >= OitTransmittance) {
            groups[2] = {p.OitGroupLayout, {{I::DepthBounds, 0}, {i == OitAccumulate ? I::Coeff0 : I::DepthBounds, 1},
                                            {i == OitAccumulate ? I::Coeff1 : I::DepthBounds, 2}, {I::DepthBounds, 3}}};
        }
        objects->States[i] = p.Programs[i].Pipeline.get();
    }
    objects->States[Wireframe] = p.Wireframe.get();
    output = radray::unique_ptr<MeshPassResources>(new MeshPassResources(std::move(objects)));
    return true;
}


OutputPassResources::OutputPassResources(radray::unique_ptr<Objects> objects)
    : _objects(std::move(objects)) {}

bool OutputPassResources::CreateLegacy(
    radray::gpu::Device& device,
    std::span<const radray::byte> shaders,
    radray::unique_ptr<OutputPassResources>& out,
    radray::Nullable<radray::gpu::PipelineCache*> cache) {
    if (out) RADRAY_ABORT("Output pass resource output occupied");
    auto objects = radray::make_unique<Objects>();
    auto& p = *objects;
    const bool vk = device.GetBackend() == radray::gpu::GpuBackend::Vulkan;
    if (!ShaderProgram::Create(shaders, "output", vk ? radray::shader::ShaderTarget::SPIRV : radray::shader::ShaderTarget::DXIL, p.Program)) return false;
    const auto& artifact = p.Program->Artifact();
    if (!ValidateOutputShader(artifact)) return false;
    const radray::gpu::BindingDescriptor bindings[]{
        {0, radray::gpu::BindingKind::Texture, 1, radray::gpu::ShaderStage::Pixel, radray::gpu::D3D12BindingDescriptor{radray::gpu::BindingRegisterClass::SRV, 0, 0}, radray::gpu::VulkanBindingDescriptor{0, 0}},
        {1, radray::gpu::BindingKind::CBuffer, 1, radray::gpu::ShaderStage::Pixel, radray::gpu::D3D12BindingDescriptor{radray::gpu::BindingRegisterClass::CBV, 1, 0}, radray::gpu::VulkanBindingDescriptor{0, 1}},
    };
    p.Bindings = device.CreateBindingGroupLayout({bindings}).Release();
    if (!p.Bindings) return false;
    const radray::gpu::PipelineLayoutGroupDescriptor group{0, p.Bindings.get()};
    p.Layout = device.CreatePipelineLayout({{&group, 1}, {}}).Release();
    const auto blob = vk ? radray::gpu::ShaderBlobCategory::SPIRV : radray::gpu::ShaderBlobCategory::DXIL;
    p.Vs = device.CreateShader({*artifact.FindStageBytecode(radray::shader::ShaderStage::Vertex), blob, radray::gpu::ShaderStage::Vertex}).Release();
    p.Ps = device.CreateShader({*artifact.FindStageBytecode(radray::shader::ShaderStage::Pixel), blob, radray::gpu::ShaderStage::Pixel}).Release();
    if (!p.Layout || !p.Vs || !p.Ps) return false;
    auto primitive = radray::gpu::PrimitiveState::Default();
    primitive.Cull = radray::gpu::CullMode::None;
    const auto target = radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::BGRA8_UNORM);
    p.Pipeline = device.CreateGraphicsPipelineState({
                                                        .PipelineLayout = p.Layout.get(),
                                                        .VS = radray::gpu::ShaderEntry{p.Vs.get(), p.Program->Entry(radray::shader::ShaderStage::Vertex)},
                                                        .PS = radray::gpu::ShaderEntry{p.Ps.get(), p.Program->Entry(radray::shader::ShaderStage::Pixel)},
                                                        .Primitive = primitive,
                                                        .MultiSample = radray::gpu::MultiSampleState::Default(),
                                                        .ColorTargets = {&target, 1},
                                                        .Cache = cache,
                                                    })
                     .Release();
    if (!p.Pipeline) return false;
    out = radray::unique_ptr<OutputPassResources>{new OutputPassResources(std::move(objects))};
    return true;
}


radray::gpu::GraphicsPipelineState* ImmediatePipeline::ResolveLegacy(
    radray::gpu::Device& device, radray::gpu::TextureFormat depthFormat, const std::optional<radray::gpu::DepthStencilState>& depth) {
    if (auto found = _variants.find(depthFormat); found != _variants.end()) return found->second.get();
    auto pso = device.CreateGraphicsPipelineState({
                                                      .PipelineLayout = Program->Layout.get(),
                                                      .VS = radray::gpu::ShaderEntry{Program->Vs.get(), Program->Program->Entry(radray::shader::ShaderStage::Vertex)},
                                                      .PS = radray::gpu::ShaderEntry{Program->Ps.get(), Program->Program->Entry(radray::shader::ShaderStage::Pixel)},
                                                      .VertexInput = {State.Vertices, State.Attributes},
                                                      .Primitive = State.Primitive,
                                                      .DepthStencil = depth,
                                                      .MultiSample = radray::gpu::MultiSampleState::Default(),
                                                      .ColorTargets = State.Colors,
                                                      .Cache = _cache,
                                                  })
                   .Release();
    if (!pso) return nullptr;
    auto* result = pso.get();
    _variants.emplace(depthFormat, std::move(pso));
    return result;
}
}  // namespace raynium
