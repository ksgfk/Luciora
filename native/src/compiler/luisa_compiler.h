#pragma once

#include <luciora/platform.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace luciora::compiler {

inline constexpr uint32_t kLuisaInvalidIndex = UINT32_MAX;
inline constexpr uint32_t kLuisaCacheMagic = 0x3141534Cu;
inline constexpr uint32_t kLuisaCacheFormatVersion = 4u;

struct LuisaTargetConfig {
    bool D3D12{false};
    uint32_t MaxShaderModel{0};
    uint32_t MinWaveLanes{32};
    uint32_t MaxWaveLanes{32};
    bool SamplerAnisotropy{false};
    bool ShaderDemoteToHelperInvocation{false};
    bool ShaderFloat16{false};
    bool ShaderInt16{false};
    bool ShaderInt8{false};
    bool ShaderInt64{false};
    bool StorageBuffer16BitAccess{false};
    bool StorageBuffer8BitAccess{false};
    bool ShaderBufferInt64Atomics{false};
    bool ShaderSharedInt64Atomics{false};
    bool SubgroupBasic{false};
    bool SubgroupVote{false};
    bool SubgroupArithmetic{false};
    bool SubgroupBallot{false};
    bool SubgroupShuffle{false};
    bool DescriptorIndexing{false};
    bool WaveOps{false};
    bool VertexStoresAndAtomics{false};
    bool FragmentStoresAndAtomics{false};
    bool StorageImageWriteWithoutFormat{false};

    [[nodiscard]] LUCIORA_LUISA_ADAPTER_API uint64_t PolicyHash() const noexcept;
    friend bool operator==(const LuisaTargetConfig&, const LuisaTargetConfig&) = default;
};

enum class LuisaParamKind : uint8_t {
    Value = 0,
    ByteBuffer = 1,
    RWByteBuffer = 2,
    Buffer = 3,
    RWBuffer = 4,
    Image2D = 5,
    RWImage2D = 6,
    BindlessArray = 7,
    Volume3D = 8,
    RWVolume3D = 9,
};

enum class LuisaChannelKind : uint8_t {
    None = 0,
    Float = 1,
    Int = 2,
    Uint = 3,
};

struct LuisaByteBufferTag {};
struct LuisaRWByteBufferTag {};
struct LuisaBindlessArrayTag {};

template <class T>
struct LuisaBufferTag {
    using Element = T;
};

template <class T>
struct LuisaRWBufferTag {
    using Element = T;
};

template <class T>
struct LuisaImage2DTag {
    using Element = T;
};

template <class T>
struct LuisaRWImage2DTag {
    using Element = T;
};

template <class T>
struct LuisaVolume3DTag {
    using Element = T;
};

template <class T>
struct LuisaRWVolume3DTag {
    using Element = T;
};

template <class T>
struct LuisaChannelTraits {
    static constexpr bool kSupported = false;
    static constexpr LuisaChannelKind kKind = LuisaChannelKind::None;
};

template <>
struct LuisaChannelTraits<float> {
    static constexpr bool kSupported = true;
    static constexpr LuisaChannelKind kKind = LuisaChannelKind::Float;
};

template <>
struct LuisaChannelTraits<int32_t> {
    static constexpr bool kSupported = true;
    static constexpr LuisaChannelKind kKind = LuisaChannelKind::Int;
};

template <>
struct LuisaChannelTraits<uint32_t> {
    static constexpr bool kSupported = true;
    static constexpr LuisaChannelKind kKind = LuisaChannelKind::Uint;
};

struct LuisaParamSpec {
    LuisaParamKind Kind{LuisaParamKind::Value};
    LuisaChannelKind Channel{LuisaChannelKind::None};
    uint32_t ByteSize{0};
    uint32_t Alignment{1};
    bool Writable{false};
};

