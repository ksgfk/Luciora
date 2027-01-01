#include "shader_binder.h"

#include <luisa/dsl/raster/raster_kernel.h>
#include <luisa/dsl/syntax.h>

namespace luciora {
struct FullscreenVertex {
    unsigned Id;
    static auto luisa_compute_member_attributes() { return std::array{luisa::compute::Attribute{"vertex_id", ""}}; }
};
}  // namespace luciora
LUISA_STRUCT(luciora::FullscreenVertex, Id){};

namespace luciora {
std::unique_ptr<RasterProgram> ShaderAbiBinder::CompileFullscreen(std::string& diagnostic) {
    using luisa::compute::Float4, luisa::compute::make_float4, luisa::compute::RasterKernel, luisa::compute::RasterStageKernel, luisa::compute::select, luisa::compute::Var;
    const float flip = ndcYFlip(_context.GetDevice().GetBackend());
    RasterStageKernel vs = [flip](Var<FullscreenVertex> v) noexcept {
        return make_float4(select(-1.f, 3.f, v.Id == 1u), select(-1.f, 3.f, v.Id == 2u) * flip, 0.f, 1.f);
    };
    RasterStageKernel ps = [](Float4) noexcept { return make_float4(0.f, 0.f, 0.f, 1.f); };
    RasterKernel<decltype(vs), decltype(ps)> kernel{vs, ps};
    const std::array colors{gpu::ColorTargetState::Default(gpu::TextureFormat::RGBA8_UNORM)};
    return Compile({}, kernel.vert(), kernel.pixel(), {colors}, diagnostic);
}
}  // namespace luciora
