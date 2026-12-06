#pragma once

#include <luciora/pipeline/scriptable_renderer.h>

namespace luciora {
class VanillaOitFeature final {
public:
    static bool Build(WorldPassBuilder& builder, const lc_world_helpers& helpers);
};
}  // namespace luciora
