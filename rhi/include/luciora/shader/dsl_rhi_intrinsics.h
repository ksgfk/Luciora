#pragma once
#include <luciora/shader/rhi_shader_abi.h>
#include <luisa/ast/attribute.h>
#include <luisa/dsl/builtin.h>
#include <luisa/dsl/func.h>
#include <luisa/dsl/raster/raster_func.h>
#include <luisa/dsl/raster/raster_interpolation.h>
#include <luisa/dsl/resource.h>
#include <luisa/dsl/stmt.h>
#include <luisa/dsl/struct.h>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <type_traits>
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

namespace detail {
const lc::Expression* UniformReadExpr(uint64_t token, const lc::Type* elemType, uint32_t bytes);
const lc::Expression* ByteBufferReadExpr(uint64_t token, const lc::Expression* byteOffset, const lc::Type* elemType, bool isVolatile);
void ByteBufferWriteExpr(uint64_t token, const lc::Expression* byteOffset, const lc::Expression* value, bool isVolatile);
const lc::Expression* ByteBufferSizeExpr(uint64_t token);
const lc::Expression* StructuredBufferReadExpr(uint64_t token, const lc::Type* elemType, const lc::Expression* index, bool isVolatile);
void StructuredBufferWriteExpr(uint64_t token, const lc::Type* elemType, const lc::Expression* index, const lc::Expression* value, bool isVolatile);
const lc::Expression* StructuredBufferSizeExpr(uint64_t token, const lc::Type* elemType);
const lc::Expression* StructuredBufferAtomicExpr(uint64_t token, const lc::Type* elemType, lc::CallOp op,
                                                 const lc::Expression* index, std::span<const lc::Expression* const> operands);
const lc::Expression* Image2DReadExpr(uint64_t token, const lc::Type* elemType, const lc::Expression* coord);
void Image2DWriteExpr(uint64_t token, const lc::Type* elemType, const lc::Expression* coord, const lc::Expression* value);
const lc::Expression* Image2DSizeExpr(uint64_t token, const lc::Type* elemType);
const lc::Expression* Sample2DExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* u, const lc::Expression* v);
const lc::Expression* Sample2DLevelExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* u, const lc::Expression* v, const lc::Expression* lod);
const lc::Expression* Sample2DGradExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* u, const lc::Expression* v,
                                       const lc::Expression* ddxX, const lc::Expression* ddxY, const lc::Expression* ddyX, const lc::Expression* ddyY);
const lc::Expression* Sample2DCmpExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* u, const lc::Expression* v,
                                      const lc::Expression* layer, const lc::Expression* compareValue);
const lc::Expression* SampleCubeExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* dx, const lc::Expression* dy, const lc::Expression* dz);
const lc::Expression* SampleCubeLevelExpr(uint64_t texToken, Scalar texComp, uint64_t smpToken, const lc::Expression* dx, const lc::Expression* dy, const lc::Expression* dz,
                                          const lc::Expression* lod);
const lc::Expression* LoadTexelExpr(uint64_t token, Scalar component, const lc::Expression* index);
const lc::Expression* LoadSubpassExpr(uint64_t token, Scalar component);
}  // namespace detail

uint64_t RegisterRhiBinding(const Binding& binding);
std::optional<Binding> LookupRhiBinding(uint64_t token);
lc::Attribute SemanticAttribute(const char* name);
const lc::Type* ViewType(const Binding& binding);
uint32_t ScalarTypeSize(const lc::Type* type);
uint32_t LayoutTypeSize(const lc::Type* type);
uint32_t LayoutTypeAlignment(const lc::Type* type);
uint32_t LayoutMemberOffset(const lc::Type* structType, size_t memberIndex);
uint32_t LayoutElementStride(const lc::Type* type);
Scalar TypeScalar(const lc::Type* type);
uint32_t TypeWidth(const lc::Type* type);
uint32_t AlignedConstantBytes(const lc::Type* type);

struct RhiResourceHandle {
    uint32_t Set{};
    uint32_t Slot{};
    std::string Name;
    Binding Desc{};
    uint64_t Token{};