template <class Tag>
struct LuisaParamTraits {
    static_assert(std::is_trivially_copyable_v<Tag> && std::is_standard_layout_v<Tag>,
                  "Luisa value parameters must be trivially copyable standard-layout types");
    static constexpr LuisaParamSpec kSpec{
        LuisaParamKind::Value,
        LuisaChannelKind::None,
        static_cast<uint32_t>(sizeof(Tag)),
        static_cast<uint32_t>(alignof(Tag)),
        false};
};

template <>
struct LuisaParamTraits<LuisaByteBufferTag> {
    static constexpr LuisaParamSpec kSpec{LuisaParamKind::ByteBuffer, LuisaChannelKind::None, 0u, 1u, false};
};

template <>
struct LuisaParamTraits<LuisaRWByteBufferTag> {
    static constexpr LuisaParamSpec kSpec{LuisaParamKind::RWByteBuffer, LuisaChannelKind::None, 0u, 1u, true};
};

template <>
struct LuisaParamTraits<LuisaBindlessArrayTag> {
    static constexpr LuisaParamSpec kSpec{LuisaParamKind::BindlessArray, LuisaChannelKind::None, 0u, 1u, false};
};

template <class T>
struct LuisaParamTraits<LuisaBufferTag<T>> {
    static_assert(std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T>,
                  "Luisa buffer elements must be trivially copyable standard-layout types");
    static constexpr LuisaParamSpec kSpec{
        LuisaParamKind::Buffer,
        LuisaChannelKind::None,
        static_cast<uint32_t>(sizeof(T)),
        static_cast<uint32_t>(alignof(T)),
        false};
};

template <class T>
struct LuisaParamTraits<LuisaRWBufferTag<T>> {
    static_assert(std::is_trivially_copyable_v<T> && std::is_standard_layout_v<T>,
                  "Luisa buffer elements must be trivially copyable standard-layout types");
    static constexpr LuisaParamSpec kSpec{
        LuisaParamKind::RWBuffer,
        LuisaChannelKind::None,
        static_cast<uint32_t>(sizeof(T)),
        static_cast<uint32_t>(alignof(T)),
        true};
};

template <class T>
struct LuisaParamTraits<LuisaImage2DTag<T>> {
    static_assert(LuisaChannelTraits<T>::kSupported, "Luisa Image2D channel must be float, int32_t, or uint32_t");
    static constexpr LuisaParamSpec kSpec{LuisaParamKind::Image2D, LuisaChannelTraits<T>::kKind, 0u, 1u, false};
};

template <class T>
struct LuisaParamTraits<LuisaRWImage2DTag<T>> {
    static_assert(LuisaChannelTraits<T>::kSupported, "Luisa RWImage2D channel must be float, int32_t, or uint32_t");
    static constexpr LuisaParamSpec kSpec{LuisaParamKind::RWImage2D, LuisaChannelTraits<T>::kKind, 0u, 1u, true};
};

template <class T>
struct LuisaParamTraits<LuisaVolume3DTag<T>> {
    static_assert(LuisaChannelTraits<T>::kSupported, "Luisa Volume3D channel must be float, int32_t, or uint32_t");
    static constexpr LuisaParamSpec kSpec{LuisaParamKind::Volume3D, LuisaChannelTraits<T>::kKind, 0u, 1u, false};
};

template <class T>
struct LuisaParamTraits<LuisaRWVolume3DTag<T>> {
    static_assert(LuisaChannelTraits<T>::kSupported, "Luisa RWVolume3D channel must be float, int32_t, or uint32_t");
    static constexpr LuisaParamSpec kSpec{LuisaParamKind::RWVolume3D, LuisaChannelTraits<T>::kKind, 0u, 1u, true};
};

template <class... Tags>
struct LuisaRasterSignature {
    static constexpr size_t kParamCount = sizeof...(Tags);
    static constexpr std::array<LuisaParamSpec, sizeof...(Tags)> kSpecs = {LuisaParamTraits<Tags>::kSpec...};
};

template <class... Tags>
struct LuisaComputeSignature {
    static constexpr size_t kParamCount = sizeof...(Tags);
    static constexpr std::array<LuisaParamSpec, sizeof...(Tags)> kSpecs = {LuisaParamTraits<Tags>::kSpec...};
};

