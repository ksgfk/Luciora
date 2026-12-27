#pragma once

#include "compiler/luisa_compiler.h"

#include <luisa/dsl/raster/raster_kernel.h>
#include <luisa/dsl/syntax.h>

#include <cstddef>
#include <span>
#include <string>
#include <tuple>
#include <type_traits>

namespace luciora::compiler {
namespace detail {

template <class Tag, class KernelArg>
struct LuisaDslArgMatch : std::bool_constant<std::is_same_v<Tag, std::remove_cvref_t<KernelArg>>> {};

template <>
struct LuisaDslArgMatch<LuisaByteBufferTag, luisa::compute::ByteBuffer> : std::true_type {};

template <>
struct LuisaDslArgMatch<LuisaRWByteBufferTag, luisa::compute::ByteBuffer> : std::true_type {};

template <class HostElem, class DslElem>
struct LuisaDslArgMatch<LuisaBufferTag<HostElem>, luisa::compute::Buffer<DslElem>>
    : std::bool_constant<sizeof(HostElem) == sizeof(DslElem) &&
                         alignof(HostElem) == alignof(DslElem) &&
                         std::is_trivially_copyable_v<HostElem> &&
                         std::is_standard_layout_v<HostElem>> {};

template <class HostElem, class DslElem>
struct LuisaDslArgMatch<LuisaRWBufferTag<HostElem>, luisa::compute::Buffer<DslElem>>
    : std::bool_constant<sizeof(HostElem) == sizeof(DslElem) &&
                         alignof(HostElem) == alignof(DslElem) &&
                         std::is_trivially_copyable_v<HostElem> &&
                         std::is_standard_layout_v<HostElem>> {};

template <class T>
struct LuisaDslArgMatch<LuisaImage2DTag<T>, luisa::compute::Image<T>> : std::true_type {};

template <class T>
struct LuisaDslArgMatch<LuisaRWImage2DTag<T>, luisa::compute::Image<T>> : std::true_type {};

template <class T>
struct LuisaDslArgMatch<LuisaVolume3DTag<T>, luisa::compute::Volume<T>> : std::true_type {};

template <class T>
struct LuisaDslArgMatch<LuisaRWVolume3DTag<T>, luisa::compute::Volume<T>> : std::true_type {};

template <>
struct LuisaDslArgMatch<LuisaBindlessArrayTag, luisa::compute::BindlessArray> : std::true_type {};

template <class Sig, class ArgTuple>
struct LuisaDslTupleMatch : std::false_type {};

template <class... Tags, class... KernelArgs>
struct LuisaDslTupleMatch<LuisaRasterSignature<Tags...>, std::tuple<KernelArgs...>>
    : std::bool_constant<sizeof...(Tags) == sizeof...(KernelArgs) &&
                         (LuisaDslArgMatch<Tags, std::remove_cvref_t<KernelArgs>>::value && ...)> {};

template <class... Tags, class... KernelArgs>
struct LuisaDslTupleMatch<LuisaComputeSignature<Tags...>, std::tuple<KernelArgs...>>
    : std::bool_constant<sizeof...(Tags) == sizeof...(KernelArgs) &&
                         (LuisaDslArgMatch<Tags, std::remove_cvref_t<KernelArgs>>::value && ...)> {};

}  // namespace detail

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API bool CompileLuisaRasterFunctions(const LuisaTargetConfig& target,
                                                                         luisa::compute::Function vertex,
                                                                         luisa::compute::Function pixel,
                                                                         std::span<const LuisaParamSpec> expectedSpecs,
                                                                         LuisaCompiledArtifact& out,
                                                                         std::string& error);

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API bool CompileLuisaComputeFunction(const LuisaTargetConfig& target,
                                                                         luisa::compute::Function kernel,
                                                                         std::span<const LuisaParamSpec> expectedSpecs,
                                                                         LuisaCompiledArtifact& out,
                                                                         std::string& error);

template <class Sig, class VertRet, class MeshInput, class... VertArgs, class PixelRet, class... PixelArgs>
[[nodiscard]] bool CompileLuisaRasterKernel(
    const LuisaTargetConfig& target,
    const luisa::compute::RasterStageKernel<VertRet(MeshInput, VertArgs...)>& vert,
    const luisa::compute::RasterStageKernel<PixelRet(VertRet, PixelArgs...)>& pixel,
    LuisaCompiledArtifact& out,
    std::string& error) {
    static_assert(detail::LuisaDslTupleMatch<Sig, std::tuple<VertArgs..., PixelArgs...>>::value,
                  "LuisaRasterSignature does not match RasterStageKernel vertex + pixel parameters");
    using VertKernel = luisa::compute::RasterStageKernel<VertRet(MeshInput, VertArgs...)>;
    using PixelKernel = luisa::compute::RasterStageKernel<PixelRet(VertRet, PixelArgs...)>;
    luisa::compute::RasterKernel<VertKernel, PixelKernel> kernel{vert, pixel};
    return CompileLuisaRasterFunctions(target, kernel.vert(), kernel.pixel(), Sig::kSpecs, out, error);
}

template <class Sig, size_t Dim, class... Args>
[[nodiscard]] bool CompileLuisaComputeKernel(
    const LuisaTargetConfig& target,
    const luisa::compute::Kernel<Dim, Args...>& kernel,
    LuisaCompiledArtifact& out,
    std::string& error) {
    static_assert(detail::LuisaDslTupleMatch<Sig, std::tuple<Args...>>::value,
                  "LuisaComputeSignature does not match Kernel parameters");
    return CompileLuisaComputeFunction(target, luisa::compute::Function{kernel.function().get()},
                                       Sig::kSpecs, out, error);
}

}  // namespace luciora::compiler
