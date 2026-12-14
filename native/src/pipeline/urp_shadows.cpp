#include <luciora/pipeline/urp_shadows.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <span>
#include <utility>
#include <luciora/graph/urp_lighting.h>

namespace luciora {
namespace {
bool RecordActorCasters(WorldDraws& draws, radray::RDGTextureHandle atlas, uint32_t size, bool point) {
    const auto& input = draws.Input;
    auto& memory = *input.Memory;
    const auto columns = point ? 6u : 2u;
    const auto count = point ? draws.Imports.Scene.PointCount * columns : uint32_t(UrpLighting::kRadii.size());
    auto tiles = FrameArray<RasterPassPlan::AtlasTile>(memory, count);
    uint32_t active = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (point) {
            const auto light = uint32_t(draws.Imports.Scene.PointEmitters[i / columns][3]) - 1;
            // A mobile emitter can be inside its own mesh. Its map contains terrain only.
            if (input.Frame.lights[light].flags & LC_LIGHT_DYNAMIC) continue;
        }
        tiles[active++] = {{int32_t(i % columns * size), int32_t(i / columns * size), size, size}, {i, uint32_t(point), 0, 0}};
    }
    if (!active) return true;
    auto& local = FrameArray<RasterPassPlan::LocalColor>(memory, 1).front();
    local.Descriptor = *draws.Graph.GetTextureDescriptor(atlas);
    local.Handle = atlas;
    const RasterPassPlan::Target depth{.Local = &local};
    const radray::Rect area{0, 0, local.Descriptor.Width, local.Descriptor.Height};
    auto* pass = RasterPassPlan::Create(memory, input.Owner, area, {}, &depth, true, point ? "Urp.ActorPointShadows" : "Urp.ActorShadows");
    if (!pass) return false;
    std::pmr::vector<RasterOp> commands{draws.Imports.Scratch()};
    for (const auto& item : input.Draws.Queue(Opaque)) {
        // Only world-space materials with a caster pass participate. Skip sub-views and overlays.
        if (item.viewport.width || item.viewport.height) continue;
        const bool instanced = item.kind == LC_WORLD_INSTANCE_BATCH;
        const auto& frame = input.Frame;
        auto* handle = ResolveHandle(input.Owner, instanced ? frame.instances[item.index].pipeline : frame.draws[item.index].pipeline);
        if (!handle) return false;
        auto* caster = handle->Impl->SelectShadowCaster();
        if (!caster) continue;
        if (!caster->ResolveProgram() || caster->Program->PushBytes != sizeof(tiles.front().Constants)) return false;
        if (instanced) {
            auto batch = frame.instances[item.index];
            batch.scissor = {0, 0, size, size};
            if (!pass->AddInstancedGeometry(memory, commands, batch, input.Geometry[item.index], input.Owner, caster)) return false;
        } else {
            auto draw = frame.draws[item.index];
            draw.scissor = {0, 0, size, size};
            if (!pass->AddDraw(memory, commands, draw, input.Owner, caster)) return false;
        }
    }
    if (commands.empty()) return true;
    pass->Finish(memory, commands);
    pass->Replay(draws.Graph, draws.Imports, draws.Shared.Timestamps, draws.Shared.Instances, draws.Shared.Indirect, tiles.first(active));
    return true;
}

struct CasterInstance {
    int32_t Origin[3];
    uint32_t Flags, Faces, Baked;
};
static_assert(sizeof(CasterInstance) == 24);

// Four depth cascades, four transmission cascades and four cube maps.
constexpr auto kCascadeCount = uint32_t(UrpLighting::kRadii.size());
constexpr auto kPointBase = 2 * kCascadeCount;
static_assert(kPointBase + 4 * 6 == 32);
UrpShadowBins ShadowCoverage(WorldDraws& draws, bool colored) {
    const auto& frame = draws.Input.Frame;
    const auto* view = draws.Shared.View;
    const auto& scene = draws.Imports.Scene;
    const auto& rig = draws.Imports.Lighting;
    if (!draws.Imports.ShadowResolution || !view || !frame.terrain || !(frame.flags & LC_WORLD_MAIN)) return {};
    const bool directional = (view->environment == LC_WORLD_ENV_SURFACE && rig.Direction[1] > .015f) || view->environment == LC_WORLD_ENV_END;
    if (!directional && !scene.PointCount) return {};
    const auto& source = draws.Input.Views[frame.terrain->view_index].Frame;
    if (!source.ShadowIndices || source.Casters.empty()) return {};
    const auto receivers = directional ? UrpShadowReceivers::Create(*view, rig, draws.Width, draws.Height, draws.Imports.ShadowResolution) : std::nullopt;
    auto keys = FrameArray<UrpShadowBins::Key>(*draws.Input.Memory, source.Casters.size());
    for (size_t i = 0; i < source.Casters.size(); ++i) {
        const auto& mesh = source.Casters[i];
        auto center = mesh.Center;
        for (uint32_t j = 0; j < 3; ++j)
            center[j] += float(int64_t(mesh.Instance.origin[j]) - view->camera_block[j]) - view->camera_fraction[j];
        uint32_t mask = directional ? rig.CascadeMask(center, mesh.Extent) : 0u;
        if (mask && receivers) mask = receivers->Filter(mask, center, mesh.Extent);
        const auto filters = colored && mesh.Filters ? mask << kCascadeCount : 0u;
        if ((mesh.Translucent || colored) && !mesh.Blockers) mask = 0;
        mask |= filters;
        if (!mesh.Translucent || mesh.Blockers) {
            for (uint32_t slot = 0; slot < scene.PointCount; ++slot) {
                const auto light = uint32_t(scene.PointEmitters[slot][3]) - 1;
                const auto faces = UrpLighting::PointFaceMask(center, mesh.Extent, frame.lights[light]);
                mask |= faces << (kPointBase + slot * 6);
            }
        }
        keys[i] = {mask, uint16_t(mesh.Page)};
    }
    return UrpShadowBins::Partition(keys, *draws.Input.Memory);
}
}  // namespace