enum class LuisaArtifactKind : uint8_t {
    Raster = 0,
    Compute = 1,
};

enum class LuisaBindingRole : uint8_t {
    ConstantBuffer = 0,
    RawBuffer = 1,
    StructuredBuffer = 2,
    RWRawBuffer = 3,
    RWStructuredBuffer = 4,
    Texture2D = 5,
    RWTexture2D = 6,
    Texture3D = 7,
    RWTexture3D = 8,
};

struct LuisaBindingSlot {
    uint32_t BindingId{0};
    LuisaBindingRole Role{LuisaBindingRole::RawBuffer};
    uint32_t RegisterOrBinding{0};
    uint32_t SpaceOrSet{0};
    uint32_t StructStride{0};

    friend bool operator==(const LuisaBindingSlot&, const LuisaBindingSlot&) = default;
};

struct LuisaParamPlacement {
    LuisaParamKind Kind{LuisaParamKind::Value};
    LuisaChannelKind Channel{LuisaChannelKind::None};
    uint32_t GlobalByteOffset{0};
    uint32_t ByteSize{0};
    uint32_t ReadBindingId{kLuisaInvalidIndex};
    uint32_t WriteBindingId{kLuisaInvalidIndex};
    uint32_t MetadataBindingId{kLuisaInvalidIndex};
    uint32_t TrailerIndex{kLuisaInvalidIndex};
    bool PushBiasUsesElements{false};
    bool ShaderReads{false};
    bool ShaderWrites{false};

    [[nodiscard]] LUCIORA_LUISA_ADAPTER_API bool CanUseExplicitReadView() const noexcept;
    friend bool operator==(const LuisaParamPlacement&, const LuisaParamPlacement&) = default;
};

struct LuisaSpirvBufferMetadata {
    uint64_t DescriptorBiasBytes{0};
    uint64_t LogicalSizeBytes{0};
    uint64_t DeviceAddress{0};
    uint64_t TypedDescriptorIndex{0};
};
static_assert(sizeof(LuisaSpirvBufferMetadata) == 32u &&
              alignof(LuisaSpirvBufferMetadata) == alignof(uint64_t));

struct LuisaVertexInputAttr {
    uint32_t Location{0};
    LuisaChannelKind ComponentKind{LuisaChannelKind::Float};
    uint8_t ComponentCount{0};

    friend bool operator==(const LuisaVertexInputAttr&, const LuisaVertexInputAttr&) = default;
};

struct LuisaCompiledArtifact {
    LuisaArtifactKind Kind{LuisaArtifactKind::Raster};
    bool D3D12{false};
    bool HasSamplerHeap{false};
    bool GlobalIsRawBuffer{false};
    uint32_t PushConstantBytes{0};
    uint32_t GlobalBlockBytes{0};
    uint32_t TrailerOffsetBytes{0};
    uint32_t MetadataCount{0};
    uint32_t ValidationWordCount{0};
    uint32_t PushBiasWordOffset{0};
    uint32_t PushBiasWordCount{0};
    uint32_t GlobalBindingId{kLuisaInvalidIndex};
    uint32_t ConstantUboBindingId{kLuisaInvalidIndex};
    uint32_t BindlessBufferHeapSpace{kLuisaInvalidIndex};
    uint32_t BindlessTex2DHeapSpace{kLuisaInvalidIndex};
    uint32_t BindlessTex3DHeapSpace{kLuisaInvalidIndex};
    uint8_t ColorCount{0};
    std::array<uint8_t, 8> ColorNumericClasses{};
    std::array<uint32_t, 3> BlockSize{0, 0, 0};
    std::vector<LuisaBindingSlot> Group0Bindings;
    std::vector<LuisaParamPlacement> Params;
    std::vector<LuisaVertexInputAttr> VertexInputs;
    std::vector<std::byte> PrimaryCode;
    std::vector<std::byte> SecondaryCode;
    std::vector<std::byte> ConstantUboData;

