#include "xir_rhi.h"
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <luciora/shader/spirv_dxil_translator.h>
#include <luisa/dsl/local.h>
#include <luisa/dsl/resource.h>
#include <array>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <vector>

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
struct VsOut {
    luisa::float4 position;
    luisa::float4 color;
    LUISA_RASTER_VARYING_INTERPOLATION(CENTER_PERSPECTIVE)
};
struct BadPsInWidth {
    luisa::float4 position;
    luisa::float2 color;
    LUISA_RASTER_VARYING_INTERPOLATION(CENTER_PERSPECTIVE)
};
struct BadPsInInterp {
    luisa::float4 position;
    luisa::float4 color;
    LUISA_RASTER_VARYING_INTERPOLATION(FLAT)
};
struct BadPsInMissing {
    luisa::float4 position;
    luisa::float4 color;
    luisa::float2 extra;
    LUISA_RASTER_VARYING_INTERPOLATION(CENTER_PERSPECTIVE, CENTER_PERSPECTIVE)
};
struct RefBox {
    uint32_t v;
};
}  // namespace test_shaders

LUISA_STRUCT(test_shaders::ParamsA, scale, bias, pad) {};
LUISA_STRUCT(test_shaders::ParamsB, tint) {};
LUISA_STRUCT(test_shaders::MrtOut, color, mask) {};
LUISA_STRUCT(test_shaders::FragIn, position) {};
LUISA_STRUCT(test_shaders::VsOut, position, color) {};
LUISA_STRUCT(test_shaders::BadPsInWidth, position, color) {};
LUISA_STRUCT(test_shaders::BadPsInInterp, position, color) {};
LUISA_STRUCT(test_shaders::BadPsInMissing, position, color, extra) {};
LUISA_STRUCT(test_shaders::RefBox, v) {};

namespace {
bool SpirvHasOpcode(const std::vector<uint32_t>& words, uint16_t opcode) {
    for (size_t i = 5; i < words.size();) {
        const uint32_t header = words[i];
        const uint32_t count = header >> 16u;
        if (!count) break;
        if ((header & 0xffffu) == opcode) return true;
        i += count;
    }
    return false;
}

bool ReflectionEqual(const luciora::compiler::Reflection& a, const luciora::compiler::Reflection& b) {
    if (a.Entry != b.Entry || a.Pixel != b.Pixel || a.Compute != b.Compute || a.BlockSize != b.BlockSize) return false;
    if (a.Vertices.size() != b.Vertices.size() || a.Bindings.size() != b.Bindings.size()) return false;
    for (size_t i = 0; i < a.Vertices.size(); ++i) {
        if (a.Vertices[i].Location != b.Vertices[i].Location ||
            a.Vertices[i].Width != b.Vertices[i].Width ||
            a.Vertices[i].Component != b.Vertices[i].Component) {
            return false;
        }
    }
    for (const auto& [idx, ba] : a.Bindings) {
        auto it = b.Bindings.find(idx);
        if (it == b.Bindings.end()) return false;
        const auto& bb = it->second;
        if (ba.Name != bb.Name || ba.Kind != bb.Kind || ba.Set != bb.Set || ba.Slot != bb.Slot ||
            ba.Count != bb.Count || ba.Bytes != bb.Bytes || ba.Shape != bb.Shape ||
            ba.Comparison != bb.Comparison || ba.Writable != bb.Writable ||
            ba.UnsignedImage != bb.UnsignedImage || ba.Component != bb.Component ||
            ba.ElementStride != bb.ElementStride || ba.Attachment != bb.Attachment) {
            return false;
        }
    }
    return true;
}

bool ExpectThrows(auto&& fn) {
    try {
        fn();
        return false;
    } catch (const std::exception&) {
        return true;
    }
}
}  // namespace

