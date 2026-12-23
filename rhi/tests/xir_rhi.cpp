#include "xir_rhi.h"
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <luciora/shader/spirv_dxil_translator.h>
#include <cstdio>
#include <exception>
int main() try {
    namespace compiler = luciora::compiler;
    for (bool d3d : {false, true}) {
        using Kind = compiler::Resource;
        compiler::RasterStage ps{true, {}, {{0, 4}}, {{"Scene", Kind::Texture, 0, 0}, {"State", Kind::Sampler, 0, 1}, {"Shadow", Kind::Texture, 0, 2, 1, 0, {}, compiler::ImageShape::Array, true}, {"DepthSampler", Kind::Sampler, 0, 3, 1, 0, {}, compiler::ImageShape::Plane, true}, {"Texels", Kind::Texel, 0, 4}, {"Output", Kind::Raw, 0, 5, 1, 0, {}, compiler::ImageShape::Plane, false, true}}};
        if (!d3d) ps.Resources.push_back({"Input", Kind::Texture, 0, 6, 1, 0, 0});
        auto generated = compiler::CompileStage(ps, d3d, [&](const compiler::Intrinsics& r) {
            r.Output(0u, 0u, r.SampleTex2D(0u, 1u, 0.f, 0.f, 0u));
            r.Output(0u, 1u, r.SampleCmpTex2DArray(2u, 3u, 0.f, 0.f, 1.f, 0.5f));
            r.Output(0u, 2u, r.LoadTexel(4u, 0, 1u));
            r.StoreRawBuffer(0u, 0u, 17u);
            if (d3d)
                r.Output(0u, 3u, 1.f);
            else
                r.Output(0u, 3u, r.LoadSubpassInput(6u, 1u));
        });
        if (generated.Interface.Bindings.size() != ps.Resources.size()) return 5;
        if (d3d ? !compiler::ValidateDxil(generated.Dxil) : !compiler::ValidateSpirv(generated.Spirv)) return 6;
        auto programs = compiler::CompileBuiltins(d3d);
        if (programs.size() != 12) return 2;
        for (auto& p : programs) {
            std::printf("%s %s\n", d3d ? "D3D12" : "Vulkan", p.Mode.c_str());
            if ((p.Mode == "luciora:packed_translucent" || p.Mode == "luciora:packed_translucent_hdr") &&
                p.Pixel.Interface.Bindings.size() != 7) return 10;
            if (p.Mode == "luciora:world_canvas" && p.Pixel.Interface.Bindings.size() != 7) return 7;
            if (p.Mode == "luciora:rigid_depth" && p.Vertex.Interface.Vertices.size() != 5) return 8;
            if (p.Vertex.Interface.Compute) return 9;
            if (p.Vertex.Interface.Pixel || !p.Pixel.Interface.Pixel) return 4;
            for (auto* stage : {&p.Vertex, &p.Pixel}) {
                if (d3d ? (!stage->Spirv.empty() || !compiler::ValidateDxil(stage->Dxil)) : (!stage->Dxil.empty() || !compiler::ValidateSpirv(stage->Spirv))) return 1;
            }
        }
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 3;
}