    [[nodiscard]] const Binding& GetBinding() const noexcept;
    [[nodiscard]] BindingKey Key() const noexcept;

protected:
    explicit RhiResourceHandle(Binding desc);
};

template <typename T>
struct RhiUniform : RhiResourceHandle {
    RhiUniform(uint32_t set, uint32_t slot, std::string name)
        : RhiResourceHandle(Binding{
              .Name = std::move(name),
              .Kind = Resource::Uniform,
              .Set = set,
              .Slot = slot,
              .Count = 1,
              .Bytes = AlignedConstantBytes(lc::Type::of<T>())}) {}

    [[nodiscard]] lc::Var<T> Load() const {
        return lc::def<T>(detail::UniformReadExpr(Token, lc::Type::of<T>(), Desc.Bytes));
    }
    [[nodiscard]] lc::Var<T> operator()() const { return Load(); }
};

template <typename T>
struct RhiPushConstant : RhiResourceHandle {
    RhiPushConstant(uint32_t set, uint32_t slot, std::string name)
        : RhiResourceHandle(Binding{
              .Name = std::move(name),
              .Kind = Resource::Push,
              .Set = set,
              .Slot = slot,
              .Count = 1,
              .Bytes = AlignedConstantBytes(lc::Type::of<T>())}) {}

    [[nodiscard]] lc::Var<T> Load() const {
        return lc::def<T>(detail::UniformReadExpr(Token, lc::Type::of<T>(), Desc.Bytes));
    }
    [[nodiscard]] lc::Var<T> operator()() const { return Load(); }
};

struct RhiByteBuffer : RhiResourceHandle {
    RhiByteBuffer(uint32_t set, uint32_t slot, std::string name);

    template <typename T>
    [[nodiscard]] lc::Var<T> Read(Word byteOffset) const {
        return lc::def<T>(detail::ByteBufferReadExpr(Token, byteOffset.expression(), lc::Type::of<T>(), false));
    }
    template <typename T>
    [[nodiscard]] lc::Var<T> VolatileRead(Word byteOffset) const {
        return lc::def<T>(detail::ByteBufferReadExpr(Token, byteOffset.expression(), lc::Type::of<T>(), true));
    }
    [[nodiscard]] UInt SizeBytes() const;
};

struct RhiRWByteBuffer : RhiResourceHandle {
    RhiRWByteBuffer(uint32_t set, uint32_t slot, std::string name);

    template <typename T>
    [[nodiscard]] lc::Var<T> Read(Word byteOffset) const {
        return lc::def<T>(detail::ByteBufferReadExpr(Token, byteOffset.expression(), lc::Type::of<T>(), false));
    }
    template <typename T>
    [[nodiscard]] lc::Var<T> VolatileRead(Word byteOffset) const {
        return lc::def<T>(detail::ByteBufferReadExpr(Token, byteOffset.expression(), lc::Type::of<T>(), true));
    }
    template <typename T>
    void Write(Word byteOffset, lc::Expr<T> value) const {
        detail::ByteBufferWriteExpr(Token, byteOffset.expression(), value.expression(), false);
    }
    template <typename T>
    void VolatileWrite(Word byteOffset, lc::Expr<T> value) const {
        detail::ByteBufferWriteExpr(Token, byteOffset.expression(), value.expression(), true);
    }
    [[nodiscard]] UInt SizeBytes() const;
};

template <typename T>
struct RhiStructuredBuffer : RhiResourceHandle {
    RhiStructuredBuffer(uint32_t set, uint32_t slot, std::string name)
        : RhiResourceHandle(Binding{
              .Name = std::move(name),
              .Kind = Resource::Raw,
              .Set = set,
              .Slot = slot,
              .Count = 1,
              .Writable = false,
              .ElementStride = LayoutTypeSize(lc::Type::of<T>())}) {}

