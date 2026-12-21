#include <luciora/geometry/mesh_pass.h>
#include <luciora/graph/world_view_globals.h>
#include <luciora/shader/srp_shader_library.h>

#include <algorithm>
#include <span>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/types.h>

namespace luciora {

bool MeshPassResources::SupportsTerrainTargets(radray::gpu::Device& device) {
    if (device.GetCapabilities().Limits.MaxColorAttachments < 2) {
        RADRAY_ERR_LOG("Terrain OIT requires two color attachments");
        return false;
    }
    for (auto format : {radray::gpu::TextureFormat::RGBA32_FLOAT, radray::gpu::TextureFormat::RGBA16_FLOAT}) {
        auto support = device.QueryTextureSupport({
            radray::gpu::TextureDimension::Dim2D,
            format,
            radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource | radray::gpu::TextureUse::CopySource | radray::gpu::TextureUse::CopyDestination,
        });
        if (!support.Supported || !support.Blending) {
            RADRAY_ERR_LOG("Terrain OIT floating-point attachments or blending unsupported");
            return false;
        }
    }
    return true;
}

radray::GraphicsPsoKey MeshPassResources::TerrainRasterState(uint32_t stage) {
    auto primitive = radray::gpu::PrimitiveState::Default();
    primitive.Cull = radray::gpu::CullMode::Back;
    primitive.UnclippedDepth = false;
    primitive.FaceClockwise = radray::gpu::FrontFace::CW;
    auto depth = radray::gpu::DepthStencilState::Default();
    depth.Format = radray::gpu::TextureFormat::D32_FLOAT;
    depth.DepthTestEnable = true;
    depth.DepthWriteEnable = stage <= Translucent;
    depth.DepthCompare = radray::gpu::CompareFunction::GreaterEqual;
    radray::array<radray::gpu::ColorTargetState, 2> targets{
        radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::RGBA8_UNORM),
        radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::RGBA8_UNORM),
    };
    if (stage == Translucent) {
        targets[0].Blend = radray::gpu::BlendState{
            {radray::gpu::BlendFactor::SrcAlpha, radray::gpu::BlendFactor::OneMinusSrcAlpha, radray::gpu::BlendOperation::Add},
            {radray::gpu::BlendFactor::One, radray::gpu::BlendFactor::OneMinusSrcAlpha, radray::gpu::BlendOperation::Add},
        };
    }
    if (stage >= OitBounds && stage <= OitAccumulate) {
        targets[0].Format = stage == OitBounds ? radray::gpu::TextureFormat::RGBA32_FLOAT : radray::gpu::TextureFormat::RGBA16_FLOAT;
        const radray::gpu::BlendComponent add{
            radray::gpu::BlendFactor::One,
            radray::gpu::BlendFactor::One,
            stage == OitBounds ? radray::gpu::BlendOperation::Max : radray::gpu::BlendOperation::Add,
        };
        targets[0].Blend = radray::gpu::BlendState{add, add};
        targets[1] = targets[0];
    }
    radray::GraphicsPsoKey state{};
    state.Primitive = primitive;
    state.DepthStencil = depth;
    state.ColorTargets.assign(targets.begin(), targets.begin() + (stage == OitTransmittance ? 2 : 1));
    return state;
}

MeshPassResources::MeshPassResources(SrpShaderLibrary& library)
    : _library(library), _objects(radray::make_unique<Objects>()) {}

std::span<const TerrainBindingGroup> MeshPassResources::Groups(uint32_t stage, const radray::gpu::TiledStageTarget* target) const noexcept {
    if (target && target->Layout->IsNativeTiled() && _objects->Regular[stage].PixelLocal) return _objects->LocalGroups[stage];
    return _objects->Groups[stage];
}

bool MeshPassResources::IsUrp() const noexcept {
    return _urp;
}

bool MeshPassResources::UsesShadowMap() const noexcept {
    return _urp && _shadows;
}

void MeshPassResources::EnableShadows(bool enabled) noexcept {
    _shadows = enabled;
}

bool MeshPassResources::SupportsWireframe() const noexcept {
    if (!_urp) return !_objects->Regular[Wireframe].States.empty();
    const auto hdr = radray::gpu::TextureFormat::RGBA16_FLOAT;
    return Resolve(_objects->Regular[Wireframe], {&hdr, 1}, radray::gpu::TextureFormat::D32_FLOAT) != nullptr;
}

