#include <luciora/pipeline/world_renderer_registry.h>

#include <algorithm>
#include <cmath>
#include <tuple>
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

bool RendererConfig::RequiresRebuild(const RendererConfig& other) const noexcept {
    // A generation owns its frame-size-dependent history and cached pipeline states.
    // Exposure, transfer, sharpness and nonzero light strengths never change the layout.
    const auto layout = [](const RendererConfig& config) {
        return std::tuple{config.RenderScale, config.ShadowResolution, config.LocalShadows > 0, config.ColoredShadows, config.Translucency,
                          config.AntiAliasing && config.TemporalAntiAliasing, config.AutoExposure, config.SoftParticles, config.LensEffects,
                          config.HeatHaze, config.SurfaceReflections, config.WaterReflections, config.WaterRefraction, config.WaterInteractions, config.ContactShadows, config.TerrainOcclusion, config.IndirectLight > 0.f,
                          config.AmbientOcclusion > 0.f, config.LightShafts > 0.f, config.Bloom > 0.f, config.DebugView != UrpDebugView::Off};
    };
    return layout(*this) != layout(other);
}

std::optional<RendererConfig> RendererConfig::Parse(std::string_view id, std::string_view json) {
    if (id != "luciora:vanilla" && id != "luciora:urp") return {};
    radray::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(yyjson_read(json.data(), json.size(), 0), yyjson_doc_free);
    auto* root = yyjson_doc_get_root(doc.get());
    if (!yyjson_is_obj(root)) return {};
    RendererConfig next;
    size_t recognized = 0;
    if (id == "luciora:urp") {
        auto strength = [&](const char* key, float& target) {
            auto* value = yyjson_obj_get(root, key);
            if (!value) return true;
            if (!yyjson_is_num(value)) return false;
            const auto number = yyjson_get_num(value);
            if (!(number >= 0. && number <= 2.)) return false;
            target = float(number);
            ++recognized;
            return true;
        };
        if (!strength("ambientOcclusion", next.AmbientOcclusion) || !strength("indirectLight", next.IndirectLight) ||
            !strength("lightShafts", next.LightShafts) || !strength("bloom", next.Bloom) || !strength("sharpness", next.Sharpness) || next.Sharpness > 1.f) return {};
        auto toggle = [&](const char* key, bool& target) {
            auto* value = yyjson_obj_get(root, key);
            if (!value) return true;
            if (!yyjson_is_bool(value)) return false;
            target = yyjson_get_bool(value);
            ++recognized;
            return true;
        };
        if (!toggle("coloredShadows", next.ColoredShadows) || !toggle("autoExposure", next.AutoExposure) || !toggle("antiAliasing", next.AntiAliasing) || !toggle("temporalAntiAliasing", next.TemporalAntiAliasing) ||
            !toggle("surfaceReflections", next.SurfaceReflections) || !toggle("softParticles", next.SoftParticles) ||
            !toggle("heatHaze", next.HeatHaze) || !toggle("lensEffects", next.LensEffects) ||
            !toggle("waterRefraction", next.WaterRefraction) || !toggle("waterInteractions", next.WaterInteractions) || !toggle("terrainOcclusion", next.TerrainOcclusion) || !toggle("contactShadows", next.ContactShadows) || !toggle("waterReflections", next.WaterReflections)) return {};
        if (auto* value = yyjson_obj_get(root, "localShadows")) {
            if (!yyjson_is_uint(value) || yyjson_get_uint(value) > 4) return {};
            next.LocalShadows = uint32_t(yyjson_get_uint(value));
            ++recognized;
        }
        if (auto* value = yyjson_obj_get(root, "shadowResolution")) {
            if (!yyjson_is_uint(value)) return {};
            const auto size = yyjson_get_uint(value);
            if (size != 0 && size != 1024 && size != UrpLighting::kShadowResolution && size != 2048) return {};
            next.ShadowResolution = uint32_t(size);
            ++recognized;
        }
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
        if (auto* value = yyjson_obj_get(root, "debugView")) {
            static constexpr radray::array<std::string_view, 18> kViews{
                "off", "albedo", "normal", "roughnessF0", "motionVectors", "reactiveMask", "clusteredLights", "gtao",
                "bentNormal", "ssgi", "ssr", "waterMask", "hiZ", "froxels", "shadows", "waterDepth", "skyLight", "blockLight"};
            const auto it = std::ranges::find(kViews, Text(value));
            if (it == kViews.end()) return {};
            next.DebugView = UrpDebugView(it - kViews.begin());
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
    auto& stored = id == "luciora:urp" ? _urp : _vanilla;
    const auto previous = std::exchange(stored, *config);
    if (id != _active->Id()) return true;
    if (id == "luciora:urp" && previous.RequiresRebuild(*config)) {
        if (Replace(id)) return true;
        stored = previous;
        return false;
    }
    _active->Configure(*config);
    return true;
}

WorldRenderer& WorldRendererRegistry::Active() const noexcept { return *_active; }
}  // namespace luciora
