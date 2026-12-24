#include "xir_rhi.h"
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <luciora/shader/spirv_dxil_translator.h>
#include <array>
#include <cstdio>
#include <exception>

namespace test_shaders {
struct ParamsA {
    float scale;
    float bias;
    uint32_t pad[2];
};
struct ParamsB {
    luisa::float4 tint;
};
struct MrtOut {
    luisa::float4 color;
    float mask;
};
struct FragIn {
    luisa::float4 position;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{luciora::compiler::SemanticAttribute("SV_Position")};
    }
};
}  // namespace test_shaders

LUISA_STRUCT(test_shaders::ParamsA, scale, bias, pad) {};
LUISA_STRUCT(test_shaders::ParamsB, tint) {};
LUISA_STRUCT(test_shaders::MrtOut, color, mask) {};
LUISA_STRUCT(test_shaders::FragIn, position) {};

int main() try {
    namespace compiler = luciora::compiler;
    namespace lc = luisa::compute;
    for (bool d3d : {false, true}) {
        // 1. Separated sampling, shadow compare, texel buffer, atomic UAV, and Vulkan subpass input.
        const compiler::SampledTexture2D sceneTex{{0, 0}};
        const compiler::SamplerHandle stateSmp{{0, 1}};
        const compiler::SampledTexture2DArray shadowTex{{0, 2}};
        const compiler::SamplerHandle depthSmp{{0, 3}};
        const compiler::TexelBufferHandle texels{{0, 4}};
        const compiler::SubpassInputHandle subpass{{0, 6}};
        compiler::NativeStageSpec psSpec{
            .Pixel = true,
            .HasStageInput = false,
            .Bindings = {{0, 5, "Output", true}},
            .ExtraResources = {
                sceneTex.Bind("Scene"),
                stateSmp.Bind("State"),
                shadowTex.Bind("Shadow", true),
                depthSmp.Bind("DepthSampler", true),
                texels.Bind("Texels"),
            },
        };
        if (!d3d) psSpec.ExtraResources.push_back(subpass.Bind("Input", 0));
        lc::RasterStageKernel<luisa::float4(lc::Buffer<uint32_t>)> samplePs = [&](const lc::Var<lc::Buffer<uint32_t>>& output) {
            auto s = sceneTex.Sample(stateSmp, lc::make_float2(0.f, 0.f)).x;
            auto cmp = shadowTex.SampleCmp(depthSmp, lc::make_float2(0.f, 0.f), 1.f, 0.5f);
            auto t = texels.Load(0).y;
            output.write(0u, 17u);
            auto w = d3d ? lc::def(1.f) : subpass.Load().y;
            return lc::make_float4(s, cmp, t, w);
        };
        auto generated = compiler::CompileRaster(psSpec, d3d, samplePs);
        if (generated.Interface.Bindings.size() != psSpec.Bindings.size() + psSpec.ExtraResources.size()) return 5;
        if (d3d ? !compiler::ValidateDxil(generated.Dxil) : !compiler::ValidateSpirv(generated.Spirv)) return 6;

        // 2. Dual CBuffer + dual read-only ByteBuffer + cross-Set same-Slot textures + Image<uint> (R16_UINT) + MRT.
        lc::RasterStageKernel<test_shaders::MrtOut(test_shaders::FragIn, test_shaders::ParamsA, test_shaders::ParamsB,
                                                   lc::ByteBuffer, lc::ByteBuffer,
                                                   lc::Image<float>, lc::Image<uint32_t>)>
            multiPs = [](lc::Var<test_shaders::FragIn> in, lc::Var<test_shaders::ParamsA> a, lc::Var<test_shaders::ParamsB> b,
                         const lc::Var<lc::ByteBuffer>& buf0, const lc::Var<lc::ByteBuffer>& buf1,
                         const lc::Var<lc::Image<float>>& tex0, const lc::Var<lc::Image<uint32_t>>& lut) {
                auto p = lc::make_uint2(lc::cast<uint32_t>(in.position.x), lc::cast<uint32_t>(in.position.y));
                auto col = tex0.read(p);
                auto matId = lut.read(p).x;
                auto f0 = buf0.read<float>(matId * 16u);
                auto f1 = buf1.read<float>(matId * 16u + 4u);
                lc::Var<test_shaders::MrtOut> out;
                out.color = col * b.tint * (a.scale * f0 + a.bias + f1);
                out.mask = lc::cast<float>(matId) * 0.001f;
                return out;
            };
        compiler::NativeStageSpec multiSpec{
            .Pixel = true,
            .Bindings = {
                {0, 0, "ParamsA"},
                {0, 1, "ParamsB"},
                {0, 2, "Buf0"},
                {1, 2, "Buf1"},
                {0, 3, "ColorTex"},
                {1, 3, "MaterialLut"},
            },
            .ExtraResources = {},
        };
        auto multi = compiler::CompileRaster(multiSpec, d3d, multiPs);
        if (multi.Interface.Bindings.size() != 6) return 11;
        if (d3d ? !compiler::ValidateDxil(multi.Dxil) : !compiler::ValidateSpirv(multi.Spirv)) return 12;

        // 3. 2D Compute shader with real [numthreads(8, 8, 1)] and RWTexture2D write.
        lc::Kernel2D<lc::Image<float>, lc::Image<uint32_t>, test_shaders::ParamsA> computeCs =
            [](const lc::Var<lc::Image<float>>& outImg, const lc::Var<lc::Image<uint32_t>>& lut, lc::Var<test_shaders::ParamsA> params) {
                lc::set_block_size(8u, 8u, 1u);
                auto gid = lc::dispatch_id().xy();
                auto matId = lut.read(gid).x;
                auto v = lc::cast<float>(matId) * params.scale + params.bias;
                outImg.write(gid, lc::make_float4(v, 0.f, 0.f, 1.f));
            };
        compiler::NativeStageSpec csSpec{
            .Bindings = {
                {0, 0, "OutImage", true},
                {0, 1, "MaterialLut"},
                {0, 2, "ParamsA"},
            },
            .ExtraResources = {},
        };
        auto cs = compiler::CompileCompute(csSpec, d3d, computeCs);
        if (cs.Interface.BlockSize != std::array<uint32_t, 3>{8u, 8u, 1u}) return 13;
        if (cs.Interface.Bindings.size() != 3) return 14;
        if (d3d ? !compiler::ValidateDxil(cs.Dxil) : !compiler::ValidateSpirv(cs.Spirv)) return 15;

        // 4. All built-in shader programs.
        auto programs = compiler::CompileBuiltins(d3d);
        if (programs.size() != 14) return 2;
        for (auto& p : programs) {
            std::printf("%s %s\n", d3d ? "D3D12" : "Vulkan", p.Mode.c_str());
            if ((p.Mode == "luciora:packed_translucent" || p.Mode == "luciora:packed_translucent_hdr") &&
                p.Pixel.Interface.Bindings.size() != 7) return 10;
            if (p.Mode == "luciora:world_canvas" && p.Pixel.Interface.Bindings.size() != 7) return 7;
            if (p.Mode == "luciora:modern_depth_probe" && p.Pixel.Interface.Bindings.size() != 1) return 16;
            if (p.Mode == "luciora:modern_resolve" && p.Pixel.Interface.Bindings.size() != 11) return 17;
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
