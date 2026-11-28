#pragma once

#include <functional>
#include <optional>
#include <string_view>

#include <raynium/bridge.h>
#include <raynium/world_draw_stream.h>

namespace raynium {
class SrpShaderLibrary;

struct WorldImageInput {
    radray::string Binding, Texture;
    radray::vector<radray::byte> Constants;
};

struct WorldImagePass {
    radray::string Shader, Mode, Variant, Output, OutputBinding;
    uint64_t Mask{};
    radray::array<uint32_t, 3> Groups{};
    radray::vector<WorldImageInput> Inputs;
};

struct ScriptableRenderPass {
    int32_t Event{};
    bool Default{};
    bool RecordedVanilla{};
    radray::string LightMode;
    uint32_t FirstQueue{}, LastQueue{UINT32_MAX}, LayerMask{UINT32_MAX};
    radray::vector<radray::MaterialTag> Required, Excluded;
    std::optional<WorldImagePass> Image;

    FilteringSettings Filter() const noexcept { return {FirstQueue, LastQueue, LayerMask, Required, Excluded}; }
};

struct ScriptableRenderer {
    radray::vector<ScriptableRenderPass> Passes;
};

class WorldRendererRegistry final {
public:
    WorldRendererRegistry();
    bool Register(const rn_world_renderer_desc& desc, const SrpShaderLibrary& shaders);
    bool SetActive(std::string_view id);
    const ScriptableRenderer& Active() const noexcept { return *_active; }

private:
    ScriptableRenderer _vanilla;
    radray::map<radray::string, ScriptableRenderer, std::less<>> _renderers;
    const ScriptableRenderer* _active;
};
}  // namespace raynium
