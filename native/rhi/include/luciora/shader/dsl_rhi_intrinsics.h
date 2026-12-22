#pragma once
#include <luciora/shader/xir_rhi_compiler.h>
#include <luisa/dsl/func.h>
#include <luisa/dsl/builtin.h>
#include <functional>
#include <array>

namespace luciora::compiler {
namespace lc = luisa::compute;
using Float = lc::Var<float>;
using UInt = lc::Var<uint32_t>;
using Int = lc::Var<int>;
using Real = lc::Expr<float>;
using Word = lc::Expr<uint32_t>;
constexpr uint32_t Position = 100, VertexIndex = 101, FragCoord = 102, InstanceIndex = 103, FrontFacing = 104;
struct Varying {
    uint32_t Location, Width;
    Scalar Component{Scalar::Float};
};
const lc::Type* ViewType(const Binding& binding);
struct RasterStage {
    bool Pixel{};
    std::vector<Varying> Inputs, Outputs;
    std::vector<Binding> Resources;
};
struct Intrinsics {
    lc::ExternalCallable<float(uint32_t, uint32_t)> Input{"input_f"};
    lc::ExternalCallable<uint32_t(uint32_t, uint32_t)> InputU{"input_u"};
    lc::ExternalCallable<int(uint32_t, uint32_t)> InputI{"input_i"};
    lc::ExternalCallable<void(uint32_t, uint32_t, float)> Output{"output"};
    lc::ExternalCallable<uint32_t(uint32_t)> Constant{"cbuffer"};
    lc::ExternalCallable<void(uint32_t, uint32_t, uint32_t)> StoreRawBuffer{"raw_store"};
    lc::ExternalCallable<uint32_t(uint32_t, uint32_t)> LoadRawBuffer{"raw"};
    lc::ExternalCallable<float(uint32_t, int, int, uint32_t)> LoadTex2D{"load"};
    lc::ExternalCallable<float(uint32_t, uint32_t, float, float, uint32_t)> SampleTex2D{"sample"};
    lc::ExternalCallable<float(uint32_t, uint32_t, float, float, float, uint32_t)> SampleLevelTex2D{"level"};
    lc::ExternalCallable<float(uint32_t, uint32_t, float, float, float, float)> SampleCmpTex2DArray{"compare"};
    lc::ExternalCallable<float(uint32_t, uint32_t)> LoadSubpassInput{"subpass"};
    lc::ExternalCallable<float(uint32_t, int, uint32_t)> LoadTexel{"texel"};
    std::array<UInt, 4> LoadRawBuffer4(Word page, Word address) const;
    lc::ExternalCallable<float(uint32_t, uint32_t, float, float, float, float, float, float, uint32_t)> SampleGradTex2D{"grad"};
    lc::ExternalCallable<float(float)> Ddx{"ddx"};
    lc::ExternalCallable<float(float)> Ddy{"ddy"};
    lc::ExternalCallable<void(bool)> DiscardIf{"discard"};
    Float Uniform(uint32_t word) const;
    Int Signed(uint32_t word) const;
};
Stage CompileStage(const RasterStage& stage, bool d3d, const std::function<void(const Intrinsics&)>& shader);
}  // namespace luciora::compiler
