#pragma once

#include <luciora/ui.h>
#include <luciora/resources/resource_warehouse.h>
#include <array>
#include <map>
#include <memory>

namespace luciora {
class ShaderAbiBinder;
class RasterProgram;
struct ResourceWarehouse;

class UiPacket {
public:
    UiPacket() = default;
    UiPacket(const UiPacket&) = delete;
    UiPacket& operator=(const UiPacket&) = delete;
    ~UiPacket() { Reset(); }
    bool Snapshot(ResourceWarehouse& resources, const luciora_ui_frame_desc& desc);
    bool Fits(uint32_t width, uint32_t height) const noexcept;
    void Reset() noexcept;
    const luciora_ui_frame_desc& Data() const noexcept { return _data; }

private:
    bool _submitted{};
    luciora_ui_frame_desc _data{};
    std::vector<luciora_ui_vertex> _vertices;
    std::vector<luciora_ui_batch> _batches;
};

class UiFeature {
public:
    UiFeature(ShaderAbiBinder& binder, radray::gpu::Device& device);
    ~UiFeature();
    bool Render(radray::RDGBuilder& graph, ResourceWarehouse& resources, radray::RDGTextureHandle target, const luciora_present_desc& present, const UiPacket& packet);

private:
    enum Program : uint32_t { Panorama = LUCIORA_UI_INVERT + 1,
                              Blur,
                              Count };
    RasterProgram& Get(radray::gpu::TextureFormat format, uint32_t program);
    ShaderAbiBinder& _binder;
    radray::gpu::Device& _device;
    radray::IntrusivePtr<radray::GpuTexture> _white;
    std::map<radray::gpu::TextureFormat, std::array<std::unique_ptr<RasterProgram>, Count>> _programs;
};
}  // namespace luciora
