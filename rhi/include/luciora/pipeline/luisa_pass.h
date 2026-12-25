#pragma once

#include <luciora/shader/luisa_program.h>

#include <radray/inline_vector.h>
#include <radray/runtime/rdg.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace luciora {

struct LuisaBufferInput {
    radray::RDGBufferHandle Buffer{};
    uint64_t Offset{0};
    uint64_t Size{radray::gpu::BufferRange::All()};
};

struct LuisaTextureInput {
    radray::RDGTextureHandle Texture{};
    radray::RDGTextureViewDescriptor View{
        .Dim = radray::gpu::TextureDimension::Dim2D,
        .Range = radray::gpu::SubresourceRange::AllSub(),
        .Usage = radray::gpu::TextureViewUsage::Resource};
    uint32_t MaxAnisotropy{1};
    radray::gpu::TextureView* ExplicitReadView{nullptr};
};

struct LuisaGlobalAllocation {
    radray::RDGBufferHandle Buffer{};
    uint64_t Stride{0};
    uint32_t Count{0};

    [[nodiscard]] constexpr bool IsValid() const noexcept { return Buffer.IsValid() && Stride > 0u && Count > 0u; }
};

struct LuisaTarget {
    radray::RDGTextureHandle Texture{};
    radray::gpu::LoadAction Load{radray::gpu::LoadAction::Load};
    radray::gpu::StoreAction Store{radray::gpu::StoreAction::Store};
    radray::gpu::ColorClearValue Clear{};
    radray::RDGAttachmentSlice Slice{};
    std::optional<radray::gpu::BlendState> Blend{};
};

struct LuisaArgSlot {
    compiler::LuisaParamKind Kind{compiler::LuisaParamKind::Value};
    uint32_t ValueOffset{0};
    uint32_t ValueBytes{0};
    LuisaBufferInput Buffer{};
    LuisaTextureInput Texture{};
};

struct LuisaBoundArgs {
    LuisaProgramObject* Program{nullptr};
    radray::vector<LuisaArgSlot> Slots;
    radray::vector<radray::byte> ValueBytes;
};

struct LuisaPreparedBinding {
    radray::gpu::ShaderParameterSet* Group0{nullptr};
    radray::gpu::ShaderParameterSet* Group1{nullptr};
    std::array<uint32_t, 32> PushWords{};
    uint32_t PushBytes{0};
};

namespace detail {

template <class Tag, class Arg>
struct LuisaHostArgMatch : std::bool_constant<std::is_same_v<Tag, std::remove_cvref_t<Arg>>> {};

template <class Arg>
struct LuisaHostArgMatch<compiler::LuisaByteBufferTag, Arg>
    : std::bool_constant<std::is_same_v<std::remove_cvref_t<Arg>, LuisaBufferInput>> {};

template <class Arg>
struct LuisaHostArgMatch<compiler::LuisaRWByteBufferTag, Arg>
    : std::bool_constant<std::is_same_v<std::remove_cvref_t<Arg>, LuisaBufferInput>> {};

template <class T, class Arg>
struct LuisaHostArgMatch<compiler::LuisaBufferTag<T>, Arg>
    : std::bool_constant<std::is_same_v<std::remove_cvref_t<Arg>, LuisaBufferInput>> {};

template <class T, class Arg>
struct LuisaHostArgMatch<compiler::LuisaRWBufferTag<T>, Arg>
    : std::bool_constant<std::is_same_v<std::remove_cvref_t<Arg>, LuisaBufferInput>> {};

template <class T, class Arg>
struct LuisaHostArgMatch<compiler::LuisaImage2DTag<T>, Arg>
    : std::bool_constant<std::is_same_v<std::remove_cvref_t<Arg>, LuisaTextureInput>> {};

template <class T, class Arg>
struct LuisaHostArgMatch<compiler::LuisaRWImage2DTag<T>, Arg>
    : std::bool_constant<std::is_same_v<std::remove_cvref_t<Arg>, LuisaTextureInput>> {};

template <class Sig, class ArgTuple>
struct LuisaHostSignatureMatch : std::false_type {};

template <class... Tags, class... Args>
struct LuisaHostSignatureMatch<compiler::LuisaRasterSignature<Tags...>, std::tuple<Args...>>
    : std::bool_constant<sizeof...(Tags) == sizeof...(Args) &&
                         (LuisaHostArgMatch<Tags, std::remove_cvref_t<Args>>::value && ...)> {};

template <class... Tags, class... Args>
struct LuisaHostSignatureMatch<compiler::LuisaComputeSignature<Tags...>, std::tuple<Args...>>
    : std::bool_constant<sizeof...(Tags) == sizeof...(Args) &&
                         (LuisaHostArgMatch<Tags, std::remove_cvref_t<Args>>::value && ...)> {};

template <class Tag, class Arg>
void AppendLuisaArg(LuisaBoundArgs& out, const Arg& arg) {
    constexpr auto kSpec = compiler::LuisaParamTraits<Tag>::kSpec;
    LuisaArgSlot slot{};
    slot.Kind = kSpec.Kind;
    if constexpr (kSpec.Kind == compiler::LuisaParamKind::Value) {
        slot.ValueOffset = static_cast<uint32_t>(out.ValueBytes.size());
        slot.ValueBytes = static_cast<uint32_t>(sizeof(Tag));
        out.ValueBytes.resize(out.ValueBytes.size() + sizeof(Tag));
        std::memcpy(out.ValueBytes.data() + slot.ValueOffset, &arg, sizeof(Tag));
    } else if constexpr (kSpec.Kind == compiler::LuisaParamKind::Image2D ||
                         kSpec.Kind == compiler::LuisaParamKind::RWImage2D) {
        slot.Texture = arg;
    } else {
        slot.Buffer = arg;
    }
    out.Slots.push_back(slot);
}

template <class... Tags, class... Args>
LuisaBoundArgs PackLuisaArgs(LuisaProgramObject* program, std::tuple<Tags...>*, const Args&... args) {
    LuisaBoundArgs bound{};
    bound.Program = program;
    (AppendLuisaArg<Tags>(bound, args), ...);
    return bound;
}

template <class Sig>
struct LuisaSignatureTagTuple;

template <class... Tags>
struct LuisaSignatureTagTuple<compiler::LuisaRasterSignature<Tags...>> {
    using Type = std::tuple<Tags...>;
};

template <class... Tags>
struct LuisaSignatureTagTuple<compiler::LuisaComputeSignature<Tags...>> {
    using Type = std::tuple<Tags...>;
};

}  // namespace detail