radray::gpu::GraphicsPipelineState* MeshPassResources::Resolve(Program& program, std::span<const radray::gpu::TextureFormat> colors,
                                                               radray::gpu::TextureFormat depth, const radray::gpu::TiledStageTarget* target) const {
    for (const auto& state : program.States)
        if (state.Depth == depth && std::ranges::equal(colors, state.Colors) && bool(state.Target) == bool(target) &&
            (!target || *state.Target == *target)) return state.Pso;
    if (program.Key.ColorTargets.size() != colors.size() || !radray::gpu::IsDepthStencilFormat(depth)) return nullptr;
    auto key = program.Key;
    for (size_t i = 0; i < colors.size(); ++i) key.ColorTargets[i].Format = colors[i];
    key.DepthStencil->Format = depth;
    if (target && target->Layout->IsNativeTiled()) key.PixelLocalVariant = program.PixelLocal;
    auto* pso = _library.Graphics(key, target).Get();
    if (pso) {
        auto& state = program.States.emplace_back();
        state.Colors.assign(colors.begin(), colors.end());
        state.Depth = depth;
        if (target) state.Target = *target;
        state.Pso = pso;
    }
    return pso;
}

radray::gpu::GraphicsPipelineState* MeshPassResources::Pipeline(uint32_t stage, bool wireframe, bool compact,
                                                                std::span<const radray::gpu::TextureFormat> colors,
                                                                radray::gpu::TextureFormat depth, const radray::gpu::TiledStageTarget* target) const {
    if (wireframe && stage <= Translucent)
        return Resolve(compact ? _objects->CompactWire : _objects->Regular[Wireframe], colors, depth);
    if (compact && stage > Cutout) return nullptr;
    return Resolve(compact ? _objects->Compact[stage] : _objects->Regular[stage], colors, depth, target);
}

