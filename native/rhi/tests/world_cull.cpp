#include "world_cull.h"
#include <luciora/shader/world_cull.h>
#include <luciora/shader/spirv_dxil_translator.h>
#include <cstdio>
#include <exception>

bool luciora::TestWorldCull(bool d3d) {
    auto stage = compiler::CompileWorldCull(d3d);
    const auto& iface = stage.Interface;
    if (!iface.Compute || iface.Pixel || !iface.Vertices.empty() || iface.Bindings.size() != 3) return false;
    for (const auto& [id, binding] : iface.Bindings) {
        if (binding.Writable != (binding.Slot == 2)) return false;
        if (!binding.Slot && binding.Bytes != sizeof(compiler::CullView)) return false;
    }
    return d3d ? compiler::ValidateDxil(stage.Dxil) : compiler::ValidateSpirv(stage.Spirv);
}
int main() try {
    return luciora::TestWorldCull(false) && luciora::TestWorldCull(true) ? 0 : 1;
} catch (const std::exception& failure) {
    std::fprintf(stderr, "%s\n", failure.what());
    return 2;
}