    [[nodiscard]] lc::Var<T> Read(Word index) const {
        return lc::def<T>(detail::StructuredBufferReadExpr(Token, lc::Type::of<T>(), index.expression(), false));
    }
    [[nodiscard]] lc::Var<T> VolatileRead(Word index) const {
        return lc::def<T>(detail::StructuredBufferReadExpr(Token, lc::Type::of<T>(), index.expression(), true));
    }
    [[nodiscard]] UInt Size() const {
        return lc::def<uint32_t>(detail::StructuredBufferSizeExpr(Token, lc::Type::of<T>()));
    }
};

template <typename T>
struct RhiRWStructuredBuffer : RhiResourceHandle {
    RhiRWStructuredBuffer(uint32_t set, uint32_t slot, std::string name)
        : RhiResourceHandle(Binding{
              .Name = std::move(name),
              .Kind = Resource::Raw,
              .Set = set,
              .Slot = slot,
              .Count = 1,
              .Writable = true,
              .ElementStride = LayoutTypeSize(lc::Type::of<T>())}) {}

    [[nodiscard]] lc::Var<T> Read(Word index) const {
        return lc::def<T>(detail::StructuredBufferReadExpr(Token, lc::Type::of<T>(), index.expression(), false));
    }
    [[nodiscard]] lc::Var<T> VolatileRead(Word index) const {
        return lc::def<T>(detail::StructuredBufferReadExpr(Token, lc::Type::of<T>(), index.expression(), true));
    }
    void Write(Word index, lc::Expr<T> value) const {
        detail::StructuredBufferWriteExpr(Token, lc::Type::of<T>(), index.expression(), value.expression(), false);
    }
    void VolatileWrite(Word index, lc::Expr<T> value) const {
        detail::StructuredBufferWriteExpr(Token, lc::Type::of<T>(), index.expression(), value.expression(), true);
    }
    [[nodiscard]] UInt Size() const {
        return lc::def<uint32_t>(detail::StructuredBufferSizeExpr(Token, lc::Type::of<T>()));
    }
    [[nodiscard]] lc::Var<T> FetchAdd(Word index, lc::Expr<T> value) const {
        const lc::Expression* ops[]{value.expression()};
        return lc::def<T>(detail::StructuredBufferAtomicExpr(Token, lc::Type::of<T>(), lc::CallOp::ATOMIC_FETCH_ADD, index.expression(), ops));
    }
    [[nodiscard]] lc::Var<T> FetchSub(Word index, lc::Expr<T> value) const {
        const lc::Expression* ops[]{value.expression()};
        return lc::def<T>(detail::StructuredBufferAtomicExpr(Token, lc::Type::of<T>(), lc::CallOp::ATOMIC_FETCH_SUB, index.expression(), ops));
    }
    [[nodiscard]] lc::Var<T> FetchAnd(Word index, lc::Expr<T> value) const {
        const lc::Expression* ops[]{value.expression()};
        return lc::def<T>(detail::StructuredBufferAtomicExpr(Token, lc::Type::of<T>(), lc::CallOp::ATOMIC_FETCH_AND, index.expression(), ops));
    }
    [[nodiscard]] lc::Var<T> FetchOr(Word index, lc::Expr<T> value) const {
        const lc::Expression* ops[]{value.expression()};
        return lc::def<T>(detail::StructuredBufferAtomicExpr(Token, lc::Type::of<T>(), lc::CallOp::ATOMIC_FETCH_OR, index.expression(), ops));
    }
    [[nodiscard]] lc::Var<T> FetchXor(Word index, lc::Expr<T> value) const {
        const lc::Expression* ops[]{value.expression()};
        return lc::def<T>(detail::StructuredBufferAtomicExpr(Token, lc::Type::of<T>(), lc::CallOp::ATOMIC_FETCH_XOR, index.expression(), ops));
    }
    [[nodiscard]] lc::Var<T> FetchMin(Word index, lc::Expr<T> value) const {
        const lc::Expression* ops[]{value.expression()};
        return lc::def<T>(detail::StructuredBufferAtomicExpr(Token, lc::Type::of<T>(), lc::CallOp::ATOMIC_FETCH_MIN, index.expression(), ops));
    }
    [[nodiscard]] lc::Var<T> FetchMax(Word index, lc::Expr<T> value) const {
        const lc::Expression* ops[]{value.expression()};
        return lc::def<T>(detail::StructuredBufferAtomicExpr(Token, lc::Type::of<T>(), lc::CallOp::ATOMIC_FETCH_MAX, index.expression(), ops));
    }
    [[nodiscard]] lc::Var<T> Exchange(Word index, lc::Expr<T> desired) const {
        const lc::Expression* ops[]{desired.expression()};
        return lc::def<T>(detail::StructuredBufferAtomicExpr(Token, lc::Type::of<T>(), lc::CallOp::ATOMIC_EXCHANGE, index.expression(), ops));
    }
    [[nodiscard]] lc::Var<T> CompareExchange(Word index, lc::Expr<T> expected, lc::Expr<T> desired) const {
        const lc::Expression* ops[]{expected.expression(), desired.expression()};
        return lc::def<T>(detail::StructuredBufferAtomicExpr(Token, lc::Type::of<T>(), lc::CallOp::ATOMIC_COMPARE_EXCHANGE, index.expression(), ops));
    }
};