    [[nodiscard]] LUCIORA_LUISA_ADAPTER_API bool ValidateLayout(std::string* error = nullptr) const;
    [[nodiscard]] LUCIORA_LUISA_ADAPTER_API bool ValidateRasterInterface(std::span<const uint8_t> colorClasses,
                                                                         std::span<const LuisaVertexInputAttr> vertexAttrs,
                                                                         std::string* error = nullptr) const;
    friend bool operator==(const LuisaCompiledArtifact&, const LuisaCompiledArtifact&) = default;
};

using LuisaCompileFn = bool (*)(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error);

template <class Sig>
struct LuisaRasterShaderDesc {
    std::string_view Id;
    LuisaCompileFn Compile{nullptr};
};

template <class Sig>
struct LuisaComputeShaderDesc {
    std::string_view Id;
    LuisaCompileFn Compile{nullptr};
};

struct LuisaCacheKey {
    std::array<uint8_t, 32> Digest{};

    friend bool operator==(const LuisaCacheKey&, const LuisaCacheKey&) = default;
};

enum class LuisaSamplerFilter : uint8_t {
    Point = 0,
    LinearPoint = 1,
    LinearLinear = 2,
    Anisotropic = 3,
};

enum class LuisaSamplerAddress : uint8_t {
    Edge = 0,
    Repeat = 1,
    Mirror = 2,
    Zero = 3,
};

struct LuisaSamplerHeapSlot {
    LuisaSamplerFilter Filter{LuisaSamplerFilter::Point};
    LuisaSamplerAddress Address{LuisaSamplerAddress::Edge};

    friend bool operator==(const LuisaSamplerHeapSlot&, const LuisaSamplerHeapSlot&) = default;
};

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaSamplerHeapSlot DecodeLuisaSamplerHeapSlot(uint32_t slot) noexcept;

struct LuisaBufferRangeRequest {
    bool D3D12{false};
    uint64_t RawOffset{0};
    uint64_t LogicalSize{0};
    uint64_t TotalBufferBytes{0};
    uint64_t ElementStride{0};
    uint64_t D3D12StructStride{0};
    uint64_t StorageOffsetAlignment{1};
    uint64_t MaxStorageBufferRange{0};
};

struct LuisaBufferRangePlan {
    uint64_t BoundOffset{0};
    uint64_t BoundSize{0};
    uint64_t BiasBytes{0};
    uint64_t LogicalSize{0};
    uint32_t D3D12Stride{0};
};

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API bool PlanLuisaBufferBindingRange(
    const LuisaBufferRangeRequest& request,
    LuisaBufferRangePlan& out,
    std::string* error = nullptr);

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaCacheKey ComputeLuisaCacheKey(std::string_view shaderId,
                                                                           const LuisaTargetConfig& target,
                                                                           uint64_t extraSalt = 0);
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API std::string FormatLuisaCacheKeyHex(const LuisaCacheKey& key);
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API bool SerializeLuisaArtifact(const LuisaCacheKey& key,
                                                                    const LuisaCompiledArtifact& artifact,
                                                                    std::vector<std::byte>& bytes);
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API bool DeserializeLuisaArtifact(std::span<const std::byte> bytes,
                                                                      const LuisaCacheKey& expectedKey,
                                                                      LuisaCompiledArtifact& out,
                                                                      std::string* error = nullptr);
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API bool LoadLuisaArtifactFromDisk(std::string_view cacheDir,
                                                                       const LuisaCacheKey& key,
                                                                       LuisaCompiledArtifact& out,
                                                                       std::string* error = nullptr);
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API bool SaveLuisaArtifactToDisk(std::string_view cacheDir,
                                                                     const LuisaCacheKey& key,
                                                                     const LuisaCompiledArtifact& artifact,
                                                                     std::string* error = nullptr);

enum class LuisaLogLevel : uint8_t {
    Verbose = 0,
    Info = 1,
    Warn = 2,
    Error = 3,
};

LUCIORA_LUISA_ADAPTER_API void SetLuisaLogLevel(LuisaLogLevel minLevel) noexcept;

}  // namespace luciora::compiler