int main() try {
    namespace compiler = luciora::compiler;
    namespace lc = luisa::compute;

    // 1. Separated sampling, shadow compare, texel buffer, atomic UAV, and Vulkan subpass input.
    compiler::Reflection multiRefl[2];
    compiler::Reflection csRefl[2];
    for (bool d3d : {false, true}) {
        const compiler::RhiSampledTexture2D sceneTex{0, 0, "Scene"};
        const compiler::RhiSampler stateSmp{0, 1, "State"};
        const compiler::RhiSampledTexture2DArray shadowTex{0, 2, "Shadow", true};
        const compiler::RhiComparisonSampler depthSmp{0, 3, "DepthSampler"};
        const compiler::RhiTexelBuffer texels{0, 4, "Texels"};
        const compiler::RhiRWStructuredBuffer<uint32_t> output{0, 5, "Output"};
        const compiler::RhiSubpassInput subpass{0, 6, "Input", 0};

        lc::RasterStageKernel<luisa::float4()> samplePs = [&]() {
            auto s = sceneTex.Sample(stateSmp, lc::make_float2(0.f, 0.f)).x;
            auto cmp = shadowTex.SampleCmp(depthSmp, lc::make_float2(0.f, 0.f), 1.f, 0.5f);
            auto t = texels.Load(0).y;
            (void)output.FetchAdd(0u, 17u);
            auto w = d3d ? lc::def(1.f) : subpass.Load().y;
            return lc::make_float4(s, cmp, t, w);
        };
        auto generated = compiler::CompileRaster({}, true, d3d, samplePs);
        const size_t expectedCount = d3d ? 6u : 7u;
        if (generated.Interface.Bindings.size() != expectedCount) return 5;
        if (d3d ? !compiler::ValidateDxil(generated.Dxil) : !compiler::ValidateSpirv(generated.Spirv)) return 6;

        // 2. Dual CBuffer + dual read-only ByteBuffer + cross-Set same-Slot textures + Image<uint> + MRT.
        const compiler::RhiUniform<test_shaders::ParamsA> paramsA{0, 0, "ParamsA"};
        const compiler::RhiUniform<test_shaders::ParamsB> paramsB{0, 1, "ParamsB"};
        const compiler::RhiByteBuffer buf0{0, 2, "Buf0"};
        const compiler::RhiByteBuffer buf1{1, 2, "Buf1"};
        const compiler::RhiImage2D<float> colorTex{0, 3, "ColorTex"};
        const compiler::RhiImage2D<uint32_t> materialLut{1, 3, "MaterialLut"};

        lc::RasterStageKernel<test_shaders::MrtOut(test_shaders::FragIn)> multiPs = [&](lc::Var<test_shaders::FragIn> in) {
            auto a = paramsA.Load();
            auto b = paramsB.Load();
            auto p = lc::make_uint2(lc::cast<uint32_t>(in.position.x), lc::cast<uint32_t>(in.position.y));
            auto col = colorTex.Read(p);
            auto matId = materialLut.Read(p).x;
            auto f0 = buf0.Read<float>(matId * 16u);
            auto f1 = buf1.Read<float>(matId * 16u + 4u);
            lc::Var<test_shaders::MrtOut> out;
            out.color = col * b.tint * (a.scale * f0 + a.bias + f1);
            out.mask = lc::cast<float>(matId) * 0.001f;
            return out;
        };
        auto multi = compiler::CompileRaster({}, true, d3d, multiPs);
        if (multi.Interface.Bindings.size() != 6) return 11;
        if (d3d ? !compiler::ValidateDxil(multi.Dxil) : !compiler::ValidateSpirv(multi.Spirv)) return 12;
        multiRefl[d3d ? 1 : 0] = multi.Interface;

        // 3. 2D Compute shader with real [numthreads(8, 8, 1)] and RWTexture2D write.
        const compiler::RhiRWImage2D<float> outImg{0, 0, "OutImage"};
        const compiler::RhiImage2D<uint32_t> csLut{0, 1, "MaterialLut"};
        const compiler::RhiUniform<test_shaders::ParamsA> csParams{0, 2, "ParamsA"};
        lc::Kernel2D computeCs = [&]() {
            lc::set_block_size(8u, 8u, 1u);
            auto params = csParams.Load();
            auto gid = lc::dispatch_id().xy();
            auto matId = csLut.Read(gid).x;
            auto v = lc::cast<float>(matId) * params.scale + params.bias;
            outImg.Write(gid, lc::make_float4(v, 0.f, 0.f, 1.f));
        };
        auto cs = compiler::CompileCompute({}, d3d, computeCs);
        if (cs.Interface.BlockSize != std::array<uint32_t, 3>{8u, 8u, 1u}) return 13;
        if (cs.Interface.Bindings.size() != 3) return 14;
        if (d3d ? !compiler::ValidateDxil(cs.Dxil) : !compiler::ValidateSpirv(cs.Spirv)) return 15;
        csRefl[d3d ? 1 : 0] = cs.Interface;

        // 4. Complex nested switch + loop + Phi control flow.
        const compiler::RhiRWStructuredBuffer<uint32_t> cfOut{0, 0, "CfOut"};
        const compiler::RhiUniform<test_shaders::ParamsA> cfParams{0, 1, "ParamsA"};
        lc::Kernel1D controlFlowCs = [&]() {
            lc::set_block_size(32u, 1u, 1u);
            auto gid = lc::dispatch_id().x;
            auto acc = lc::def(0u);
            auto limit = lc::cast<uint32_t>(lc::max(cfParams.Load().scale, 1.f));
            lc::loop(limit, [&](lc::Var<uint32_t> i) {
                lc::switch_(i & 3u)
                    .case_(0u, [&] { acc += 3u; })
                    .case_(1u, [&] {
                        lc::if_((gid & 1u) != 0u, [&] { acc += 7u; }).else_([&] { acc += 11u; });
                    })
                    .case_(2u, [&] { acc ^= (i * 13u); })
                    .default_([&] { acc += 1u; });
            });
            cfOut.Write(gid, acc);
        };
        auto cf = compiler::CompileCompute({}, d3d, controlFlowCs);
        if (d3d ? !compiler::ValidateDxil(cf.Dxil) : !compiler::ValidateSpirv(cf.Spirv)) return 18;

        // 5. Outlined scalar lc::Callable + resource-capturing lc::Callable auto-inlined & propagated.
        const compiler::RhiByteBuffer calleeBuf{0, 0, "CalleeBuf"};
        const compiler::RhiRWStructuredBuffer<uint32_t> calleeOut{0, 1, "CalleeOut"};
        lc::Callable scalarFn = [](lc::Var<float> x, lc::Var<float> y) {
            return x * y + 2.5f;
        };
        lc::Callable resourceFn = [&](lc::Var<uint32_t> idx) {
            auto v = calleeBuf.Read<float>(idx * 4u);
            return scalarFn(v, 3.f);
        };
        lc::Kernel1D callableCs = [&]() {
            lc::set_block_size(32u, 1u, 1u);
            auto gid = lc::dispatch_id().x;
            auto res = resourceFn(gid);
            calleeOut.Write(gid, lc::as<uint32_t>(res));
        };
        auto callableStage = compiler::CompileCompute({}, d3d, callableCs);
        if (callableStage.Interface.Bindings.size() != 2) return 19;
        if (d3d ? !compiler::ValidateDxil(callableStage.Dxil) : !compiler::ValidateSpirv(callableStage.Spirv)) return 20;

        // 6. lc::Shared + lc::sync_block + Wave reduction.
        const compiler::RhiRWStructuredBuffer<uint32_t> waveOut{0, 0, "WaveOut"};
        lc::Kernel1D sharedWaveCs = [&]() {
            lc::set_block_size(64u, 1u, 1u);
            lc::Shared<uint32_t> shared{64u};
            auto tid = lc::thread_id().x;
            auto gid = lc::dispatch_id().x;
            shared[tid] = tid + 1u;
            lc::sync_block();
            auto partner = shared[63u - tid];
            auto sum = lc::warp_active_sum(partner);
            auto cnt = lc::warp_active_count_bits(partner > 16u);
            lc::if_(lc::warp_is_first_active_lane(), [&] {
                waveOut.Write(gid, sum + cnt);
            });
        };
        auto sharedWave = compiler::CompileCompute({}, d3d, sharedWaveCs);
        if (d3d ? !compiler::ValidateDxil(sharedWave.Dxil) : !compiler::ValidateSpirv(sharedWave.Spirv)) return 21;

        // 6b. Outlined/specialized Callable taking whole local ref, struct field ref, array element ref, and Shared ref.
        const compiler::RhiRWStructuredBuffer<uint32_t> refOut{0, 0, "RefOut"};
        lc::Callable addToRef = [](lc::Var<uint32_t>& dst, lc::Var<uint32_t> delta) {
            dst = dst + delta;
        };
        lc::Kernel1D refCs = [&]() {
            lc::set_block_size(32u, 1u, 1u);
            lc::Shared<uint32_t> sharedRef{32u};
            auto tid = lc::thread_id().x;
            lc::Var<uint32_t> whole = tid;
            lc::Var<test_shaders::RefBox> box;
            box.v = tid + 1u;
            lc::Local<uint32_t> arr{4u};
            arr[tid & 3u] = tid + 2u;
            sharedRef[tid] = tid + 3u;
            lc::sync_block();
            addToRef(whole, 1u);
            addToRef(box.v, 2u);
            addToRef(arr[tid & 3u], 3u);
            addToRef(sharedRef[tid], 4u);
            lc::sync_block();
            refOut.Write(tid, whole + box.v + arr[tid & 3u] + sharedRef[tid]);
        };
        auto refStage = compiler::CompileCompute({}, d3d, refCs);
        if (d3d ? !compiler::ValidateDxil(refStage.Dxil) : !compiler::ValidateSpirv(refStage.Spirv)) return 31;

        // 6c. Signed int32_t atomics on RWStructuredBuffer and Shared (FetchMin, FetchMax, CompareExchange).
        const compiler::RhiRWStructuredBuffer<int32_t> signedBuf{0, 0, "SignedAtomic"};
        lc::Kernel1D signedAtomicCs = [&]() {
            lc::set_block_size(32u, 1u, 1u);
            lc::Shared<int32_t> sMem{32u};
            auto tid = lc::thread_id().x;
            auto val = lc::cast<int32_t>(tid) - 16;
            sMem[tid] = val;
            lc::sync_block();
            auto sMin = sMem.atomic(tid).fetch_min(-5);
            auto sMax = sMem.atomic(tid).fetch_max(5);
            auto sCmp = sMem.atomic(tid).compare_exchange(-5, 7);
            auto bMin = signedBuf.FetchMin(tid, val);
            auto bMax = signedBuf.FetchMax(tid, sMin + sMax);
            auto bCmp = signedBuf.CompareExchange(tid, -5, sCmp);
            signedBuf.Write(tid, bMin + bMax + bCmp);
        };
        auto signedStage = compiler::CompileCompute({}, d3d, signedAtomicCs);
        if (d3d ? !compiler::ValidateDxil(signedStage.Dxil) : !compiler::ValidateSpirv(signedStage.Spirv)) return 32;

        // 6d. Fragment position.w, depth output, quad derivative + conditional discard + UAV write/atomic,
        // and external implicit sample + conditional discard + RWImage2D write.
        const compiler::RhiRWStructuredBuffer<uint32_t> fragUav{0, 0, "FragUav"};
        lc::RasterStageKernel<luisa::float4(test_shaders::FragIn)> depthPs = [](lc::Var<test_shaders::FragIn> in) {
            auto invW = in.position.w;
            lc::raster_set_z_depth(lc::clamp(invW * 0.5f, 0.f, 1.f));
            return lc::make_float4(invW, 0.f, 0.f, 1.f);
        };
        auto depthStage = compiler::CompileRaster({}, true, d3d, depthPs);
        if (d3d ? !compiler::ValidateDxil(depthStage.Dxil) : !compiler::ValidateSpirv(depthStage.Spirv)) return 33;

        lc::RasterStageKernel<luisa::float4(test_shaders::FragIn)> discardUavPs = [&](lc::Var<test_shaders::FragIn> in) {
            lc::if_(in.position.x < 1.f, [&] {
                lc::raster_discard();
            });
            auto dx = lc::ddx(in.position.x);
            auto dy = lc::ddy(in.position.y);
            auto prev = fragUav.FetchAdd(0u, 1u);
            fragUav.Write(1u, prev + lc::as<uint32_t>(dx + dy));
            return lc::make_float4(dx, dy, in.position.w, 1.f);
        };
        auto discardUavStage = compiler::CompileRaster({}, true, d3d, discardUavPs);
        if (d3d ? !compiler::ValidateDxil(discardUavStage.Dxil) : !compiler::ValidateSpirv(discardUavStage.Spirv)) return 34;
        if (!d3d && (SpirvHasOpcode(discardUavStage.Spirv, 5380u) ||
                     SpirvHasOpcode(discardUavStage.Spirv, 5381u) ||
                     !SpirvHasOpcode(discardUavStage.Spirv, 252u))) {
            return 35;
        }

        const compiler::RhiSampledTexture2D impTex{0, 0, "ImpTex"};
        const compiler::RhiSampler impSmp{0, 1, "ImpSmp"};
        const compiler::RhiRWImage2D<float> impOut{0, 2, "ImpOut"};
        lc::RasterStageKernel<luisa::float4(test_shaders::FragIn)> extDiscardPs = [&](lc::Var<test_shaders::FragIn> in) {
            lc::if_(in.position.y < 0.5f, [&] {
                lc::raster_discard();
            });
            auto uv = lc::make_float2(in.position.x, in.position.y);
            auto c = impTex.Sample(impSmp, uv);
            impOut.Write(lc::make_uint2(0u, 0u), c);
            return c;
        };
        auto extDiscardStage = compiler::CompileRaster({}, true, d3d, extDiscardPs);
        if (d3d ? !compiler::ValidateDxil(extDiscardStage.Dxil) : !compiler::ValidateSpirv(extDiscardStage.Spirv)) return 36;
        if (!d3d && (SpirvHasOpcode(extDiscardStage.Spirv, 5380u) ||
                     SpirvHasOpcode(extDiscardStage.Spirv, 5381u) ||
                     !SpirvHasOpcode(extDiscardStage.Spirv, 252u))) {
            return 37;
        }

        // 6e. Math parity (atan2, asinh, acosh, atanh, det4x4, inverse 2x2/3x3/4x4) and assume.
        const compiler::RhiRWStructuredBuffer<float> mathOut{0, 0, "MathOut"};
        lc::Kernel1D mathCs = [&]() {
            lc::set_block_size(32u, 1u, 1u);
            auto gid = lc::dispatch_id().x;
            auto f = lc::cast<float>(gid) * 0.01f + 0.1f;
            lc::assume(f > 0.f);
            auto h = lc::atan2(f, 0.5f) + lc::asinh(f) + lc::acosh(f + 1.5f) + lc::atanh(lc::clamp(f, -0.5f, 0.5f));
            auto m2 = lc::make_float2x2(1.f + f, 0.2f, 0.3f, 2.f);
            auto m3 = lc::make_float3x3(1.f + f, 0.1f, 0.f, 0.2f, 2.f, 0.1f, 0.f, 0.3f, 3.f);
            auto m4 = lc::make_float4x4(
                1.f + f, 0.1f, 0.f, 0.f,
                0.2f, 2.f, 0.1f, 0.f,
                0.f, 0.3f, 3.f, 0.1f,
                0.f, 0.f, 0.2f, 4.f);
            auto inv2 = lc::inverse(m2);
            auto inv3 = lc::inverse(m3);
            auto inv4 = lc::inverse(m4);
            auto det4 = lc::determinant(m4);
            mathOut.Write(gid, h + det4 + inv2[0].x + inv3[1].y + inv4[2].z);
        };
        auto mathStage = compiler::CompileCompute({}, d3d, mathCs);
        if (d3d ? !compiler::ValidateDxil(mathStage.Dxil) : !compiler::ValidateSpirv(mathStage.Spirv)) return 38;
    }

    if (!ReflectionEqual(multiRefl[0], multiRefl[1])) return 22;
    if (!ReflectionEqual(csRefl[0], csRefl[1])) return 23;

    // 7. Negative compile-time checks: VS/PS Varying mismatches and cross-stage binding conflicts.
    {
        lc::RasterStageKernel<test_shaders::VsOut()> vs = []() {
            lc::Var<test_shaders::VsOut> out;
            out.position = lc::make_float4(0.f, 0.f, 0.f, 1.f);
            out.color = lc::make_float4(1.f);
            return out;
        };
        lc::RasterStageKernel<luisa::float4(test_shaders::BadPsInWidth)> badWidth = [](lc::Var<test_shaders::BadPsInWidth> in) {
            return lc::make_float4(in.color.x, in.color.y, 0.f, 1.f);
        };
        lc::RasterStageKernel<luisa::float4(test_shaders::BadPsInInterp)> badInterp = [](lc::Var<test_shaders::BadPsInInterp> in) {
            return in.color;
        };
        lc::RasterStageKernel<luisa::float4(test_shaders::BadPsInMissing)> badMissing = [](lc::Var<test_shaders::BadPsInMissing> in) {
            return in.color + lc::make_float4(in.extra.x, in.extra.y, 0.f, 0.f);
        };
        if (!ExpectThrows([&] { (void)compiler::CompileRasterProgram(false, vs, badWidth); })) return 24;
        if (!ExpectThrows([&] { (void)compiler::CompileRasterProgram(false, vs, badInterp); })) return 25;
        if (!ExpectThrows([&] { (void)compiler::CompileRasterProgram(false, vs, badMissing); })) return 26;

        const compiler::RhiUniform<test_shaders::ParamsA> conflictVs{0, 0, "SlotA"};
        const compiler::RhiUniform<test_shaders::ParamsB> conflictPs{0, 0, "SlotB"};
        lc::RasterStageKernel<luisa::float4()> cVs = [&]() {
            auto a = conflictVs.Load();
            return lc::make_float4(a.scale, a.bias, 0.f, 1.f);
        };
        lc::RasterStageKernel<luisa::float4()> cPs = [&]() {
            return conflictPs.Load().tint;
        };
        if (!ExpectThrows([&] { (void)compiler::CompileRasterProgram(true, cVs, cPs); })) return 27;
    }

    // 8. All built-in shader programs + D3D12/Vulkan Reflection 1:1 parity.
    auto vkPrograms = compiler::CompileBuiltins(false);
    auto dxPrograms = compiler::CompileBuiltins(true);
    if (vkPrograms.size() != 14 || dxPrograms.size() != 14) return 2;
    for (size_t i = 0; i < vkPrograms.size(); ++i) {
        auto& vp = vkPrograms[i];
        auto& dp = dxPrograms[i];
        if (vp.Id != dp.Id || vp.Mode != dp.Mode) return 28;
        if (!ReflectionEqual(vp.Vertex.Interface, dp.Vertex.Interface)) return 29;
        if (!ReflectionEqual(vp.Pixel.Interface, dp.Pixel.Interface)) return 30;
        for (bool d3d : {false, true}) {
            auto& p = d3d ? dp : vp;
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
                if (d3d ? (!stage->Spirv.empty() || !compiler::ValidateDxil(stage->Dxil))
                        : (!stage->Dxil.empty() || !compiler::ValidateSpirv(stage->Spirv))) {
                    return 1;
                }
            }
        }
    }
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 3;
}