struct RhiTexelBuffer : RhiResourceHandle {
    RhiTexelBuffer(uint32_t set, uint32_t slot, std::string name, Scalar component = Scalar::Float);
    [[nodiscard]] Float4 Load(lc::Expr<int32_t> index) const;
};

template <typename T>
struct RhiImage2D : RhiResourceHandle {
    RhiImage2D(uint32_t set, uint32_t slot, std::string name)
        : RhiResourceHandle(Binding{
              .Name = std::move(name),
              .Kind = Resource::Texture,
              .Set = set,
              .Slot = slot,
              .Count = 1,
              .Shape = ImageShape::Plane,
              .Writable = false,
              .UnsignedImage = std::is_same_v<T, uint32_t>,
              .Component = TypeScalar(lc::Type::of<T>())}) {}

    [[nodiscard]] lc::Var<lc::Vector<T, 4>> Read(lc::Expr<lc::uint2> coord) const {
        return lc::def<lc::Vector<T, 4>>(detail::Image2DReadExpr(Token, lc::Type::of<T>(), coord.expression()));
    }
    [[nodiscard]] UInt2 Size() const {
        return lc::def<lc::uint2>(detail::Image2DSizeExpr(Token, lc::Type::of<T>()));
    }
};

template <typename T>
struct RhiRWImage2D : RhiResourceHandle {
    RhiRWImage2D(uint32_t set, uint32_t slot, std::string name)
        : RhiResourceHandle(Binding{
              .Name = std::move(name),
              .Kind = Resource::Texture,
              .Set = set,
              .Slot = slot,
              .Count = 1,
              .Shape = ImageShape::Plane,
              .Writable = true,
              .UnsignedImage = std::is_same_v<T, uint32_t>,
              .Component = TypeScalar(lc::Type::of<T>())}) {}

    [[nodiscard]] lc::Var<lc::Vector<T, 4>> Read(lc::Expr<lc::uint2> coord) const {
        return lc::def<lc::Vector<T, 4>>(detail::Image2DReadExpr(Token, lc::Type::of<T>(), coord.expression()));
    }
    void Write(lc::Expr<lc::uint2> coord, lc::Expr<lc::Vector<T, 4>> value) const {
        detail::Image2DWriteExpr(Token, lc::Type::of<T>(), coord.expression(), value.expression());
    }
    [[nodiscard]] UInt2 Size() const {
        return lc::def<lc::uint2>(detail::Image2DSizeExpr(Token, lc::Type::of<T>()));
    }
};

struct RhiSampler : RhiResourceHandle {
    RhiSampler(uint32_t set, uint32_t slot, std::string name);
};

struct RhiComparisonSampler : RhiResourceHandle {
    RhiComparisonSampler(uint32_t set, uint32_t slot, std::string name);
};

struct RhiSampledTexture2D : RhiResourceHandle {
    RhiSampledTexture2D(uint32_t set, uint32_t slot, std::string name, Scalar component = Scalar::Float);
    [[nodiscard]] Float4 Sample(const RhiSampler& sampler, lc::Expr<lc::float2> uv) const;
    [[nodiscard]] Float4 SampleLevel(const RhiSampler& sampler, lc::Expr<lc::float2> uv, Real lod) const;
    [[nodiscard]] Float4 SampleGrad(const RhiSampler& sampler, lc::Expr<lc::float2> uv, lc::Expr<lc::float2> ddx, lc::Expr<lc::float2> ddy) const;
};

