#include <raynium/pipeline/scriptable_renderer.h>

#include <algorithm>

#include <raynium/pipeline/test_urp_renderer.h>
#include <raynium/pipeline/vanilla_renderer.h>

namespace raynium {
namespace {
const ScriptableRenderer& Vanilla() noexcept {
    static const VanillaRenderer kInstance{};
    return kInstance;
}

const ScriptableRenderer& TestUrp() noexcept {
    static const TestUrpRenderer kInstance{};
    return kInstance;
}
}  // namespace

WorldRendererRegistry::WorldRendererRegistry() : _active(&Vanilla()) {}

bool WorldRendererRegistry::SetActive(std::string_view id) {
    if (id == "raynium:vanilla")
        _active = &Vanilla();
    else if (id == "raynium:test_urp")
        _active = &TestUrp();
    else
        return false;
    return true;
}

const ScriptableRenderer& WorldRendererRegistry::Active() const noexcept { return *_active; }
bool WorldRendererRegistry::UsesUrp() const noexcept { return _active == &TestUrp(); }

using Target = WorldPassBuilder::Target;

WorldPassBuilder::WorldPassBuilder(const rn_world_frame_desc& frame, const WorldDrawContext& context, const WorldDrawList& list)
    : Targets(frame, context.Owner),
      _frame(frame),
      _context(context),
      _area{frame.area.x, frame.area.y, frame.area.width, frame.area.height},
      _list(list),
      _passes(&context.Scratch),
      _draws(&context.Scratch) {}

RasterPassPlan* WorldPassBuilder::Begin(std::string_view name, std::span<const Target> colors, const Target* depth) {
    _draws.clear();
    if (colors.size() > _context.MaxColors) return nullptr;
    return RasterPassPlan::Create(_context.Memory, _context.Owner, _area, colors, depth, true, name);
}

RasterPassPlan* WorldPassBuilder::Begin(std::string_view name, Target color, const Target* depth) {
    return Begin(name, std::span{&color, 1}, depth);
}

void WorldPassBuilder::End(RasterPassPlan& pass) {
    pass.Finish(_context.Memory, _draws);
    _passes.push_back(&pass);
}

bool WorldPassBuilder::HasQueue(uint32_t queue) const noexcept {
    return !_list.Queue(queue).empty();
}

// Called after AddQueue has validated the default-mode draws.
bool WorldPassBuilder::QueueWritesDepth(uint32_t queue) const noexcept {
    for (const auto& item : _list.Queue(queue)) {
        const auto* handle = item.kind == RN_WORLD_INSTANCE_BATCH ? _frame.instances[item.index].pipeline : _frame.draws[item.index].pipeline;
        const auto& depth = handle->Impl->State.Depth;
        if (depth && depth->DepthWriteEnable) return true;
    }
    return false;
}

bool WorldPassBuilder::AddQueue(RasterPassPlan& pass, uint32_t queue, const FilteringSettings& filter) {
    for (const auto& item : _list.Queue(queue)) {
        if (!filter.Accepts(item.origin)) continue;
        const bool instanced = item.kind == RN_WORLD_INSTANCE_BATCH;
        const auto& frame = _frame;
        auto* handle = ResolveHandle(_context.Owner, instanced ? frame.instances[item.index].pipeline : frame.draws[item.index].pipeline);
        if (!handle) return false;
        auto* source = !filter.LightMode.empty() && handle->WorldSource ? handle->WorldSource.get() : handle->Impl.get();
        auto* program = source->SelectWorldMode(filter.LightMode, item.origin);
        if (!program) continue;
        if (instanced) {
            if (!pass.AddInstancedGeometry(_context.Memory, _draws, frame.instances[item.index], _context.InstanceUploads,
                                           _context.IndirectArguments, _context.CanDrawIndirect, _context.IndirectLimit,
                                           _context.Owner, _context.StaticGeometry, _context.Terrain, program)) return false;
        } else if (!pass.AddDraw(_context.Memory, _draws, frame.draws[item.index], _context.Owner, program)) {
            return false;
        }
    }
    return true;
}

bool WorldPassBuilder::AddTerrain(RasterPassPlan& pass, TerrainPass stage, std::span<const rn_world_target> inputs) {
    if (!_frame.terrain || !(_frame.terrain->stage_mask & (1u << stage))) return true;
    return pass.AddTerrain(_context.Memory, _draws, *_frame.terrain, stage, inputs, _context.Views, _context.Owner);
}

bool WorldPassBuilder::CanAttachDepth(const rn_world_helpers::Pass& helper, const Target& depth) const noexcept {
    const auto* pipeline = ResolveHandle(_context.Owner, helper.pipeline);
    if (!pipeline || pipeline->Impl->State.Depth || (helper.bindings.count && !helper.bindings.entries)) return false;
    return std::ranges::none_of(std::span(helper.bindings.entries, helper.bindings.count), [&](const auto& binding) {
        return binding.kind == 5 && binding.resource == reinterpret_cast<uintptr_t>(depth.View.texture);
    });
}

bool WorldPassBuilder::AddFullscreen(RasterPassPlan& pass, const rn_world_helpers::Pass& helper) {
    if (!helper.pipeline) return false;
    return pass.AddDraw(_context.Memory, _draws, rn_world_dynamic_draw{
                                                     helper.pipeline,
                                                     helper.bindings,
                                                     _frame.area,
                                                     0,
                                                     3,
                                                     1,
                                                     0,
                                                     0,
                                                     0,
                                                 },
                        _context.Owner);
}

bool WorldPassBuilder::ClearAndSky() {
    const bool clear = _frame.flags & RN_WORLD_CLEAR;
    const bool sky = _frame.flags & RN_WORLD_SKY;
    if (!clear && !sky) return true;
    auto color = Targets.MainColor();
    auto depth = Targets.MainDepth();
    if (clear) {
        if (_frame.view) {
            const auto& rgb = _frame.view->clear_color;
            color.Value = {{rgb[0], rgb[1], rgb[2], 0.0f}};
        }
        color.Clear = depth.Clear = 1;
    }
    auto* pass = Begin("VanillaClearAndSkyPass", color, &depth);
    if (!pass || (sky && !AddQueue(*pass, Sky))) return false;
    End(*pass);
    return true;
}

WorldRenderPlan* WorldPassBuilder::Finish() {
    auto* plan = FrameArray<WorldRenderPlan>(_context.Memory, 1).data();
    plan->View = _frame.view;
    plan->Passes = FreezeFrameArray(_context.Memory, _passes);
    return plan;
}

void WorldRenderPlan::Measure(rn_frame_metrics& metrics) const {
    for (auto* pass : Passes) pass->Measure(metrics);
}

void WorldRenderPlan::BuildGraph(radray::RDGBuilder& graph, FrameTextureImports& imports, const FrameTimestamps& timestamps,
                                 radray::RDGBufferHandle instances, radray::RDGBufferHandle indirect) {
    imports.SetWorldView(View);
    for (auto* pass : Passes) pass->Replay(graph, imports, timestamps, instances, indirect);
    imports.SetWorldView(nullptr);
}
}  // namespace raynium
