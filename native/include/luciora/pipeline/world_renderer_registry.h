#pragma once

#include <luciora/pipeline/world_renderer.h>

namespace luciora {
class WorldRendererRegistry final {
public:
    static radray::unique_ptr<WorldRendererRegistry> Create(radray::DeviceContext& device, SrpShaderLibrary& library);
    bool SetActive(std::string_view id);
    bool Configure(std::string_view id, std::string_view json);
    bool Reload();
    void RetireOnSlot(radray::FrameSlot& slot);
    WorldRenderer& Active() const noexcept;

private:
    WorldRendererRegistry(radray::DeviceContext& device, SrpShaderLibrary& library, radray::unique_ptr<WorldRenderer> initial);
    bool Replace(std::string_view id);
    radray::DeviceContext& _device;
    SrpShaderLibrary& _library;
    RendererConfig _vanilla{}, _urp{};
    radray::unique_ptr<WorldRenderer> _active;
    radray::unique_ptr<WorldRenderer> _retired;
};
}  // namespace luciora