UrpShadowBins UrpShadowBins::Partition(std::span<const Key> keys, std::pmr::memory_resource& memory) {
    UrpShadowBins result;
    size_t stride = 0;
    uint32_t active = 0;
    for (const auto& key : keys) {
        if (!key.Mask) continue;
        active |= key.Mask;
        stride = std::max(stride, size_t(key.Page) + 1);
    }
    if (!active) return result;
    // Count only set bits. Neither the GPU handles in the caster records
    // nor the geometries shared by multiple tiles need to move.
    const size_t tileCount = size_t(std::bit_width(active));
    auto offsets = FrameArray<size_t>(memory, stride * tileCount);
    for (const auto& key : keys) {
        for (auto bits = key.Mask; bits; bits &= bits - 1)
            ++offsets[size_t(std::countr_zero(bits)) * stride + key.Page];
    }
    size_t total = 0;
    radray::array<size_t, 33> starts{};
    for (size_t tile = 0; tile < tileCount; ++tile) {
        for (auto& offset : offsets.subspan(tile * stride, stride)) {
            const auto count = offset;
            offset = total;
            total += count;
        }
        starts[tile + 1] = total;
    }
    auto indices = FrameArray<size_t>(memory, total);
    for (size_t i = 0; i < keys.size(); ++i) {
        for (auto bits = keys[i].Mask; bits; bits &= bits - 1) {
            auto& offset = offsets[size_t(std::countr_zero(bits)) * stride + keys[i].Page];
            indices[offset++] = i;
        }
    }
    for (size_t tile = 0; tile < tileCount; ++tile)
        result.Tiles[tile].Indices = indices.subspan(starts[tile], starts[tile + 1] - starts[tile]);
    return result;
}

UrpShadows::UrpShadows(SrpShaderLibrary& library, const SrpMaterialPass& caster, const SrpMaterialPass& transmission)
    : _library(library), _caster(caster), _transmission(transmission) {}

std::optional<UrpShadows> UrpShadows::Create(SrpShaderLibrary& library, const SrpMaterialPass& caster, const SrpMaterialPass& transmission) {
    if (!caster.FindVariant("STORAGE=PACKED") || !caster.FindVariant("STORAGE=VERTICES") || !transmission.FindVariant("Default")) return {};
    return UrpShadows(library, caster, transmission);
}

