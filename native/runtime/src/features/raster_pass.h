#pragma once
#include <luciora/core/shader_binder.h>
#include <luisa/dsl/raster/raster_kernel.h>
#include <luisa/dsl/syntax.h>
#include <luisa/dsl/sugar.h>
#include <array>
#include <string_view>
#include <vector>

namespace luciora {
struct VertexIds {
    unsigned Vertex, Instance;
    static auto luisa_compute_member_attributes() { return std::array{luisa::compute::Attribute{"vertex_id", ""}, luisa::compute::Attribute{"instance_id", ""}}; }
};
}  // namespace luciora

LUISA_STRUCT(luciora::VertexIds, Vertex, Instance){};

namespace luciora {
luisa::compute::Float4 position(luisa::compute::Float2 p, luisa::compute::Float2 extent, float flip);

// The RDG pass owns the packed draw arguments. The caller's vertex memory is consumed at graph preparation.
struct RasterPass {
    struct Draw {
        GlobalArgPacker Args;
        radray::Rect Scissor;
        gpu::DrawIndirectArguments Call;
    };

    uint32_t Width, Height;
    std::vector<Draw> Draws;

    GlobalArgPacker& Add(RasterProgram& program);
    bool Submit(radray::RDGBuilder& graph, std::string_view name, radray::RDGTextureHandle target, gpu::LoadAction load,
                gpu::ColorClearValue clear = {}, uint32_t mip = 0);
};
}  // namespace luciora