bool MeshPassResources::Create(radray::gpu::Device& device, SrpShaderLibrary& library, const MaterialArchetype& terrain,
                               radray::unique_ptr<MeshPassResources>& output, bool urp) {
    if (output || !SupportsTerrainTargets(device)) return false;
    auto result = radray::unique_ptr<MeshPassResources>(new MeshPassResources(library));
    result->_urp = urp;
    auto& objects = *result->_objects;
    const auto define = [&](Program& program, const radray::GraphicsPsoKey& key) {
        program.Key = key;
        // URP normally submits packed section meshes. Resolve compatibility
        // vertex formats and OIT variants only when a draw actually uses them.
        if (urp) return true;
        radray::InlineVector<radray::gpu::TextureFormat, 2> colors;
        for (const auto& target : key.ColorTargets) colors.push_back(target.Format);
        return result->Resolve(program, colors, key.DepthStencil->Format) != nullptr;
    };
    constexpr std::string_view kModes[]{"luciora:vanilla_forward", "luciora:oit_bounds", "luciora:oit_transmittance", "luciora:oit_accumulate"};
    constexpr std::string_view kUrpModes[]{"luciora:urp_forward", "luciora:urp_oit_bounds", "luciora:urp_oit_transmittance", "luciora:urp_oit_accumulate"};
    constexpr std::string_view kSurfaces[]{"SURFACE=SOLID", "SURFACE=CUTOUT", "SURFACE=TRANSLUCENT"};
    using K = radray::gpu::BindingKind;
    struct Input {
        std::string_view Name;
        TerrainInput InputKind;
        K Kind;
        uint32_t Group, Stages;
    };
    constexpr uint32_t kForward = (1u << Solid) | (1u << Cutout) | (1u << Translucent);
    constexpr uint32_t kShaded = kForward | (1u << OitAccumulate);
    constexpr uint32_t kAll = kShaded | (1u << OitBounds) | (1u << OitTransmittance);
    const Input kInputs[]{
        {"PerView", TerrainInput::PerView, K::CBuffer, 0, kAll},
        {"UrpGgxEnergy", TerrainInput::GgxEnergy, K::Texture, 0, urp ? kShaded : 0u},
        {"UrpTransmission", TerrainInput::Transmission, K::Texture, 0, urp ? kShaded : 0u},
        {"UrpTransmissionMoment", TerrainInput::TransmissionMoment, K::Texture, 0, urp ? kShaded : 0u},
        {"UrpCloudExtinction", TerrainInput::CloudExtinction, K::Texture, 0, urp ? kShaded : 0u},
        {"LinearClampSampler", TerrainInput::LinearSampler, K::Sampler, 0, urp ? kShaded : 0u},
        {"UrpShadowMap", TerrainInput::ShadowMap, K::Texture, 0, urp ? kShaded : 0u},
        {"LcTerrainParams", TerrainInput::Parameters, K::CBuffer, 2, kAll},
        {"Atlas", TerrainInput::Atlas, K::Texture, 2, kAll},
        {"Lightmap", TerrainInput::Lightmap, K::Texture, 2, kShaded},
        {"AtlasSampler", TerrainInput::AtlasSampler, K::Sampler, 2, kAll},
        {"LightmapSampler", TerrainInput::LightSampler, K::Sampler, 0, kShaded},
        {"DepthBounds", TerrainInput::DepthBounds, K::Texture, 1, (1u << OitTransmittance) | (1u << OitAccumulate)},
        {"Coeff0", TerrainInput::Coeff0, K::Texture, 1, 1u << OitAccumulate},
        {"Coeff1", TerrainInput::Coeff1, K::Texture, 1, 1u << OitAccumulate},
    };
    for (uint32_t stage = Solid; stage <= OitAccumulate; ++stage) {
        const auto mode = (urp ? kUrpModes : kModes)[stage < OitBounds ? 0 : stage - OitBounds + 1];
        const auto* pass = terrain.Find(mode, 1);
        const auto variant = pass ? pass->FindVariant(stage <= Translucent ? kSurfaces[stage] : "Default") : std::nullopt;
        if (!variant) return false;
        auto& asset = *pass->Shader.Get();
        const auto iface = asset.GetVariantInterface(*variant);
        auto layout = library.Layout(*pass, *variant).Release();
        if (!iface || !layout || !iface->ActivePushConstants.empty() || iface->Stages != radray::gpu::ShaderStage::Graphics) return false;
        size_t mapped = 0;
        auto& groups = objects.Groups[stage];
        for (const auto& input : kInputs) {
            if (!(input.Stages & (1u << stage))) continue;
            const auto loc = asset.FindBinding(input.Name);
            if (!loc || std::ranges::find(iface->ActiveBindings, loc->Reference) == iface->ActiveBindings.end()) return false;
            const auto group = loc->Reference.GroupSlot;
            if (group != input.Group || loc->Count != 1 || input.Kind != loc->Kind) return false;
            if (input.InputKind == TerrainInput::PerView && loc->BufferByteSize != sizeof(PerViewUniforms)) return false;
            if (input.InputKind == TerrainInput::Parameters && loc->BufferByteSize != 32) return false;
            groups[group].Layout = layout->GetGroupLayout(group).Release();
            if (!groups[group].Layout) return false;
            const auto& srgb = pass->State.SrgbTextures;
            groups[group].Bindings.push_back({input.InputKind, loc->Reference.BindingId, std::ranges::find(srgb, loc->Reference) != srgb.end()});
            ++mapped;
        }
        if (mapped != iface->ActiveBindings.size()) return false;
        auto key = TerrainRasterState(stage);
        if (urp && stage <= Translucent) key.ColorTargets.front().Format = radray::gpu::TextureFormat::RGBA16_FLOAT;
        if (!pass->State.Apply(key.Primitive, key.DepthStencil, key.ColorTargets)) return false;
        key.Shader = pass->Shader.GetHandle();
        key.Variant = *variant;
        key.ExplicitLayout = std::move(layout);
        key.VertexLayouts = {{0, 28, radray::gpu::VertexStepMode::Vertex}, {1, 16, radray::gpu::VertexStepMode::Instance}};
        using F = radray::gpu::VertexFormat;
        key.VertexAttributes = {{0, 0, "POSITION", 0, F::FLOAT32X3}, {0, 12, "COLOR", 0, F::UNORM8X4}, {0, 16, "TEXCOORD", 0, F::FLOAT32X2}, {0, 24, "TEXCOORD", 1, F::UINT16X2}, {1, 0, "TEXCOORD", 2, F::SINT32X3}, {1, 12, "TEXCOORD", 3, F::UINT32}};
        if (pass->PixelLocalShader) {
            auto local = library.Layout(*pass, *variant, true).Release();
            if (!local) return false;
            auto& localGroups = objects.LocalGroups[stage];
            for (uint32_t i = 0; i < groups.size(); ++i) {
                if (!groups[i].Layout) continue;
                localGroups[i].Layout = local->GetGroupLayout(i).Release();
                if (!localGroups[i].Layout) return false;
                localGroups[i].Bindings = groups[i].Bindings;
            }
            objects.Regular[stage].PixelLocal = radray::PixelLocalShaderVariant{pass->PixelLocalShader.GetHandle(), *variant, std::move(local)};
        }
        if (!define(objects.Regular[stage], key)) return false;
        if (stage == Solid || stage == Cutout) {
            auto compact = key;
            compact.VertexLayouts[0].ArrayStride = 24;
            compact.VertexAttributes[0].Format = F::FLOAT16X4;
            for (size_t i = 1; i < 4; ++i) compact.VertexAttributes[i].Offset -= 4;
            if (!define(objects.Compact[stage], compact)) return false;
            if (stage == Cutout) continue;
            SetPolygonMode(compact.Primitive, device, true);
            define(objects.CompactWire, compact);
            SetPolygonMode(key.Primitive, device, true);
            define(objects.Regular[Wireframe], key);
        }
    }
    output = std::move(result);
    return true;
}
}  // namespace luciora