const UrpShadows::Program* UrpShadows::Resolve(uint32_t index) const {
    if (_programs[index]) return &*_programs[index];
    const bool transmission = index == 3, packed = index >= 2, compact = index == 1;
    const auto& caster = transmission ? _transmission : _caster;
    Program program{};
    const auto& asset = *caster.Shader.Get();
    const auto atlas = asset.FindBinding("Atlas");
    const auto sampler = asset.FindBinding("AtlasSampler");
    const auto vertices = asset.FindBinding("Vertices");
    if (!atlas || !sampler || !vertices) return {};
    const auto variant = caster.FindVariant(transmission ? "Default" : packed ? "STORAGE=PACKED"
                                                                              : "STORAGE=VERTICES");
    if (!variant) return {};
    radray::GraphicsPsoKey key{};
    key.Primitive = radray::gpu::PrimitiveState::Default();
    if (transmission) {
        key.ColorTargets.resize(2, radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::RGBA16_FLOAT));
    } else {
        key.DepthStencil = radray::gpu::DepthStencilState::Default();
        key.DepthStencil->Format = radray::gpu::TextureFormat::D32_FLOAT;
    }
    if (!caster.State.Apply(key.Primitive, key.DepthStencil, key.ColorTargets)) return {};
    key.Shader = caster.Shader.GetHandle();
    key.Variant = *variant;
    key.ExplicitLayout = _library.Layout(caster, *variant).Release();
    if (!key.ExplicitLayout) return {};
    using radray::gpu::VertexFormat;
    using radray::gpu::VertexStepMode;
    if (packed) {
        key.VertexLayouts = {{0, sizeof(CasterInstance), VertexStepMode::Instance}};
        key.VertexAttributes = {{0, 0, "TEXCOORD", 2, VertexFormat::SINT32X3},
                                {0, 12, "TEXCOORD", 3, VertexFormat::UINT32},
                                {0, 16, "TEXCOORD", 4, VertexFormat::UINT32X2}};
    } else {
        key.VertexLayouts = {{0, compact ? 24u : 28u, VertexStepMode::Vertex}, {1, sizeof(CasterInstance), VertexStepMode::Instance}};
        key.VertexAttributes = {{0, 0, "POSITION", 0, compact ? VertexFormat::FLOAT16X4 : VertexFormat::FLOAT32X3},
                                {0, compact ? 12u : 16u, "TEXCOORD", 0, VertexFormat::FLOAT32X2},
                                {1, 0, "TEXCOORD", 2, VertexFormat::SINT32X3},
                                {1, 12, "TEXCOORD", 3, VertexFormat::UINT32}};
    }
    program.Pipeline = _library.Graphics(key).Get();
    program.Globals = key.ExplicitLayout->GetGroupLayout(0).Release();
    program.Material = key.ExplicitLayout->GetGroupLayout(2).Release();
    if (!program.Pipeline || !program.Globals || !program.Material) return {};
    const auto iface = asset.GetVariantInterface(*variant);
    if (!iface) return {};
    program.View = WorldViewGlobals::Reflect(asset, *iface);
    if (!program.View.PerView) return {};
    program.Texture = atlas->Reference.BindingId;
    program.Sampler = sampler->Reference.BindingId;
    program.Vertices = vertices->Reference.BindingId;
    return &_programs[index].emplace(std::move(program));
}

struct UrpShadows::Pass {
    struct Page {
        const Program* Shader;
        TerrainDrawBatch Batch;
        uint32_t Cascade;
        radray::RDGBufferHandle Geometry;
        radray::array<radray::gpu::ShaderParameterSet*, 3> Sets{};
    };
    radray::vector<Page> Pages;
    radray::vector<CasterInstance> Sections;
    radray::vector<radray::gpu::DrawIndexedIndirectArguments> Arguments;
    WorldViewInputs Globals;
    radray::RDGBufferHandle Instances, Indirect, Indices;
    radray::RDGTextureHandle Atlas;
    lc_world_terrain_sampler Material{};
    TerrainSubmitParams Submit{};
    uint32_t Resolution{}, Columns{2};
    bool Transmission{};

