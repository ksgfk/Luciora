#include "raster_pass.h"

namespace luciora {
using luisa::compute::Float2, luisa::compute::Float4, luisa::compute::make_float4;

Float4 position(Float2 p, Float2 extent, float flip) {
    auto normalized = p * 2.f / extent - 1.f;
    return make_float4(normalized.x, normalized.y * flip, 0.f, 1.f);
}

GlobalArgPacker& RasterPass::Add(RasterProgram& program) {
    return Draws.emplace_back(GlobalArgPacker{program}, radray::Rect{0, 0, Width, Height}, gpu::DrawIndirectArguments{3, 1}).Args;
}

bool RasterPass::Submit(radray::RDGBuilder& graph, std::string_view name, radray::RDGTextureHandle target, gpu::LoadAction load, gpu::ColorClearValue clear, uint32_t mip) {
    const gpu::SubresourceRange range{0, 1, mip, 1};
    if (Draws.empty()) {
        if (load == gpu::LoadAction::Clear) graph.AddClearColor(target, clear, range);
        return true;
    }
    for (auto& draw : Draws)
        if (!draw.Args.Upload(graph)) return false;
    auto setup = [=](radray::RDGRasterPassBuilder& pass, RasterPass& data) {
        pass.WriteColor(0, target, load, gpu::StoreAction::Store, clear, range);
        for (auto& draw : data.Draws) draw.Args.DeclareResources(pass);
    };
    auto record = +[](const RasterPass& data, radray::RDGRasterPassContext& ctx) noexcept {
        auto& encoder = ctx.GetEncoder();
        encoder.SetViewport({0, 0, float(data.Width), float(data.Height), 0, 1});
        for (auto& draw : data.Draws) {
            encoder.SetScissor(draw.Scissor);
            if (!draw.Args.Draw(encoder, draw.Call)) return false;
        }
        return true;
    };
    auto prepare = +[](RasterPass& data, radray::RDGPrepareContext& ctx) noexcept {
        for (auto& draw : data.Draws)
            if (!draw.Args.Prepare(ctx)) return false;
        return true;
    };
    graph.AddRasterPass(name, std::move(*this), setup, record, prepare);
    return true;
}
}  // namespace luciora
