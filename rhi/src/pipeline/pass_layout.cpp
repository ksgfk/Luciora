#include <luciora/pipeline/pass_layout.h>

#include <radray/logger.h>
#include <luciora/graph/resource_uploads.h>

namespace luciora {
namespace {
static_assert(sizeof(luciora_gpu_pass_layout_desc) == 32 && sizeof(luciora_gpu_tiled_stage_desc) == 64 &&
              sizeof(luciora_gpu_tiled_attachment_desc) == 8 && sizeof(luciora_gpu_tiled_attachment_ref) == 16);

bool Convert(const luciora_gpu_tiled_attachment_ref& src, uint32_t count, radray::gpu::TiledAttachmentReference& dst) {
    if ((src.attachment != UINT32_MAX && src.attachment >= count) || (src.aspects & ~7u) || src.read_only > 1 || src.reserved) return false;
    dst = {src.attachment, radray::gpu::TextureAspect(src.aspects), src.read_only != 0};
    return true;
}
}  // namespace

PassLayout::PassLayout(radray::shared_ptr<const radray::gpu::TiledPassLayout> compatible) : _compatible(std::move(compatible)) {}

radray::unique_ptr<PassLayout> PassLayout::Create(radray::gpu::Device& device, const luciora_gpu_pass_layout_desc& desc) {
    if (desc.struct_size != sizeof(desc) || (desc.flags & ~1u) || !desc.attachments || !desc.stages || !desc.attachment_count ||
        desc.attachment_count > 64 || !desc.stage_count || desc.stage_count > 256) return {};
    const auto extension = device.GetExtension<radray::gpu::TiledPassExtension>();
    if (!extension) return {};
    radray::gpu::TiledPassLayoutDesc topology;
    for (const auto& a : std::span{desc.attachments, desc.attachment_count}) {
        auto format = ToTextureFormat(a.format);
        if (format == radray::gpu::TextureFormat::UNKNOWN || !a.samples) return {};
        topology.Attachments.push_back({format, a.samples, radray::gpu::LoadAction::Load});
    }
    for (const auto& s : std::span{desc.stages, desc.stage_count}) {
        if (s.color_count > 8 || s.input_count > 64 || s.preserve_count > desc.attachment_count ||
            (s.color_count && !s.colors) || (s.input_count && !s.inputs) || (s.preserve_count && !s.preserves)) return {};
        auto& stage = topology.Stages.emplace_back();
        stage.ViewMask = s.view_mask;
        for (uint32_t i = 0; i < s.color_count; ++i) {
            if (!Convert(s.colors[i], desc.attachment_count, stage.Colors.emplace_back())) return {};
            if (s.resolves && !Convert(s.resolves[i], desc.attachment_count, stage.Resolves.emplace_back())) return {};
        }
        for (uint32_t i = 0; i < s.input_count; ++i)
            if (!Convert(s.inputs[i], desc.attachment_count, stage.Inputs.emplace_back())) return {};
        if (!Convert(s.depth_stencil, desc.attachment_count, stage.DepthStencil)) return {};
        // RadRay infers preservation from the complete first-use / last-use intervals.
        for (uint32_t i = 0; i < s.preserve_count; ++i)
            if (s.preserves[i] >= desc.attachment_count) return {};
    }
    auto layout = extension->CreateTiledPassLayout(topology, "RenderPearl").Release();
    if (!layout || ((desc.flags & 1u) && !layout->HasExternalDependencies())) return {};
    RADRAY_DEBUG_LOG("RenderPearl layout: {} stages, native tiled={}", topology.Stages.size(), layout->IsNativeTiled());
    return radray::unique_ptr<PassLayout>(new PassLayout(std::move(layout)));
}

const radray::shared_ptr<const radray::gpu::TiledPassLayout>& PassLayout::Compatible() const noexcept {
    return _compatible;
}

radray::shared_ptr<const radray::gpu::TiledPassLayout> PassLayout::Execution(uint64_t clears, uint64_t discards, uint64_t dontLoad) {
    if (!clears && !discards && !dontLoad) return _compatible;
    const auto key = std::tuple{clears, discards, dontLoad};
    if (auto it = _executions.find(key); it != _executions.end()) return it->second;
    auto topology = _compatible->GetDescription();
    for (size_t i = 0; i < topology.Attachments.size(); ++i) {
        if ((clears >> i) & 1u)
            topology.Attachments[i].Load = radray::gpu::LoadAction::Clear;
        else if ((dontLoad >> i) & 1u)
            topology.Attachments[i].Load = radray::gpu::LoadAction::DontCare;
        if ((discards >> i) & 1u) topology.Attachments[i].Store = radray::gpu::StoreAction::Discard;
    }
    auto extension = _compatible->GetOwner().GetExtension<radray::gpu::TiledPassExtension>();
    auto layout = extension->CreateTiledPassLayout(topology, "RenderPearl").Release();
    if (!layout) {
        RADRAY_ERR_LOG("Cannot create RenderPearl tiled pass with clear mask {}", clears);
        return {};
    }
    _executions.emplace(key, layout);
    return layout;
}
}  // namespace luciora