    static bool Prepare(Pass& pass, radray::RDGPrepareContext& ctx) noexcept {
        auto& slot = ctx.GetSlot();
        const auto& material = pass.Material;
        auto* atlas = GetSamplingView(ctx, *material.texture, pass.Atlas, material.sampling, false, pass.Transmission);
        auto* sampler = GetTextureSampler(slot.GetDevice(), material.sampler_flags, material.sampling);
        if (!atlas || !sampler) return false;
        pass.Submit.InstanceSlice = ctx.ResolveBuffer(pass.Instances);
        if (pass.Submit.UseIndirect) pass.Submit.IndirectSlice = ctx.ResolveBuffer(pass.Indirect);
        for (auto& page : pass.Pages) {
            const auto& shader = *page.Shader;
            FrameParameterBindings globals(slot);
            if (!shader.View.Bind(globals, ctx, pass.Globals)) return false;
            auto& group = globals.Group(0);
            EnsureOrderedBindings(group);
            page.Sets[0] = slot.AcquireParameterSet(shader.Globals, group).Get();
            radray::InlineVector<radray::TransientParameterBinding, 3> bindings;
            bindings.push_back({shader.Texture, 0, atlas});
            bindings.push_back({shader.Sampler, 0, sampler});
            if (page.Batch.VertexStride == 16) {
                auto slice = ctx.ResolveBuffer(page.Geometry);
                bindings.push_back({shader.Vertices, 0, radray::gpu::ShaderTexelBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, radray::gpu::TextureFormat::RGBA32_UINT}});
            }
            EnsureOrderedBindings({bindings.data(), bindings.size()});
            page.Sets[2] = slot.AcquireParameterSet(shader.Material, {bindings.data(), bindings.size()}).Get();
            if (!page.Sets[0] || !page.Sets[2]) return false;
        }
        return true;
    }

    static bool Draw(const Pass& pass, radray::RDGRasterPassContext& ctx) noexcept {
        auto& encoder = ctx.GetEncoder();
        uint32_t cascade = UINT32_MAX;
        for (const auto& page : pass.Pages) {
            if (cascade != page.Cascade) {
                cascade = page.Cascade;
                const auto size = pass.Resolution;
                const auto x = (cascade % pass.Columns) * size, y = (cascade / pass.Columns) * size;
                encoder.SetViewport({float(x), float(y), float(size), float(size), 0.f, 1.f});
                encoder.SetScissor({int32_t(x), int32_t(y), size, size});
            }
            auto params = pass.Submit;
            params.RegularPipeline = params.CompactPipeline = page.Shader->Pipeline;
            params.ParameterSets = page.Sets;
            if (!SubmitTerrainDrawBatches(encoder, {&page.Batch, 1}, pass.Arguments, params)) return false;
        }
        return true;
    }
};

void UrpShadows::SelectLocal(WorldDraws& draws, uint32_t limit) {
    const auto& frame = draws.Input.Frame;
    auto& imports = draws.Imports;
    if (!imports.ShadowResolution || !limit || !frame.terrain || !(frame.flags & LC_WORLD_MAIN) || !draws.Shared.View) return;
    radray::array<float, 4> scores{};
    limit = std::min(limit, uint32_t(scores.size()));
    for (uint32_t i = 0; i < frame.light_count; ++i) {
        const auto& source = frame.lights[i];
        // Point maps need a free emission origin. Solid blocks use the propagated field and contact rays.
        if (!(source.flags & (LC_LIGHT_DYNAMIC | LC_LIGHT_FLAME)) || (source.flags & (LC_LIGHT_HELD | LC_LIGHT_BEAM))) continue;
        const auto& p = source.position;
        const float distance2 = p[0] * p[0] + p[1] * p[1] + p[2] * p[2];
        if (distance2 > 32.f * 32.f && !(source.flags & LC_LIGHT_LIGHTNING)) continue;
        const float score = source.intensity / (distance2 + 1.f);
        if (score <= scores[limit - 1]) continue;
        auto slot = limit - 1;
        while (slot && score > scores[slot - 1]) {
            scores[slot] = scores[slot - 1];
            imports.Scene.PointEmitters[slot] = imports.Scene.PointEmitters[slot - 1];
            --slot;
        }
        scores[slot] = score;
        imports.Scene.PointEmitters[slot] = {p[0], p[1], p[2], float(i + 1)};
        imports.Scene.PointCount = std::min(limit, imports.Scene.PointCount + 1);
    }
}

