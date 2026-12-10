#include <luciora/scene/mesh_pass.h>
#include <luciora/shader/srp_shader_library.h>

#include <algorithm>
#include <span>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/types.h>

namespace luciora {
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

MeshPassResources::MeshPassResources(radray::gpu::Device& device, SrpShaderLibrary& library, const MaterialArchetype& terrain)
    : _device(device), _library(library), _terrain(terrain), _objects(radray::make_unique<Objects>()) {}

const MeshPassResources* MeshPassResources::LinearWorld() const {
    if (!_linear && !Create(_device, _library, _terrain, _linear, true)) return nullptr;
    return _linear.get();
}

std::span<const TerrainBindingGroup> MeshPassResources::Groups(uint32_t stage) const noexcept {
    return _objects->Groups[stage];
}

bool MeshPassResources::SupportsWireframe() const noexcept {
    return !_objects->Regular[Wireframe].States.empty();
}

radray::gpu::GraphicsPipelineState* MeshPassResources::Resolve(Program& program, std::span<const radray::gpu::TextureFormat> colors,
                                                               radray::gpu::TextureFormat depth) const {
    for (const auto& state : program.States)
        if (state.Depth == depth && std::ranges::equal(colors, state.Colors)) return state.Pso;
    if (program.Key.ColorTargets.size() != colors.size() || !radray::gpu::IsDepthStencilFormat(depth)) return nullptr;
    auto key = program.Key;
    for (size_t i = 0; i < colors.size(); ++i) key.ColorTargets[i].Format = colors[i];
    key.DepthStencil->Format = depth;
    auto* pso = _library.Graphics(key).Get();
    if (pso) {
        auto& state = program.States.emplace_back();
        state.Colors.assign(colors.begin(), colors.end());
        state.Depth = depth;
        state.Pso = pso;
    }
    return pso;
}

radray::gpu::GraphicsPipelineState* MeshPassResources::Pipeline(uint32_t stage, bool wireframe, bool compact,
                                                                std::span<const radray::gpu::TextureFormat> colors,
                                                                radray::gpu::TextureFormat depth) const {
    if (wireframe && stage <= Translucent)
        return Resolve(compact ? _objects->CompactWire : _objects->Regular[Wireframe], colors, depth);
    if (compact && stage > Cutout) return nullptr;
    return Resolve(compact ? _objects->Compact[stage] : _objects->Regular[stage], colors, depth);
}

bool MeshPassResources::Create(radray::gpu::Device& device, SrpShaderLibrary& library, const MaterialArchetype& terrain,
                               radray::unique_ptr<MeshPassResources>& output, bool linearWorld) {
    if (output || !SupportsTerrainTargets(device)) return false;
    auto result = radray::unique_ptr<MeshPassResources>(new MeshPassResources(device, library, terrain));
    auto& objects = *result->_objects;
    const auto prebuild = [&](Program& program, const radray::GraphicsPsoKey& key) {
        program.Key = key;
        radray::InlineVector<radray::gpu::TextureFormat, 2> colors;
        for (const auto& target : key.ColorTargets) colors.push_back(target.Format);
        return result->Resolve(program, colors, key.DepthStencil->Format);
    };
    constexpr std::string_view kModes[]{"luciora:vanilla_forward", "luciora:oit_bounds", "luciora:oit_transmittance", "luciora:oit_accumulate"};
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
        const auto mode = kModes[stage < OitBounds ? 0 : stage - OitBounds + 1];
        const auto* pass = terrain.Find(mode, linearWorld && (stage <= Translucent || stage == OitAccumulate) ? 0x80000001u : 1u);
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
            if (input.InputKind == TerrainInput::Frame &&
                (loc->BufferByteSize != 224 || !loc->TypeIndex || !ValidateTerrainFrameLayout(asset.GetLayoutDesc().Types, *loc->TypeIndex))) return false;
            groups[group].Layout = layout->GetGroupLayout(group).Release();
            if (!groups[group].Layout) return false;
            groups[group].Bindings.push_back({input.InputKind, loc->Reference.BindingId});
            ++mapped;
        }
        if (mapped != iface->ActiveBindings.size()) return false;
        auto key = TerrainRasterState(stage);
        if (linearWorld && stage <= Translucent) key.ColorTargets.front().Format = radray::gpu::TextureFormat::RGBA16_FLOAT;
        key.Shader = pass->Shader.GetHandle();
        key.Variant = *variant;
        key.ExplicitLayout = std::move(layout);
        key.VertexLayouts = {{0, 28, radray::gpu::VertexStepMode::Vertex}, {1, 16, radray::gpu::VertexStepMode::Instance}};
        using F = radray::gpu::VertexFormat;
        key.VertexAttributes = {{0, 0, "POSITION", 0, F::FLOAT32X3}, {0, 12, "COLOR", 0, F::UNORM8X4}, {0, 16, "TEXCOORD", 0, F::FLOAT32X2}, {0, 24, "TEXCOORD", 1, F::UINT16X2}, {1, 0, "TEXCOORD", 2, F::SINT32X3}, {1, 12, "TEXCOORD", 3, F::UINT32}};
        if (!prebuild(objects.Regular[stage], key)) return false;
        if (stage == Solid || stage == Cutout) {
            auto compact = key;
            compact.VertexLayouts[0].ArrayStride = 24;
            compact.VertexAttributes[0].Format = F::FLOAT16X4;
            for (size_t i = 1; i < 4; ++i) compact.VertexAttributes[i].Offset -= 4;
            if (!prebuild(objects.Compact[stage], compact)) return false;
            if (stage == Cutout) continue;
            SetPolygonMode(compact.Primitive, device, true);
            prebuild(objects.CompactWire, compact);
            SetPolygonMode(key.Primitive, device, true);
            prebuild(objects.Regular[Wireframe], key);
        }
    }
    output = std::move(result);
    return true;
}
}  // namespace luciora
