#include <luciora/pipeline/world_renderer_registry.h>

#include <cmath>
#include <utility>

#include <radray/runtime/frame_slot.h>
#include <yyjson.h>
#include <luciora/pipeline/urp_world_renderer.h>
#include <luciora/pipeline/vanilla_world_renderer.h>

namespace luciora {
namespace {
std::string_view Text(yyjson_val* value) {
    return yyjson_is_str(value) ? std::string_view(yyjson_get_str(value), yyjson_get_len(value)) : std::string_view{};
}
}  // namespace

std::optional<RendererConfig> RendererConfig::Parse(std::string_view id, std::string_view json) {
    if (id != "luciora:vanilla" && id != "luciora:urp") return {};
    radray::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(yyjson_read(json.data(), json.size(), 0), yyjson_doc_free);
    auto* root = yyjson_doc_get_root(doc.get());
    if (!yyjson_is_obj(root)) return {};
    RendererConfig next;
    size_t recognized = 0;
    if (id == "luciora:urp") {
        if (auto* value = yyjson_obj_get(root, "renderScale")) {
            const auto scale = yyjson_get_num(value);
            if (!yyjson_is_num(value) || !(scale >= .25 && scale <= 1.)) return {};
            next.RenderScale = float(scale);
            ++recognized;
        }
        if (auto* value = yyjson_obj_get(root, "exposureEv")) {
            if (!yyjson_is_num(value)) return {};
            next.ExposureEv = float(yyjson_get_num(value));
            const auto exposure = std::exp2(next.ExposureEv);
            if (!std::isfinite(exposure) || exposure <= 0.f) return {};
            ++recognized;
        }
        if (auto* value = yyjson_obj_get(root, "tonemapOperator")) {
            auto name = Text(value);
            if (name == "aces")
                next.Tonemap = TonemapOperator::Aces;
            else if (name == "neutral")
                next.Tonemap = TonemapOperator::Neutral;
            else if (name != "agx")
                return {};
            ++recognized;
        }
        if (auto* value = yyjson_obj_get(root, "translucencyMode")) {
            auto name = Text(value);
            if (name == "tiled_oit")
                next.Translucency = TranslucencyMode::TiledOit;
            else if (name == "sorted_forward")
                next.Translucency = TranslucencyMode::SortedForward;
            else if (name != "auto")
                return {};
            ++recognized;
        }
    }
    if (recognized != yyjson_obj_size(root)) return {};
    return next;
}

radray::unique_ptr<WorldRendererRegistry> WorldRendererRegistry::Create(radray::DeviceContext& device, SrpShaderLibrary& library) {
    auto initial = VanillaWorldRenderer::Create(device, library, {});
    if (!initial) return {};
    return radray::unique_ptr<WorldRendererRegistry>(new WorldRendererRegistry(device, library, std::move(initial)));
}

WorldRendererRegistry::WorldRendererRegistry(radray::DeviceContext& device, SrpShaderLibrary& library, radray::unique_ptr<WorldRenderer> initial)
    : _device(device), _library(library), _active(std::move(initial)) {
    _library.ActivateWorldLibrary(_active->Shaders());
}

bool WorldRendererRegistry::Replace(std::string_view id) {
    radray::unique_ptr<WorldRenderer> next;
    if (id == "luciora:vanilla")
        next = VanillaWorldRenderer::Create(_device, _library, _vanilla);
    else if (id == "luciora:urp")
        next = UrpWorldRenderer::Create(_device, _library, _urp);
    if (!next) return false;
    // Only the first replacement between submissions can have outstanding GPU users.
    if (!_retired) _retired = std::move(_active);
    _active = std::move(next);
    _library.ActivateWorldLibrary(_active->Shaders());
    return true;
}

bool WorldRendererRegistry::SetActive(std::string_view id) {
    return id == _active->Id() || Replace(id);
}

bool WorldRendererRegistry::Reload() { return Replace(_active->Id()); }

void WorldRendererRegistry::RetireOnSlot(radray::FrameSlot& slot) {
    if (_retired) slot.Emplace<radray::unique_ptr<WorldRenderer>>(std::move(_retired));
}

bool WorldRendererRegistry::Configure(std::string_view id, std::string_view json) {
    const auto config = RendererConfig::Parse(id, json);
    if (!config) return false;
    (id == "luciora:urp" ? _urp : _vanilla) = *config;
    if (id == _active->Id()) _active->Configure(*config);
    return true;
}

WorldRenderer& WorldRendererRegistry::Active() const noexcept { return *_active; }
}  // namespace luciora
