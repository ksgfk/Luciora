#pragma once
#include <luciora/shader/xir_rhi_compiler.h>
#include <luisa/ast/attribute.h>
#include <luisa/dsl/builtin.h>
#include <luisa/dsl/func.h>
#include <luisa/dsl/raster/raster_func.h>
#include <luisa/dsl/raster/raster_interpolation.h>
#include <luisa/dsl/resource.h>
#include <luisa/dsl/stmt.h>
#include <luisa/dsl/struct.h>
#include <luisa/xir/argument.h>
#include <luisa/xir/function.h>
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace luciora::compiler {
namespace lc = luisa::compute;

using Float = lc::Var<float>;
using Float2 = lc::Var<lc::float2>;
using Float3 = lc::Var<lc::float3>;
using Float4 = lc::Var<lc::float4>;
using UInt = lc::Var<uint32_t>;
using UInt2 = lc::Var<lc::uint2>;
using UInt3 = lc::Var<lc::uint3>;
using UInt4 = lc::Var<lc::uint4>;
using Int = lc::Var<int32_t>;
using Int2 = lc::Var<lc::int2>;
using Int3 = lc::Var<lc::int3>;
using Int4 = lc::Var<lc::int4>;
using Bool = lc::Var<bool>;
using Real = lc::Expr<float>;
using Word = lc::Expr<uint32_t>;

constexpr uint32_t Position = 100, VertexIndex = 101, FragCoord = 102, InstanceIndex = 103, FrontFacing = 104;

enum class Interpolation { Linear,
                           LinearNoperspective,
                           Constant };

struct BindingKey {
    uint32_t Set{};
    uint32_t Slot{};
    friend auto operator<=>(const BindingKey&, const BindingKey&) = default;
};

struct Varying {
    uint32_t Location{}, Width{};
    Scalar Component{Scalar::Float};
    Interpolation Mode{Interpolation::Linear};
};

struct StageBinding {
    uint32_t Set{};
    uint32_t Slot{};
    std::string Name;
    bool Writable{};
    bool PushConstant{};
    uint32_t Count{1};
};

struct ResolvedStage {
    bool Compute{};
    bool Pixel{};
    bool PreciseMath{true};
    std::array<uint32_t, 3> BlockSize{1, 1, 1};
    std::vector<Varying> Inputs;
    std::vector<Varying> Outputs;
    std::vector<Binding> Resources;
    std::map<const lc::xir::Argument*, uint32_t> ArgBindings;
    std::map<BindingKey, uint32_t> ExtBindings;
    std::map<uint32_t, uint32_t> InputMemberToLocation;
    std::map<uint32_t, uint32_t> OutputMemberToLocation;
    const lc::xir::Argument* StageInputArg{};
};

struct NativeStageSpec {
    bool Compute{};
    bool Pixel{};
    bool PreciseMath{true};
    bool HasStageInput{true};
    std::vector<StageBinding> Bindings;
    std::vector<Binding> ExtraResources;
};

struct SamplerHandle {
    BindingKey Key;
    Binding Bind(std::string name, bool comparison = false, uint32_t count = 1) const;
};

struct SampledTexture2D {
    BindingKey Key;
    Binding Bind(std::string name, uint32_t count = 1) const;
    lc::Var<lc::float4> Sample(SamplerHandle sampler, lc::Expr<lc::float2> uv) const;
    lc::Var<lc::float4> SampleLevel(SamplerHandle sampler, lc::Expr<lc::float2> uv, Real lod) const;
    lc::Var<lc::float4> SampleGrad(SamplerHandle sampler, lc::Expr<lc::float2> uv, lc::Expr<lc::float2> ddx, lc::Expr<lc::float2> ddy) const;
};

struct SampledTexture2DArray {
    BindingKey Key;
    Binding Bind(std::string name, bool comparison = false, uint32_t count = 1) const;
    Float SampleCmp(SamplerHandle sampler, lc::Expr<lc::float2> uv, Real layer, Real compareValue) const;
};

struct TexelBufferHandle {
    BindingKey Key;
    Binding Bind(std::string name, Scalar component = Scalar::Float, uint32_t count = 1) const;
    lc::Var<lc::float4> Load(lc::Expr<int32_t> index) const;
};

struct SubpassInputHandle {
    BindingKey Key;
    Binding Bind(std::string name, uint32_t attachmentIndex) const;
    lc::Var<lc::float4> Load() const;
};

lc::Attribute SemanticAttribute(const char* name);
const lc::Type* ViewType(const Binding& binding);
uint32_t ScalarTypeSize(const lc::Type* type);
uint32_t LayoutTypeSize(const lc::Type* type);
uint32_t LayoutTypeAlignment(const lc::Type* type);
uint32_t LayoutMemberOffset(const lc::Type* structType, size_t memberIndex);
uint32_t LayoutElementStride(const lc::Type* type);
Scalar TypeScalar(const lc::Type* type);
uint32_t TypeWidth(const lc::Type* type);
ResolvedStage ResolveStageInterface(const NativeStageSpec& spec, const lc::xir::FunctionDefinition& entry, bool d3d);

Stage CompileComputeStage(const NativeStageSpec& spec, bool d3d, const lc::Function& kernel);
Stage CompileRasterStage(const NativeStageSpec& spec, bool d3d, const lc::Function& stage);

template <typename... Args>
Stage CompileCompute(const NativeStageSpec& spec, bool d3d, const lc::Kernel1D<Args...>& kernel) {
    return CompileComputeStage(spec, d3d, kernel.function()->function());
}

template <typename... Args>
Stage CompileCompute(const NativeStageSpec& spec, bool d3d, const lc::Kernel2D<Args...>& kernel) {
    return CompileComputeStage(spec, d3d, kernel.function()->function());
}

template <typename... Args>
Stage CompileCompute(const NativeStageSpec& spec, bool d3d, const lc::Kernel3D<Args...>& kernel) {
    return CompileComputeStage(spec, d3d, kernel.function()->function());
}

template <typename Sig>
Stage CompileRaster(const NativeStageSpec& spec, bool d3d, const lc::RasterStageKernel<Sig>& kernel) {
    return CompileRasterStage(spec, d3d, kernel.function());
}

}  // namespace luciora::compiler
