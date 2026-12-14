#include <luciora/pipeline/world_renderer.h>

#include <algorithm>
#include <span>
#include <utility>
#include <Eigen/Core>
#include <radray/logger.h>
#include <luciora/pipeline/urp_motion.h>
#include <luciora/pipeline/urp_diagnostic.h>
#include <luciora/pipeline/urp_effects.h>
#include <luciora/pipeline/world_oit.h>
#include <luciora/scene/world_color.h>

namespace luciora {
namespace {
// A non-adjacent view model has a separate projection, but indexes the main
// view's light grid and world-relative shadow maps. Match their coordinate
// systems and simulation sample, independently of HUD flags and unused wakes.
bool SameLightingView(const lc_world_state& a, const lc_world_state& b) {
    if (a.wake_count != b.wake_count || a.wake_count > std::size(a.wakes)) return false;
    for (uint32_t i = 0; i < a.wake_count; ++i)
        if (!std::ranges::equal(a.wakes[i].position, b.wakes[i].position) || a.wakes[i].motion != b.wakes[i].motion) return false;
    return a.environment == b.environment && a.medium == b.medium && a.seconds == b.seconds && a.partial_tick == b.partial_tick &&
           a.rainfall == b.rainfall && a.thunder == b.thunder && a.sky_light == b.sky_light && a.block_light == b.block_light &&
           std::ranges::equal(a.camera_block, b.camera_block) && std::ranges::equal(a.camera_fraction, b.camera_fraction) &&
           std::ranges::equal(a.projection, b.projection) && std::ranges::equal(a.view_rotation, b.view_rotation) &&
           std::ranges::equal(a.sky_angles, b.sky_angles) && std::ranges::equal(a.flash, b.flash) &&
           std::ranges::equal(a.climate, b.climate) && std::ranges::equal(a.landscape, b.landscape);
}

bool ValidTarget(lc_renderer* owner, const lc_world_target& target, const lc_world_rect& area, bool depth) {
    const auto* texture = ResolveHandle(owner, target.texture);
    if (!texture || !(texture->Flags & LC_TEXTURE_ATTACHMENT) || target.mip >= texture->Desc.MipLevels ||
        target.layer >= texture->Desc.ArrayLayers || radray::gpu::IsDepthStencilFormat(texture->Desc.Format) != depth) return false;
    return uint64_t(area.x) + area.width <= std::max(1u, texture->Desc.Width >> target.mip) &&
           uint64_t(area.y) + area.height <= std::max(1u, texture->Desc.Height >> target.mip);
}
bool ValidResources(lc_renderer* owner, const lc_world_bindings& bindings) {
    for (const auto& b : std::span(bindings.entries, bindings.count)) {
        if (b.kind <= 4) {
            if (!ResolveHandle(owner, reinterpret_cast<lc_buffer*>(b.resource))) return false;
        } else if (b.kind == 5) {
            if (!ResolveHandle(owner, reinterpret_cast<lc_texture*>(b.resource))) return false;
        } else if ((b.kind != 6 && b.kind != 7) || b.resource)
            return false;
    }
    return true;
}
}  // namespace

CompiledWorldInput* CompiledWorldInput::Compile(const lc_world_frame_desc& frame, lc_renderer* owner, std::pmr::memory_resource& memory,
                                                std::span<TerrainView> views, const StaticGeometryRegistry& geometry, const TerrainResidency& terrain,
                                                size_t uploadBytes, std::pmr::vector<radray::gpu::DrawIndexedIndirectArguments>& arguments, bool canIndirect, uint32_t indirectLimit) {
    if (!ValidTarget(owner, frame.color, frame.area, false) || !ValidTarget(owner, frame.depth, frame.area, true) ||
        (frame.entity_outline.texture && !ValidTarget(owner, frame.entity_outline, frame.area, false))) return nullptr;
    const auto list = WorldDrawList::Create({frame.items, frame.item_count}, memory);
    if (!list) return nullptr;
    for (const auto& draw : std::span{frame.draws, frame.draw_count})
        if (!ResolveHandle(owner, draw.pipeline) || !ValidResources(owner, draw.bindings)) return nullptr;
    auto meshes = FrameArray<InstancedGeometryFeature>(memory, frame.instance_count);
    for (size_t i = 0; i < meshes.size(); ++i) {
        const auto& batch = frame.instances[i];
        const auto* pipeline = ResolveHandle(owner, batch.pipeline);
        if (!pipeline || !ValidResources(owner, batch.bindings) ||
            !meshes[i].DecodeRuns(memory, std::as_bytes(std::span{batch.runs, batch.run_count}), batch.instance_count,
                                  batch.instance_stride, batch.upload_offset, uploadBytes, pipeline->Impl->State.Vertices,
                                  geometry, terrain.QuadIndices(), arguments, canIndirect, indirectLimit)) return nullptr;
    }
    if (frame.terrain) {
        if (frame.terrain->view_index >= views.size() || !ResolveHandle(owner, frame.terrain->atlas.texture) ||
            !ResolveHandle(owner, frame.terrain->light.texture)) return nullptr;
        for (const auto& stage : frame.terrain->stages)
            if (stage.pipeline && (!ResolveHandle(owner, stage.pipeline) || !ValidResources(owner, stage.bindings))) return nullptr;
    }
    auto* input = FrameArray<CompiledWorldInput>(memory, 1).data();
    *input = {frame, *list, meshes, views, owner, &memory};
    return input;
}

void CompiledWorldInput::Measure(lc_frame_metrics& metrics) const {
    for (const auto& item : std::span(Frame.items, Frame.item_count)) {
        if (item.kind == LC_WORLD_INSTANCE_BATCH) {
            metrics.scene_calls += Geometry[item.index].DrawCount();
            metrics.bind_calls += Frame.instances[item.index].bindings.count;
        } else {
            ++metrics.scene_calls;
            metrics.bind_calls += Frame.draws[item.index].bindings.count + 1u;
        }
    }
    if (Frame.terrain) {
        const auto& view = Views[Frame.terrain->view_index];
        for (uint32_t stage = Solid; stage <= OitAccumulate; ++stage) {
            if ((Frame.terrain->stage_mask & (1u << stage)) == 0) continue;
            const auto& layer = view.Draws->Layers[std::min(stage, uint32_t(Translucent))];
            metrics.terrain_records += layer.RecordCount;
            if (view.UseIndirect) {
                for (const auto& batch : layer.Batches)
                    metrics.terrain_calls += (uint64_t(batch.ArgumentCount) + view.IndirectLimit - 1) / view.IndirectLimit;
            } else
                metrics.terrain_calls += layer.RecordCount;
        }
    }
}

std::optional<WorldRenderer::Resources> WorldRenderer::Resources::Create(radray::DeviceContext& device, SrpShaderLibrary& session, bool urp) {
    Resources result{session.CreateWorldLibrary(), {}};
    const auto* terrain = result.Library->Builtin("luciora:terrain");
    const auto* kernels = result.Library->Builtin("luciora:world_kernels");
    if (!terrain || !kernels) return {};
    for (auto mode : {"luciora:blit_depth_bounds", "luciora:oit_depth_bounds_cull", "luciora:oit_composite", "luciora:integrate_depth"}) {
        const auto* pass = kernels->Find(mode, 0);
        if (!pass || !pass->Shader || !result.Library->Layout(*pass, 0)) return {};
        if (std::string_view(mode) != "luciora:integrate_depth" && device.GetDevice().GetBackend() == radray::gpu::GpuBackend::Vulkan &&
            (!pass->PixelLocalShader || !result.Library->Layout(*pass, 0, true))) return {};
    }
    if (!MeshPassResources::Create(device.GetDevice(), *result.Library, *terrain, result.Mesh, urp)) return {};
    return result;
}

void WorldOutput::Invalidate(const lc_texture* destination) noexcept {
    if (destination == Mirror) *this = {};
}

WorldRenderer::WorldRenderer(Resources resources, const RendererConfig& config)
    : _resources(std::move(resources)), _config(config), _library(*_resources.Library) {
    Mesh().EnableShadows(_config.ShadowResolution != 0);
}

MeshPassResources& WorldRenderer::Mesh() const noexcept { return *_resources.Mesh; }
SrpShaderLibrary& WorldRenderer::Shaders() const noexcept { return _library; }
const RendererConfig& WorldRenderer::Config() const noexcept { return _config; }
void WorldRenderer::Configure(const RendererConfig& config) noexcept {
    _config = config;
    Mesh().EnableShadows(config.ShadowResolution != 0);
}

WorldDraws::WorldDraws(radray::RDGBuilder& graph, FrameTextureImports& imports, const CompiledWorldInput& input,
                       WorldGraphResources& resources, radray::Rect area, bool urp)
    : Input(input), Graph(graph), Imports(imports), Shared(resources), Area(area),
      Width(std::max(1u, input.Frame.color.texture->Desc.Width >> input.Frame.color.mip)),
      Height(std::max(1u, input.Frame.color.texture->Desc.Height >> input.Frame.color.mip)), Urp(urp), _outputWidth(Width), _outputHeight(Height), _draws(imports.Scratch()) {}

RasterPassPlan::LocalColor* WorldDraws::Local(radray::gpu::TextureFormat format, radray::gpu::TextureUses usage, bool memoryless) {
    auto* local = FrameArray<RasterPassPlan::LocalColor>(*Input.Memory, 1).data();
    local->Descriptor = {.Dim = radray::gpu::TextureDimension::Dim2D, .Width = Width, .Height = Height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = format, .Usage = usage, .Hints = memoryless ? radray::gpu::ResourceHint::Memoryless : radray::gpu::ResourceHint::None};
    local->Handle = Graph.CreateTexture(local->Descriptor);
    return local;
}
RasterPassPlan* WorldDraws::Begin(std::string_view name, RasterPassPlan::Target color, const RasterPassPlan::Target* depth) {
    return RasterPassPlan::Create(*Input.Memory, Input.Owner, Area, {&color, 1}, depth, true, name);
}
void WorldDraws::FinishStage(RasterPassPlan& pass) {
    pass.Finish(*Input.Memory, _draws);
    _draws.clear();
    _viewport = {};
}
void WorldDraws::Record(RasterPassPlan& pass) {
    FinishStage(pass);
    pass.Replay(Graph, Imports, Shared.Timestamps, Shared.Instances, Shared.Indirect);
}
bool WorldDraws::Has(uint32_t queue) const noexcept { return !Input.Draws.Queue(queue).empty(); }

// Round shared edges identically so adjacent scissors stay disjoint, even at fractional resolution.
lc_world_rect WorldDraws::ScaleRect(lc_world_rect rect, uint32_t outputWidth, uint32_t outputHeight, uint32_t width, uint32_t height) {
    const auto edge = [](int64_t x, uint32_t src, uint32_t dst) {
        return uint32_t((uint64_t(std::clamp<int64_t>(x, 0, src)) * dst + src / 2) / src);
    };
    const auto left = edge(rect.x, outputWidth, width);
    const auto top = edge(rect.y, outputHeight, height);
    const auto right = edge(int64_t(rect.x) + rect.width, outputWidth, width);
    const auto bottom = edge(int64_t(rect.y) + rect.height, outputHeight, height);
    return {int32_t(left), int32_t(top), right - left, bottom - top};
}

bool WorldDraws::MapScissor(lc_world_rect& scissor) const {
    if (Urp) {
        scissor = ScaleRect(scissor, _outputWidth, _outputHeight, Width, Height);
        const auto right = std::min(int64_t(scissor.x) + scissor.width, int64_t(Area.X) + Area.Width);
        const auto bottom = std::min(int64_t(scissor.y) + scissor.height, int64_t(Area.Y) + Area.Height);
        scissor.x = std::max(scissor.x, Area.X);
        scissor.y = std::max(scissor.y, Area.Y);
        if (right <= scissor.x || bottom <= scissor.y) return false;
        scissor.width = uint32_t(right - scissor.x);
        scissor.height = uint32_t(bottom - scissor.y);
    }
    return true;
}

bool WorldDraws::SetViewport(const lc_world_rect& next) {
    if (next.x < 0 || next.y < 0 || (!next.width != !next.height) ||
        (!next.width && (next.x || next.y))) return false;
    if (next.x == _viewport.x && next.y == _viewport.y && next.width == _viewport.width && next.height == _viewport.height) return true;
    auto* rect = FrameArray<radray::Rect>(*Input.Memory, 1).data();
    const auto viewport = Urp && next.width ? ScaleRect(next, _outputWidth, _outputHeight, Width, Height) : next;
    if (next.width && (!viewport.width || !viewport.height)) return false;
    *rect = {viewport.x, viewport.y, viewport.width, viewport.height};
    _draws.emplace_back(rect);
    _viewport = next;
    return true;
}

bool WorldDraws::Queue(RasterPassPlan& pass, uint32_t queue, uint32_t phaseOffset) {
    if (Urp && Shared.View && Shared.View->environment && (queue == Clouds || queue == OitClouds)) return true;
    for (const auto& item : Input.Draws.Queue(queue + phaseOffset)) {
        const bool instanced = item.kind == LC_WORLD_INSTANCE_BATCH;
        const auto& frame = Input.Frame;
        auto* handle = ResolveHandle(Input.Owner, instanced ? frame.instances[item.index].pipeline : frame.draws[item.index].pipeline);
        if (!handle) return false;
        auto* program = Urp ? handle->Impl->SelectUrpPass(queue == Weather || queue == OitWeather) : handle->Impl->SelectVanillaPass(item.origin);
        if (!program) continue;
        if (instanced) {
            auto batch = frame.instances[item.index];
            if (!MapScissor(batch.scissor)) continue;
            if (!SetViewport(item.viewport) || !pass.AddInstancedGeometry(*Input.Memory, _draws, batch, Input.Geometry[item.index], Input.Owner, program)) return false;
        } else {
            auto draw = frame.draws[item.index];
            if (!MapScissor(draw.scissor)) continue;
            if (!SetViewport(item.viewport) || !pass.AddDraw(*Input.Memory, _draws, draw, Input.Owner, program)) return false;
        }
    }
    return true;
}

bool WorldDraws::Terrain(RasterPassPlan& pass, TerrainPass stage, TerrainOutput output) {
    if (!Input.Frame.terrain || !(Input.Frame.terrain->stage_mask & (1u << stage))) return true;
    auto terrain = *Input.Frame.terrain;
    if (!MapScissor(terrain.scissors[stage])) return true;
    ImmediatePipeline* selected{};
    if (Urp && terrain.stages[stage].pipeline) {
        auto& pipeline = *terrain.stages[stage].pipeline->Impl;
        switch (output) {
            case TerrainOutput::Color: selected = pipeline.SelectUrpPass(); break;
            case TerrainOutput::Attributes:
                if (terrain.view_index >= Input.Views.size() || stage > Cutout) return false;
                selected = pipeline.SelectGeometryPass(Input.Views[terrain.view_index].Draws && Input.Views[terrain.view_index].Draws->Layers[stage].Intrinsic);
                if (!selected) return false;
                break;
            case TerrainOutput::Water: selected = pipeline.SelectWaterCoverage(); break;
        }
        if (!selected) return true;
    }
    if (!SetViewport(terrain.viewports[stage])) return false;
    return pass.AddTerrain(*Input.Memory, _draws, terrain, stage, Input.Views, Input.Owner, selected, TerrainArguments[std::min(uint32_t(stage), uint32_t(Translucent))]);
}

bool WorldRenderer::RecordGeometry(radray::RDGBuilder& graph, FrameTextureImports& imports, const CompiledWorldInput& input,
                                   WorldGraphResources& resources, RasterPassPlan::Target& color, RasterPassPlan::Target& depth, radray::Rect area, UrpEffects* effects) {
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    using Target = RasterPassPlan::Target;
    const auto& frame = input.Frame;
    WorldDraws draws(graph, imports, input, resources, area, color.Local != nullptr);
    const auto outputWidth = draws.Width, outputHeight = draws.Height;
    if (color.Local) {
        draws.Width = color.Local->Descriptor.Width;
        draws.Height = color.Local->Descriptor.Height;
    }
    auto* view = resources.View;
    if (!view && frame.terrain) {
        auto* fallback = FrameArray<lc_world_state>(*input.Memory, 1).data();
        *fallback = WorldViewGlobals::TerrainCamera(input.Views[frame.terrain->view_index].Frame.Parameters);
        if (draws.Urp) DecodeWorldRgb(fallback->fog_color);
        if (frame.terrain->stage_mask & (1u << OitBounds)) fallback->flags |= LC_WORLD_VIEW_OIT;
        view = fallback;
    }
    if (!view && draws.Urp) {
        auto& identity = FrameArray<lc_world_state>(*input.Memory, 1).front();
        Eigen::Map<Eigen::Matrix4f>(identity.projection).setIdentity();
        Eigen::Map<Eigen::Matrix4f>(identity.view_rotation).setIdentity();
        Eigen::Map<Eigen::Matrix4f>(identity.inverse_view_rotation).setIdentity();
        identity.fog_distances[0] = identity.fog_distances[2] = 1000;
        identity.fog_distances[1] = identity.fog_distances[3] = 2000;
        view = &identity;
    }
    const bool diagnostic = effects && _config.DebugView != UrpDebugView::Off;
    const bool temporal = effects && (frame.flags & LC_WORLD_MAIN) && effects->UseTemporal(draws, _config, outputWidth, outputHeight);
    // Raw buffer views bypass the temporal reconstruction. Sample their centres
    // consistently while retaining transforms and history for motion diagnostics.
    imports.SetWorldView(view, outputWidth, outputHeight, _frameIndex, _frameIndex ? _previous.data() : nullptr, temporal, effects ? _config.ShadowResolution : 0);
    imports.WaterMask = {};
    const bool handOnly = (frame.flags & (LC_WORLD_HAS_VIEW_MODEL | LC_WORLD_MAIN | LC_WORLD_SKY | LC_WORLD_CLEAR)) == LC_WORLD_HAS_VIEW_MODEL;
    const auto* lighting = resources.Lighting;
    const bool reuse = effects && handOnly && imports.GgxEnergy.IsValid() && lighting && lighting->Target == frame.color.texture && frame.view &&
                       SameLightingView(*lighting->Camera, *frame.view);
    if (effects) UrpMotion::Upload(draws);
    if (reuse) {
        imports.Scene = lighting->Bindings;
    } else if (effects) {
        if ((frame.flags & LC_WORLD_MAIN) && resources.View && view->environment && !(view->flags & LC_WORLD_VIEW_WIREFRAME)) imports.Scene.FogStrength = _config.LightShafts;
        if (!effects->PrepareWorld(draws, _config)) return false;
    }
    const auto drawHand = [&]() {
        if (diagnostic) return true;
        if (!(frame.flags & LC_WORLD_HAS_VIEW_MODEL)) return !draws.Has(ViewModel);
        auto& hand = FrameArray<lc_world_state>(*input.Memory, 1).front();
        hand = view ? *view : lc_world_state{};
        hand.flags |= LC_WORLD_VIEW_HAND;
        std::ranges::copy(frame.view_model_projection, hand.projection);
        // Positions are already in eye space for rasterization. Recover world-space
        // light vectors from the original view rotation under the HUD projection.
        if (!effects) {
            Eigen::Map<Eigen::Matrix4f>(hand.view_rotation).setIdentity();
            Eigen::Map<Eigen::Matrix4f>(hand.inverse_view_rotation).setIdentity();
        }
        imports.SetWorldView(&hand, outputWidth, outputHeight, reuse ? lighting->FrameIndex : _frameIndex, nullptr, false, effects ? _config.ShadowResolution : 0);
        auto handDepth = depth;
        handDepth.Clear = 1;
        handDepth.Value = {};
        auto* pass = draws.Begin(draws.Urp ? "Urp.ViewModel" : "Vanilla.ViewModel", color, &handDepth);
        if (!pass || !draws.Queue(*pass, ViewModel)) return false;
        draws.Record(*pass);
        if (effects && (frame.flags & LC_WORLD_MAIN))
            imports.SetWorldView(view, outputWidth, outputHeight, _frameIndex, nullptr, false, _config.ShadowResolution);
        return true;
    };
    const bool clear = frame.flags & LC_WORLD_CLEAR;
    const bool sky = frame.flags & LC_WORLD_SKY;
    const bool atmosphere = effects && view && view->environment && (clear || sky);
    if (clear || sky) {
        auto skyColor = color;
        auto skyDepth = depth;
        if (clear) {
            if (view) {
                const auto& rgb = view->clear_color;
                skyColor.Value = {{rgb[0], rgb[1], rgb[2], 0.f}};
            }
            skyColor.Clear = skyDepth.Clear = 1;
        }
        auto* pass = draws.Begin(draws.Urp ? "Urp.Sky" : "Vanilla.Sky", skyColor, &skyDepth);
        if (!pass || (sky && !atmosphere && !draws.Queue(*pass, Sky))) return false;
        draws.Record(*pass);
        if (atmosphere && !(frame.flags & LC_WORLD_MAIN) && !effects->Sky(draws, color, depth)) return false;
    }
    if (frame.flags & LC_WORLD_MAIN) {
        if (draws.Has(WaterMask) || (view && (view->flags & LC_WORLD_VIEW_WATER))) {
            auto* local = draws.Local(TextureFormat::R32_FLOAT, TextureUse::RenderTarget | TextureUse::Resource);
            auto* mask = draws.Begin(draws.Urp ? "Urp.WaterMask" : "Vanilla.WaterMask", {.Clear = 1, .Value = {{-1.f, 0, 0, 0}}, .Local = local});
            if (!mask || !draws.Queue(*mask, WaterMask)) return false;
            draws.Record(*mask);
            imports.WaterMask = local->Handle;
        }
        const bool wireframe = view && (view->flags & LC_WORLD_VIEW_WIREFRAME);
        const bool post = effects && view && view->environment && !wireframe && area.Width == draws.Width && area.Height == draws.Height;
        const bool motion = temporal || (post && resources.View && UrpDiagnostic::Motion(_config.DebugView));
        const bool wind = motion && (imports.Scene.ViewEffects & WorldLightingBindings::WindMotion);
        const bool geometry = post && (diagnostic || wind || _config.AmbientOcclusion > 0 || _config.IndirectLight > 0 || _config.ContactShadows || _config.SurfaceReflections || frame.light_count) && UrpVisibility::Supports(frame.terrain);
        UrpVisibility visibility{};
        if (geometry) {
            const auto surface = UrpVisibility::RecordTerrain(_library, draws, color, depth, _config.TerrainOcclusion);
            if (!surface) return false;
            visibility = *surface;
        }
        if (effects && !effects->Media(draws, depth, visibility)) return false;
        if (!geometry || draws.Has(Opaque)) {
            auto* opaque = draws.Begin(draws.Urp ? "Urp.Opaque" : "Vanilla.Opaque", color, &depth);
            if (!opaque || (!geometry && (!draws.Terrain(*opaque, Solid) || !draws.Terrain(*opaque, Cutout))) || !draws.Queue(*opaque, Opaque)) return false;
            draws.Record(*opaque);
        }
        // Resolve the visible sky and the final band of the view-distance fade against the same cloud field.
        if (!post && atmosphere && !effects->Sky(draws, color, depth)) return false;
        if (post && !effects->Light(draws, color, depth, _config, visibility, atmosphere)) return false;
        auto& velocity = visibility.Motion;
        if (motion) {
            velocity = UrpMotion::Record(_library, draws, color, depth, visibility.Distance, effects->MotionFrame());
            if (!velocity.IsValid()) return false;
        }
        if (post && !effects->Motes(draws, color, depth, velocity)) return false;
        if (!motion && effects && !effects->Snapshot(draws, color, depth, post && ((imports.Scene.ViewEffects & WorldLightingBindings::ScreenOptics) || draws.Has(WorldBorder)))) {
            return false;
        }
        const bool oit = !wireframe && (_config.Translucency == TranslucencyMode::TiledOit ||
                                        (_config.Translucency == TranslucencyMode::Auto && view && (view->flags & LC_WORLD_VIEW_OIT)));
        if (post && _config.DebugView == UrpDebugView::WaterMask && !UrpDiagnostic::Water(draws, depth, visibility)) return false;
        if (oit) {
            auto format = [](const Target& target) { return target.Local ? target.Local->Descriptor.Format : target.View.texture->Desc.Format; };
            auto& layout = _oit[{format(color), format(depth)}];
            if (!layout) layout = WorldOit::CreateLayout(imports.Slot().GetDevice(), format(color), format(depth));
            if (!layout || !WorldOit::Record(draws, _library, layout, color, depth)) return false;
        } else {
            auto* pass = draws.Begin(draws.Urp ? "Urp.Translucent" : "Vanilla.Translucent", color, &depth);
            if (!pass || !draws.Queue(*pass, TranslucentBeforeTerrain) || !draws.Terrain(*pass, Translucent) ||
                !draws.Queue(*pass, TranslucentAfterTerrain) || !draws.Queue(*pass, Clouds) || !draws.Queue(*pass, Weather) || !draws.Queue(*pass, WorldBorder)) return false;
            draws.Record(*pass);
        }
        if (post && !effects->Lens(draws, color, depth, _config)) return false;
        const auto composite = color.Local ? color.Local->Handle : radray::RDGTextureHandle{};
        const auto rasterDepth = depth.Local ? depth.Local->Handle : radray::RDGTextureHandle{};
        if (temporal && !effects->ResolveTemporal(draws, color, depth, velocity, _config.Sharpness)) return false;
        if (effects && !effects->Meter(draws, color, post && _config.AutoExposure)) return false;
        if (effects && frame.view) {
            auto& saved = FrameArray<WorldGraphResources::LightingSnapshot>(*input.Memory, 1).front();
            saved = {frame.color.texture, frame.view, imports.Scene, _frameIndex};
            resources.Lighting = &saved;
        }
        // Exclude the independently projected hand from history and exposure, but
        // let its radiance participate in the same lens scatter as the scene.
        if (effects && !drawHand()) return false;
        if (post && diagnostic) {
            if (!UrpDiagnostic::Record(_library, draws, color, composite, rasterDepth, visibility, _config.DebugView)) return false;
        } else if (post && !effects->Bloom(draws, color, _config.Bloom)) {
            return false;
        }
        if (frame.entity_outline.texture) {
            WorldDraws outline(graph, imports, input, resources, {frame.area.x, frame.area.y, frame.area.width, frame.area.height}, draws.Urp);
            auto* pass = outline.Begin("World.Outline", {frame.entity_outline, 1});
            if (!pass || !outline.Queue(*pass, Outline)) return false;
            outline.Record(*pass);
        }
        if (draws.Has(SeeThrough)) {
            auto* pass = draws.Begin("World.SeeThrough", color);
            if (!pass || !draws.Queue(*pass, SeeThrough)) return false;
            draws.Record(*pass);
        }
        if (draws.Has(AlwaysOnTop)) {
            auto* gizmo = draws.Local(TextureFormat::D32_FLOAT, TextureUse::DepthStencilWrite | TextureUse::DepthStencilRead | TextureUse::Resource);
            const Target independent{.Clear = 1, .Local = gizmo};
            auto* pass = draws.Begin("World.Gizmos", color, &independent);
            if (!pass || !draws.Queue(*pass, AlwaysOnTop)) return false;
            draws.Record(*pass);
            if (view && (view->flags & LC_WORLD_VIEW_GIZMO_DEPTH)) {
                const auto* material = _library.Builtin("luciora:world_kernels");
                const auto* kernel = material ? material->Find("luciora:integrate_depth", 0) : nullptr;
                if (!kernel) return false;
                const KernelPass::Binding source{.Name = "GizmoDepth", .Texture = gizmo->Handle, .View = {.Dim = radray::gpu::TextureDimension::Dim2D, .Range = {0, 1, 0, 1, radray::gpu::TextureAspect::Depth}}};
                auto integrate = KernelPass::Create(_library, *kernel, 0, {&source, 1});
                KernelPass::Target destination{.Texture = depth.Local ? depth.Local->Handle : imports.Import(depth.View.texture),
                                               .Slice = {depth.View.mip, depth.View.layer, 1}};
                if (!integrate || !std::move(*integrate).AddFullscreenRaster(graph, "World.IntegrateDepth", draws.Area, {}, &destination)) return false;
                if (!depth.Local) graph.MarkOutput(destination.Texture);
            }
        }
        if (view) {
            Eigen::Map<Eigen::Matrix4f> previous(_previous.data());
            previous = Eigen::Map<const Eigen::Matrix4f>(view->projection) * Eigen::Map<const Eigen::Matrix4f>(view->view_rotation);
            ++_frameIndex;
        }
    }
    if ((!effects || !(frame.flags & LC_WORLD_MAIN)) && !drawHand()) return false;
    imports.WaterMask = {};
    imports.Parts = {};
    imports.Scene = {};
    imports.SetWorldView(nullptr);
    return true;
}
}  // namespace luciora
