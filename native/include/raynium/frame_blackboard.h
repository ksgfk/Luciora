#pragma once

#include <memory_resource>
#include <string_view>

#include <raynium/resource_uploads.h>

namespace raynium {
class RasterPassPlan;

struct FrameImage {
    radray::RDGTextureHandle Handle;
    radray::gpu::TextureFormat Format{};
    uint32_t Width{}, Height{}, Mip{}, Layer{};
    bool External{};

    radray::gpu::TextureRegion2D Region() const { return {Mip, Layer, 0, 0, Width, Height}; }
};

class FrameBlackboard final {
public:
    using Attachments = radray::array<const rn_texture*, 9>;
    FrameBlackboard(radray::RDGBuilder& graph, FrameTextureImports& imports, const RasterPassPlan& targets, const Attachments* attachments = nullptr);
    FrameImage Read(std::string_view name);
    FrameImage Output(std::string_view name, bool storage);
    FrameImage Temporary(FrameImage reference, bool storage);
    FrameImage Snapshot(FrameImage source);
    radray::RDGBufferHandle ViewBuffer() { return _imports.WorldViewBuffer(); }

private:
    struct NamedImage { std::string_view Name; FrameImage Image; };
    radray::RDGBuilder& _graph;
    FrameTextureImports& _imports;
    const RasterPassPlan& _targets;
    const Attachments* _attachments;
    std::pmr::vector<NamedImage> _images;
};
}  // namespace raynium
