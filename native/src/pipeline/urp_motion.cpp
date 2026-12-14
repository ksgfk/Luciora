#include <luciora/pipeline/urp_motion.h>

#include <span>
#include <utility>
#include <luciora/pipeline/kernel_pass.h>

namespace luciora {
namespace {
bool RecordParts(WorldDraws& draws, RasterPassPlan::LocalColor& velocity, const RasterPassPlan::Target& depth) {
    if (!draws.Has(Opaque)) return true;
    const auto& input = draws.Input;
    const auto& frame = input.Frame;
    auto& memory = *input.Memory;
    auto* pass = draws.Begin("Urp.PartVelocity", {.Local = &velocity}, &depth);
    if (!pass) return false;
    auto& area = FrameArray<radray::Rect>(memory, 1).front();
    area = draws.Area;
    std::pmr::vector<RasterOp> commands{draws.Imports.Scratch()};
    commands.emplace_back(&area);
    for (const auto& item : input.Draws.Queue(Opaque)) {
        if (item.viewport.width || item.viewport.height) continue;
        const bool instanced = item.kind == LC_WORLD_INSTANCE_BATCH;
        auto* handle = ResolveHandle(input.Owner, instanced ? frame.instances[item.index].pipeline : frame.draws[item.index].pipeline);
        if (!handle) return false;
        auto* program = handle->Impl->SelectVelocity();
        if (!program) continue;
        if (instanced) {
            auto batch = frame.instances[item.index];
            if (!draws.MapScissor(batch.scissor)) continue;
            if (!pass->AddInstancedGeometry(memory, commands, batch, input.Geometry[item.index], input.Owner, program)) return false;
        } else {
            auto draw = frame.draws[item.index];
            if (!draws.MapScissor(draw.scissor)) continue;
            if (!pass->AddDraw(memory, commands, draw, input.Owner, program)) return false;
        }
    }
    if (commands.size() == 1) return true;
    pass->Finish(memory, commands);
    pass->Replay(draws.Graph, draws.Imports, draws.Shared.Timestamps, draws.Shared.Instances, draws.Shared.Indirect);
    return true;
}
}  // namespace

void UrpMotion::Upload(WorldDraws& draws) {
    using radray::gpu::BufferUse;
    const auto& frame = draws.Input.Frame;
    if (!frame.instance_count) return;
    static constexpr lc_world_part kEmpty{};
    const auto bytes = std::as_bytes(frame.part_count ? std::span{frame.parts, frame.part_count} : std::span{&kEmpty, 1});
    draws.Imports.Parts = draws.Graph.CreateDynamicBuffer(
        {.MaxSize = bytes.size(), .Usage = BufferUse::Resource, .Alignment = sizeof(lc_world_part), .Residency = StreamResidency(bytes.size())},
        radray::RDGUploadSource::BorrowedBytes(bytes));
}

radray::RDGTextureHandle UrpMotion::Record(SrpShaderLibrary& library, WorldDraws& draws, const RasterPassPlan::Target& color,
                                           const RasterPassPlan::Target& depth, radray::RDGTextureHandle distance, const TemporalReprojection& settings) {
    using radray::gpu::LoadAction;
    using radray::gpu::TextureUse;
    const auto* material = library.Builtin("luciora:urp_lighting");
    const auto* kernel = material ? material->Find("luciora:motion_snapshot", 0) : nullptr;
    if (!kernel) return {};
    auto* motion = draws.Local(radray::gpu::TextureFormat::RGBA16_FLOAT, TextureUse::RenderTarget | TextureUse::Resource);
    draws.Imports.Scene.OpaqueScene = draws.Local(radray::gpu::TextureFormat::RGBA16_FLOAT, TextureUse::RenderTarget | TextureUse::Resource)->Handle;
    const radray::array targets{KernelPass::Target{.Texture = draws.Imports.Scene.OpaqueScene, .Load = LoadAction::DontCare},
                                KernelPass::Target{.Texture = motion->Handle, .Load = LoadAction::DontCare}};
    const radray::array inputs{
        KernelPass::Binding{.Name = "PerView", .Buffer = draws.Imports.WorldViewBuffer(draws.Width, draws.Height)},
        KernelPass::Binding{.Name = "SceneDepth", .Texture = depth.Local->Handle, .View = {.Dim = radray::gpu::TextureDimension::Dim2D, .Range = {0, 1, 0, 1, radray::gpu::TextureAspect::Depth}}},
        KernelPass::Binding{.Name = "SceneColor", .Texture = color.Local->Handle},
        KernelPass::Binding{.Name = "SurfaceDistance", .Texture = distance.IsValid() ? distance : color.Local->Handle}};
    struct Snapshot {
        float CameraMotion[3];
        uint32_t HasSurface;
    };
    const Snapshot snapshot{{settings.Translation[0], settings.Translation[1], settings.Translation[2]}, uint32_t(distance.IsValid())};
    auto pass = KernelPass::Create(library, *kernel, 0, inputs, std::as_bytes(std::span{&snapshot, 1}));
    if (!pass || !std::move(*pass).AddFullscreenRaster(draws.Graph, "Urp.MotionSnapshot", draws.Area, targets)) return {};
    if (!RecordParts(draws, *motion, depth)) return {};
    return motion->Handle;
}
}  // namespace luciora