template <class Sig, class... Args>
[[nodiscard]] LuisaBoundArgs BindLuisaArgs(const LuisaRasterProgram<Sig>& program, const Args&... args) {
    static_assert(detail::LuisaHostSignatureMatch<Sig, std::tuple<std::remove_cvref_t<Args>...>>::value,
                  "Arguments passed to BindLuisaArgs do not match LuisaRasterProgram signature");
    using TagTuple = typename detail::LuisaSignatureTagTuple<Sig>::Type;
    return detail::PackLuisaArgs(program.Object(), static_cast<TagTuple*>(nullptr), args...);
}

template <class Sig, class... Args>
[[nodiscard]] LuisaBoundArgs BindLuisaArgs(const LuisaComputeProgram<Sig>& program, const Args&... args) {
    static_assert(detail::LuisaHostSignatureMatch<Sig, std::tuple<std::remove_cvref_t<Args>...>>::value,
                  "Arguments passed to BindLuisaArgs do not match LuisaComputeProgram signature");
    using TagTuple = typename detail::LuisaSignatureTagTuple<Sig>::Type;
    return detail::PackLuisaArgs(program.Object(), static_cast<TagTuple*>(nullptr), args...);
}

[[nodiscard]] LuisaGlobalAllocation AllocateLuisaGlobalBuffer(
    radray::RDGBuilder& graph,
    const LuisaProgramObject& program,
    uint32_t count = 1u);

void DeclareLuisaRasterResources(
    radray::RDGRasterPassBuilder& builder,
    const LuisaBoundArgs& args,
    const LuisaGlobalAllocation& globals);

void DeclareLuisaTiledResources(
    radray::RDGTiledStageBuilder& builder,
    const LuisaBoundArgs& args,
    const LuisaGlobalAllocation& globals);

void DeclareLuisaComputeResources(
    radray::RDGComputePassBuilder& builder,
    const LuisaBoundArgs& args,
    const LuisaGlobalAllocation& globals);

[[nodiscard]] bool PrepareLuisaBinding(
    radray::RDGPrepareContext& ctx,
    const LuisaBoundArgs& args,
    const LuisaGlobalAllocation& globals,
    uint32_t globalSlotIndex,
    LuisaPreparedBinding& out,
    std::array<uint32_t, 4> basePush = {0u, 0u, 0u, 0u}) noexcept;

[[nodiscard]] bool BindPreparedLuisa(
    radray::gpu::CommandEncoder& encoder,
    const LuisaPreparedBinding& prepared) noexcept;

[[nodiscard]] bool AddLuisaFullscreenPass(
    radray::RDGBuilder& graph,
    std::string_view name,
    LuisaBoundArgs args,
    radray::Rect area,
    std::span<const LuisaTarget> colors,
    const LuisaTarget* depth = nullptr,
    std::array<uint32_t, 4> pushConstants = {0u, 0u, 0u, 0u});

[[nodiscard]] bool AddLuisaComputePass(
    radray::RDGBuilder& graph,
    std::string_view name,
    LuisaBoundArgs args,
    uint32_t threadsX,
    uint32_t threadsY = 1u,
    uint32_t threadsZ = 1u,
    uint32_t kernelId = 0u);

}  // namespace luciora