bool UrpShadows::Record(WorldDraws& draws, bool colored) const {
    auto& scene = draws.Imports.Scene;
    const auto bins = ShadowCoverage(draws, colored);
    const std::span tiles{bins.Tiles};
    auto sun = Gather(draws, Projection::Sun, tiles.first(kCascadeCount));
    auto tint = Gather(draws, Projection::Transmission, tiles.subspan(kCascadeCount, kCascadeCount));
    auto point = Gather(draws, Projection::Point, tiles.subspan(kPointBase, scene.PointCount * 6));
    if (!sun || !tint || !point) return false;
    // Unused texture descriptors share the core material integral. Their shader
    // branches are gated before a sample, so they require no image or clear pass.
    scene.ShadowMap = scene.PointShadows = scene.Transmission = scene.TransmissionMoment = draws.Imports.GgxEnergy;
    if (!sun->Pages.empty()) scene.ViewEffects |= WorldLightingBindings::DirectionalShadows;
    if (!tint->Pages.empty()) scene.ViewEffects |= WorldLightingBindings::ColoredShadows;
    if (point->Pages.empty()) {
        scene.PointCount = 0;
        scene.PointEmitters = {};
    }
    return RecordAtlas(draws, Projection::Sun, std::move(*sun)) &&
           RecordAtlas(draws, Projection::Transmission, std::move(*tint)) &&
           RecordAtlas(draws, Projection::Point, std::move(*point));
}

std::optional<UrpShadows::Pass> UrpShadows::Gather(WorldDraws& draws, Projection projection, std::span<const UrpShadowBins::Tile> tiles) const {
    const bool transmission = projection == Projection::Transmission;
    const bool local = projection == Projection::Point;
    auto& graph = draws.Graph;
    const auto* terrain = draws.Input.Frame.terrain;
    Pass data;
    data.Transmission = transmission;
    data.Resolution = draws.Imports.ShadowResolution / (local ? 8u : transmission ? 2u
                                                                                  : 1u);
    data.Columns = local ? 6u : 2u;
    size_t size = 0;
    for (const auto& tile : tiles) size += tile.Indices.size();
    if (data.Resolution && size) {
        data.Arguments.reserve(size);
        data.Sections.reserve(size);
        const auto& source = draws.Input.Views[terrain->view_index];
        const auto& frame = source.Frame;
        const auto& indices = frame.ShadowIndices;
        for (uint32_t cascade = 0; cascade < tiles.size(); ++cascade) {
            // A point face has its own tile index in bits 4 and up. Bit 0
            // distinguishes static block emitters from moving sources.
            uint32_t tile = cascade;
            if (local) {
                const auto index = uint32_t(draws.Imports.Scene.PointEmitters[cascade / 6][3]) - 1;
                const auto flags = draws.Input.Frame.lights[index].flags;
                tile = (cascade << 4) | 8u | uint32_t(!(flags & LC_LIGHT_DYNAMIC));
            }
            for (const auto i : tiles[cascade].Indices) {
                const auto& mesh = frame.Casters[i];
                const auto& base = mesh.Instance.origin;
                const uint32_t count = mesh.VertexCount / 4 * 6;
                if (count > indices.IndexCount) return {};
                const bool packed = mesh.Stride == 16;
                if (data.Pages.empty() || data.Pages.back().Cascade != cascade || data.Pages.back().Batch.VertexBuffer != mesh.Vertices) {
                    const auto* shader = Resolve(transmission ? 3u : packed          ? 2u
                                                                 : mesh.Stride == 24 ? 1u
                                                                                     : 0u);
                    if (!shader) return {};
                    data.Pages.push_back({shader, {mesh.Vertices, indices.Buffer, mesh.Stride, indices.IndexStride, uint32_t(data.Arguments.size()), 0, true}, cascade, graph.ImportPersistentOwned(mesh.Vertices)});
                }
                auto& batch = data.Pages.back().Batch;
                data.Arguments.push_back({count, 1, indices.FirstIndex, packed ? 0 : int32_t(mesh.FirstVertex), uint32_t(data.Sections.size())});
                // Bits 4..8 name the point face. Bit 9 distinguishes
                // light-blocking glass inside a mixed translucent mesh.
                const uint32_t flags = tile | (mesh.Cutout ? 4u : 0u) | (mesh.Translucent ? 512u : 0u);
                data.Sections.push_back({{base[0], base[1], base[2]}, flags, mesh.FirstVertex, mesh.FirstVertex + mesh.VertexCount / 2});
                ++batch.ArgumentCount;
            }
        }
        if (!data.Pages.empty()) {
            data.Material = terrain->atlas;
            data.Atlas = draws.Imports.ImportSample(*data.Material.texture);
            data.Indices = graph.ImportPersistentOwned(indices.Buffer);
            data.Submit.UseIndirect = source.UseIndirect;
            data.Submit.SupportsIndirectFirstInstance = source.Capabilities && source.Capabilities->Features.IndirectFirstInstance;
            data.Submit.MaxDrawIndirectCount = source.IndirectLimit;
            auto upload = [&](const auto& values, radray::gpu::BufferUse use) {
                const auto bytes = std::as_bytes(std::span{values});
                return graph.CreateDynamicBuffer({.MaxSize = bytes.size(), .Usage = use, .Residency = StreamResidency(bytes.size())}, radray::RDGUploadSource::BorrowedBytes(bytes));
            };
            data.Instances = upload(data.Sections, radray::gpu::BufferUse::Vertex);
            if (source.UseIndirect) data.Indirect = upload(data.Arguments, radray::gpu::BufferUse::Indirect);
        }
    }
    return data;
}

