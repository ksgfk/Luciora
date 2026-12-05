#include <raynium/scene/mesh_pass.h>
#include <raynium/shader/srp_shader_library.h>

#include <algorithm>
#include <span>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/types.h>

namespace raynium {
namespace {
struct FrameMember {
    const char* Name;
    uint32_t Offset, Size, Scalar, Rows;
};
constexpr FrameMember kFrameMembers[]{
    {"Projection", 0, 64, 1, 4},
    {"View", 64, 64, 1, 4},
    {"CameraBlock", 128, 16, 2, 1},
    {"CameraFraction", 144, 16, 1, 1},
    {"FogColor", 160, 16, 1, 1},
    {"FogDistances", 176, 16, 1, 1},
    {"AtlasSizeAndInverse", 192, 16, 1, 1},
    {"TerrainFade", 208, 16, 3, 1},
};

bool ValidateTerrainFrameLayout(std::span<const radray::shader::ShaderTypeRecord> types, uint32_t root) {
    if (root >= types.size() || types[root].Size != 224) return false;
    using K = radray::shader::ShaderTypeKind;
    for (const auto& m : kFrameMembers) {
        const auto member = radray::shader::FindShaderTypeMember(types, root, m.Name);
        if (!member || member->AbsoluteOffset != m.Offset || member->Size != m.Size || member->ElementSize != m.Size ||
            member->ArrayStride || member->MatrixStride != (m.Rows == 4 ? 16u : 0u) || uint32_t(member->ScalarKind) != m.Scalar ||
            member->RowCount != m.Rows || member->ColumnCount != 4 || member->ElementCount != 1 ||
            member->RowMajor || member->Kind != (m.Rows == 4 ? K::Matrix : K::Vector)) return false;
    }
    return true;
}

}  // namespace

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

MeshPassResources::MeshPassResources(radray::unique_ptr<Objects> objects)
    : _objects(std::move(objects)) {}

std::span<const TerrainBindingGroup> MeshPassResources::Groups(uint32_t stage) const noexcept {
    return _objects->Groups[stage];
}

bool MeshPassResources::SupportsWireframe() const noexcept {
    return WireframePipeline() != nullptr;
}

radray::gpu::GraphicsPipelineState* MeshPassResources::WireframePipeline() const noexcept {
    return _objects->States[Wireframe];
}

radray::gpu::GraphicsPipelineState* MeshPassResources::Pipeline(uint32_t pass, bool wireframe, bool compact) const noexcept {
    if (compact) return wireframe ? _objects->CompactWire : pass == Cutout ? _objects->CompactCutout : _objects->CompactSolid;
    return _objects->States[wireframe && pass <= Translucent ? Wireframe : pass];
}

bool MeshPassResources::Create(radray::gpu::Device& device, SrpShaderLibrary& library, const MaterialArchetype& terrain,
                               radray::unique_ptr<MeshPassResources>& output, std::string_view forwardMode) {
    if (output || !SupportsTerrainTargets(device)) return false;
    auto objects = radray::make_unique<Objects>();
    const std::string_view modes[]{forwardMode, "raynium:oit_bounds", "raynium:oit_transmittance", "raynium:oit_accumulate"};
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
    constexpr Input kInputs[]{
        {"Frame", TerrainInput::Frame, K::CBuffer, 0, kAll},
        {"Atlas", TerrainInput::Atlas, K::Texture, 2, kAll},
        {"Lightmap", TerrainInput::Lightmap, K::Texture, 2, kShaded},
        {"AtlasSampler", TerrainInput::AtlasSampler, K::Sampler, 2, kAll},
        {"LightSampler", TerrainInput::LightSampler, K::Sampler, 2, kShaded},
        {"DepthBounds", TerrainInput::DepthBounds, K::Texture, 1, (1u << OitTransmittance) | (1u << OitAccumulate)},
        {"Coeff0", TerrainInput::Coeff0, K::Texture, 1, 1u << OitAccumulate},
        {"Coeff1", TerrainInput::Coeff1, K::Texture, 1, 1u << OitAccumulate},
    };
    for (uint32_t stage = Solid; stage <= OitAccumulate; ++stage) {
        const auto mode = modes[stage < OitBounds ? 0 : stage - OitBounds + 1];
        const auto* pass = terrain.Find(mode, 1);
        const auto variant = pass ? pass->FindVariant(stage <= Translucent ? kSurfaces[stage] : "Default") : std::nullopt;
        if (!variant) return false;
        auto& asset = *pass->Shader.Get();
        const auto iface = asset.GetVariantInterface(*variant);
        auto layout = library.Layout(*pass, *variant).Release();
        if (!iface || !layout || !iface->ActivePushConstants.empty() || iface->Stages != radray::gpu::ShaderStage::Graphics) return false;
        size_t mapped = 0;
        auto& groups = objects->Groups[stage];
        for (const auto& input : kInputs) {
            if (!(input.Stages & (1u << stage))) continue;
            const auto loc = asset.FindBinding(input.Name);
            if (!loc || std::ranges::find(iface->ActiveBindings, loc->Reference) == iface->ActiveBindings.end()) return false;
            const auto group = loc->Reference.GroupSlot;
            if (group != input.Group || loc->Count != 1 || input.Kind != loc->Kind) return false;
            if (input.InputKind == TerrainInput::Frame &&
                (loc->BufferByteSize != 224 || !loc->TypeIndex || !ValidateTerrainFrameLayout(asset.GetLayoutDesc().Types, *loc->TypeIndex))) return false;
            groups[group].Layout = layout->GetGroupLayout(group).Release();
            if (!groups[group].Layout) return false;
            groups[group].Bindings.push_back({input.InputKind, loc->Reference.BindingId});
            ++mapped;
        }
        if (mapped != iface->ActiveBindings.size()) return false;
        auto key = TerrainRasterState(stage);
        key.Shader = pass->Shader.GetHandle();
        key.Variant = *variant;
        key.ExplicitLayout = std::move(layout);
        key.VertexLayouts = {{0, 28, radray::gpu::VertexStepMode::Vertex}, {1, 16, radray::gpu::VertexStepMode::Instance}};
        using F = radray::gpu::VertexFormat;
        key.VertexAttributes = {{0, 0, "POSITION", 0, F::FLOAT32X3}, {0, 12, "COLOR", 0, F::UNORM8X4}, {0, 16, "TEXCOORD", 0, F::FLOAT32X2}, {0, 24, "TEXCOORD", 1, F::UINT16X2}, {1, 0, "TEXCOORD", 2, F::SINT32X3}, {1, 12, "TEXCOORD", 3, F::UINT32}};
        objects->States[stage] = library.Graphics(key).Get();
        if (!objects->States[stage]) return false;
        if (stage == Solid || stage == Cutout) {
            auto compact = key;
            compact.VertexLayouts[0].ArrayStride = 24;
            compact.VertexAttributes[0].Format = F::FLOAT16X4;
            for (size_t i = 1; i < 4; ++i) compact.VertexAttributes[i].Offset -= 4;
            auto& state = stage == Solid ? objects->CompactSolid : objects->CompactCutout;
            state = library.Graphics(compact).Get();
            if (!state) return false;
            if (stage == Cutout) continue;
            SetPolygonMode(compact.Primitive, device, true);
            objects->CompactWire = library.Graphics(compact).Get();
            SetPolygonMode(key.Primitive, device, true);
            objects->States[Wireframe] = library.Graphics(key).Get();
        }
    }
    output = radray::unique_ptr<MeshPassResources>(new MeshPassResources(std::move(objects)));
    return true;
}
}  // namespace raynium
