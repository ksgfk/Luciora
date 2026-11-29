#pragma once

#include <raynium/pipeline/scriptable_renderer.h>

namespace raynium {
class VanillaOitFeature final {
public:
    static bool Build(WorldPassBuilder& builder, const rn_world_helpers& helpers);
};
}  // namespace raynium
