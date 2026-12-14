#include <luciora/pipeline/urp_ripples.h>

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>
#include <luciora/pipeline/kernel_pass.h>

namespace luciora {
UrpRipples::UrpRipples(radray::IntrusivePtr<radray::GpuTexture> image) : _image(std::move(image)) {}

uint32_t UrpRipples::Patch::Mapping(uint32_t tile, int32_t dx, int32_t dz) {
    if (tile >= 8 || dx <= -int32_t(kBlocks) || dx >= int32_t(kBlocks) || dz <= -int32_t(kBlocks) || dz >= int32_t(kBlocks)) return 0;
    return (uint32_t(dx) & 255u) | ((uint32_t(dz) & 255u) << 8) | ((tile + 1u) << 16);
}

radray::IntrusivePtr<radray::GpuTexture> UrpRipples::CreateImage(radray::gpu::Device& device, uint32_t count) {
    using radray::gpu::TextureUse;
    return radray::GpuTexture::Create(device, {.Dim = radray::gpu::TextureDimension::Dim2D, .Width = kExtent, .Height = count * kExtent, .Format = radray::gpu::TextureFormat::RGBA16_FLOAT, .Usage = TextureUse::Resource | TextureUse::UnorderedAccess}).Release();
}

bool UrpRipples::Integrate(SrpShaderLibrary& library, const MaterialArchetype& material, radray::RDGBuilder& graph,
                           radray::RDGBufferHandle patches, radray::RDGTextureHandle previous, radray::RDGTextureHandle output,
                           uint32_t count, float seconds) {
    const auto* solver = material.Find("luciora:ripples", 0);
    const auto desc = graph.GetTextureDescriptor(output);
    if (!solver || !desc || count == 0 || count > 8 || desc->Width != kExtent || desc->Height != kExtent * count ||
        !(seconds >= 0.f && seconds <= .25f)) return false;
    const auto steps = std::max(1u, uint32_t(std::ceil(30.f * seconds)));
    const float dt = seconds / float(steps);
    struct Integration {
        float Dt, Remaining;
        uint32_t First, Padding;
    };
    for (uint32_t i = 0; i < steps; ++i) {
        const auto target = i + 1 == steps ? output : graph.CreateTexture(*desc);
        const radray::array args{KernelPass::Binding{.Name = "Patches", .Buffer = patches, .Stride = sizeof(uint32_t)},
                                 KernelPass::Binding{.Name = "Previous", .Texture = previous},
                                 KernelPass::Binding{.Name = "Result", .Texture = target}};
        const Integration step{dt, dt * (float(steps - i) - .5f), uint32_t(i == 0), 0};
        auto pass = KernelPass::Create(library, *solver, 0, args, std::as_bytes(std::span{&step, 1}));
        if (!pass || !std::move(*pass).AddCompute(graph, "Urp.Ripples", {kBlocks, kBlocks, count})) return false;
        previous = target;
    }
    return true;
}

bool UrpRipples::Record(SrpShaderLibrary& library, WorldDraws& draws, std::optional<UrpRipples>& history, bool enabled) {
    auto& imports = draws.Imports;
    auto& scene = imports.Scene;
    scene.WaveField = imports.GgxEnergy;
    const auto* view = draws.Shared.View;
    const auto& frame = draws.Input.Frame;
    if (!(frame.flags & LC_WORLD_MAIN)) return true;
    if (!enabled || !frame.volume || !view || !view->wake_count || !view->environment) {
        history.reset();
        return true;
    }
    const auto count = view->wake_count;
    if (count > 8 || !std::isfinite(view->seconds)) return false;
    auto& device = imports.Slot().GetDevice();
    auto spare = history ? std::move(history->_spare) : radray::IntrusivePtr<radray::GpuTexture>{};
    if (!spare || spare->GetDesc().Height != count * kExtent) spare = CreateImage(device, count);
    if (!spare) return false;
    UrpRipples next(std::move(spare));
    next._seconds = view->seconds;
    next._frame = imports.ViewFrame();
    next._environment = view->environment;
    next._count = count;
    float elapsed = history ? next._seconds - history->_seconds : 0.f;
    // WorldSeconds has a 2^20-tick period. Camera cuts do not erase a wake,
    // but a missed submission or a discontinuous level clock must not reuse it.
    if (elapsed < -52000.f) elapsed += 1048576.f / 20.f;
    const bool reuse = history && history->_environment == next._environment && history->_frame + 1u == next._frame &&
                       elapsed >= 0.f && elapsed <= .25f &&
                       history->_image->GetSubmittedStates().UniformState() != radray::gpu::TextureSyncState::Undefined();
    auto patches = FrameArray<Patch>(*draws.Input.Memory, count);
    for (uint32_t i = 0; i < count; ++i) {
        const auto& source = view->wakes[i];
        const auto& cells = frame.volume->boundaries[i];
        const float x = view->camera_fraction[0] + source.position[0];
        const float y = view->camera_fraction[1] + source.position[1];
        const float z = view->camera_fraction[2] + source.position[2];
        if (!(std::abs(x) < 64.f && std::abs(y) < 64.f && std::abs(z) < 64.f)) return false;
        auto& current = next._origins[i];
        current = {cells.entity, view->camera_block[0] + int32_t(std::floor(x)), view->camera_block[2] + int32_t(std::floor(z)),
                   view->camera_block[1] + int32_t(std::floor(y - 1.f / 64))};
        auto& patch = patches[i];
        patch.X = 12 + x - std::floor(x);
        patch.Z = 12 + z - std::floor(z);
        patch.Motion = source.motion;
        patch.Remap = 0;
        std::ranges::copy(cells.water, patch.Rows.begin());
        if (reuse) {
            for (uint32_t j = 0; j < history->_count; ++j) {
                const auto& old = history->_origins[j];
                if (old.Entity != current.Entity || old.Level != current.Level) continue;
                patch.Remap = Patch::Mapping(j, current.X - old.X, current.Z - old.Z);
                break;
            }
        }
    }
    const auto bytes = std::as_bytes(patches);
    const auto buffer = draws.Graph.CreateDynamicBuffer(
        {.MaxSize = bytes.size(), .Usage = radray::gpu::BufferUse::Resource, .Alignment = sizeof(uint32_t), .Residency = StreamResidency(bytes.size())},
        radray::RDGUploadSource::BorrowedBytes(bytes));
    const auto previous = reuse ? draws.Graph.ImportPersistentOwned(history->_image) : imports.GgxEnergy;
    const auto target = draws.Graph.ImportPersistentOwned(next._image);
    const auto* material = library.Builtin("luciora:urp_lighting");
    if (!material || !Integrate(library, *material, draws.Graph, buffer, previous, target, count, reuse ? elapsed : 1.f / 60)) return false;
    scene.ViewEffects |= WorldLightingBindings::InteractiveWater;
    scene.WaveField = target;
    draws.Graph.MarkOutput(target);
    if (history && history->_count == count) next._spare = std::move(history->_image);
    history = std::move(next);
    return true;
}
}  // namespace luciora