bool UrpShadows::RecordAtlas(WorldDraws& draws, Projection projection, Pass&& data) {
    if (data.Pages.empty()) return true;
    const bool transmission = projection == Projection::Transmission;
    const bool local = projection == Projection::Point;
    auto& graph = draws.Graph;
    data.Globals = data.Pages.front().Shader->View.Import(draws.Imports, draws.Width, draws.Height);
    const auto slots = local ? draws.Imports.Scene.PointCount * 6 : uint32_t(UrpLighting::kRadii.size());
    const auto size = data.Resolution;
    const auto width = data.Columns * size, height = slots / data.Columns * size;
    using radray::gpu::TextureUse;
    const radray::gpu::TextureDescriptor desc{.Dim = radray::gpu::TextureDimension::Dim2D, .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = transmission ? radray::gpu::TextureFormat::RGBA16_FLOAT : radray::gpu::TextureFormat::D32_FLOAT, .Usage = (transmission ? TextureUse::RenderTarget : TextureUse::DepthStencilWrite) | TextureUse::Resource};
    const auto shadow = graph.CreateTexture(desc);
    const auto moment = transmission ? graph.CreateTexture(desc) : radray::RDGTextureHandle{};
    auto pass = graph.AddRasterPass(local ? "Urp.PointShadows" : transmission ? "Urp.Transmission"
                                                                              : "Urp.ShadowAtlas",
                                    std::move(data), [](auto& builder, Pass& source) {
        using radray::gpu::BufferSyncState;
        source.Globals.Declare(builder);
        builder.ReadTexture(source.Atlas)
               .ReadBuffer(source.Instances, BufferSyncState::Vertex()).ReadBuffer(source.Indices, BufferSyncState::Index());
        if (source.Submit.UseIndirect) builder.ReadBuffer(source.Indirect, BufferSyncState::Indirect());
        for (const auto& page : source.Pages) {
            if (page.Batch.VertexStride == 16)
                builder.ReadBuffer(page.Geometry, BufferSyncState::ShaderRead());
            else
                builder.ReadBuffer(page.Geometry, BufferSyncState::Vertex());
        } }, Pass::Draw, Pass::Prepare);
    using radray::gpu::LoadAction;
    using radray::gpu::StoreAction;
    pass.SetRenderArea({0, 0, width, height});
    if (transmission) {
        // Each target adds spectral extinction in RGB and uses MAX on the
        // signed light-space support in A. The entire interval is [-256, 256].
        constexpr radray::gpu::ColorClearValue kEmpty{{0.f, 0.f, 0.f, -256.f}};
        pass.WriteColor(0, shadow, LoadAction::Clear, StoreAction::Store, kEmpty, radray::RDGAttachmentSlice{0, 0, 1});
        pass.WriteColor(1, moment, LoadAction::Clear, StoreAction::Store, kEmpty, radray::RDGAttachmentSlice{0, 0, 1});
        draws.Imports.Scene.Transmission = shadow;
        draws.Imports.Scene.TransmissionMoment = moment;
        return true;
    }
    pass.SetDepthStencil(shadow, radray::gpu::TextureSyncState::DepthStencilWrite(), LoadAction::Clear, StoreAction::Store,
                         LoadAction::DontCare, StoreAction::Discard, {0.f, 0}, radray::RDGAttachmentSlice{0, 0, 1});
    if (local)
        draws.Imports.Scene.PointShadows = shadow;
    else
        draws.Imports.Scene.ShadowMap = shadow;
    return !draws.Has(Opaque) || RecordActorCasters(draws, shadow, size, local);
}
}  // namespace luciora