struct RhiSampledTexture2DArray : RhiResourceHandle {
    RhiSampledTexture2DArray(uint32_t set, uint32_t slot, std::string name, bool comparison = false, Scalar component = Scalar::Float);
    [[nodiscard]] Float SampleCmp(const RhiComparisonSampler& sampler, lc::Expr<lc::float2> uv, Real layer, Real compareValue) const;
};

struct RhiSampledTextureCube : RhiResourceHandle {
    RhiSampledTextureCube(uint32_t set, uint32_t slot, std::string name, Scalar component = Scalar::Float);
    [[nodiscard]] Float4 Sample(const RhiSampler& sampler, lc::Expr<lc::float3> dir) const;
    [[nodiscard]] Float4 SampleLevel(const RhiSampler& sampler, lc::Expr<lc::float3> dir, Real lod) const;
};

struct RhiSubpassInput : RhiResourceHandle {
    RhiSubpassInput(uint32_t set, uint32_t slot, std::string name, uint32_t attachmentIndex, Scalar component = Scalar::Float);
    [[nodiscard]] Float4 Load() const;
};

struct RhiStageOptions {
    bool PreciseMath{true};
    std::vector<Binding> ReservedBindings;

    RhiStageOptions& Reserve(const RhiResourceHandle& handle);
};

struct RhiRasterProgram {
    Stage Vertex;
    Stage Pixel;
};

Stage CompileComputeStage(const RhiStageOptions& options, bool d3d, const lc::Function& kernel);
Stage CompileRasterStage(const RhiStageOptions& options, bool pixel, bool d3d, const lc::Function& stage);
RhiRasterProgram CompileRasterStagePair(
    bool d3d,
    const RhiStageOptions& vsOptions,
    const lc::Function& vsStage,
    const RhiStageOptions& psOptions,
    const lc::Function& psStage);

template <typename... Args>
Stage CompileCompute(const RhiStageOptions& options, bool d3d, const lc::Kernel1D<Args...>& kernel) {
    static_assert(sizeof...(Args) == 0 || std::is_same_v<std::tuple<Args...>, std::tuple<void()>>,
                  "Compute kernels must use void() signature and capture RHI resource handles");
    return CompileComputeStage(options, d3d, kernel.function()->function());
}

template <typename... Args>
Stage CompileCompute(const RhiStageOptions& options, bool d3d, const lc::Kernel2D<Args...>& kernel) {
    static_assert(sizeof...(Args) == 0 || std::is_same_v<std::tuple<Args...>, std::tuple<void()>>,
                  "Compute kernels must use void() signature and capture RHI resource handles");
    return CompileComputeStage(options, d3d, kernel.function()->function());
}

template <typename... Args>
Stage CompileCompute(const RhiStageOptions& options, bool d3d, const lc::Kernel3D<Args...>& kernel) {
    static_assert(sizeof...(Args) == 0 || std::is_same_v<std::tuple<Args...>, std::tuple<void()>>,
                  "Compute kernels must use void() signature and capture RHI resource handles");
    return CompileComputeStage(options, d3d, kernel.function()->function());
}

template <typename Sig>
Stage CompileRaster(const RhiStageOptions& options, bool pixel, bool d3d, const lc::RasterStageKernel<Sig>& stage) {
    return CompileRasterStage(options, pixel, d3d, stage.function());
}

template <typename VsSig, typename PsSig>
RhiRasterProgram CompileRasterProgram(
    bool d3d,
    const lc::RasterStageKernel<VsSig>& vs,
    const lc::RasterStageKernel<PsSig>& ps,
    const RhiStageOptions& vsOptions = {},
    const RhiStageOptions& psOptions = {}) {
    return CompileRasterStagePair(d3d, vsOptions, vs.function(), psOptions, ps.function());
}

}  // namespace luciora::compiler
