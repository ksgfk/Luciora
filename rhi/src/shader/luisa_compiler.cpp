#include <luciora/shader/luisa_compiler.h>

#include <luciora/build_info.h>
#include <luciora/platform.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <numeric>
#include <system_error>

#if defined(LUCIORA_PLATFORM_WINDOWS)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <unistd.h>
#endif

namespace luciora::compiler {
namespace {

constexpr uint64_t kFnvOffsetBasis = 1469598103934665603ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;
constexpr uint32_t kMaxSerializedBindings = 128u;
constexpr uint32_t kMaxSerializedParams = 128u;
constexpr uint32_t kMaxSerializedVertexInputs = 16u;
constexpr uint32_t kMaxSerializedCodeBytes = 32u << 20;
constexpr uint32_t kMaxSerializedUboBytes = 1u << 20;
constexpr size_t kCacheHeaderBytes = 80u;

void FnvByte(uint64_t& state, uint8_t value) noexcept {
    state ^= static_cast<uint64_t>(value);
    state *= kFnvPrime;
}

void FnvU32(uint64_t& state, uint32_t value) noexcept {
    for (uint32_t i = 0; i < 4u; ++i) {
        FnvByte(state, static_cast<uint8_t>((value >> (8u * i)) & 0xffu));
    }
}

void FnvBool(uint64_t& state, bool value) noexcept {
    FnvByte(state, value ? 1u : 0u);
}

std::array<uint8_t, 32> Sha256(std::span<const std::byte> bytes) noexcept {
    constexpr std::array<uint32_t, 64> kRoundConstants{
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
    std::array<uint32_t, 8> hash{
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    const auto compress = [&](const std::byte* block) noexcept {
        std::array<uint32_t, 64> w{};
        for (size_t i = 0; i < 16; ++i) {
            w[i] = (std::to_integer<uint32_t>(block[4 * i]) << 24u) |
                   (std::to_integer<uint32_t>(block[4 * i + 1]) << 16u) |
                   (std::to_integer<uint32_t>(block[4 * i + 2]) << 8u) |
                   std::to_integer<uint32_t>(block[4 * i + 3]);
        }
        for (size_t i = 16; i < 64; ++i) {
            const uint32_t x = w[i - 15];
            const uint32_t y = w[i - 2];
            w[i] = w[i - 16] + (std::rotr(x, 7) ^ std::rotr(x, 18) ^ (x >> 3u)) +
                   w[i - 7] + (std::rotr(y, 17) ^ std::rotr(y, 19) ^ (y >> 10u));
        }
        auto [a, b, c, d, e, f, g, h] = hash;
        for (size_t i = 0; i < 64; ++i) {
            const uint32_t t = h + (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) +
                               ((e & f) ^ (~e & g)) + kRoundConstants[i] + w[i];
            const uint32_t u = (std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22)) +
                               ((a & b) ^ (a & c) ^ (b & c));
            h = g;
            g = f;
            f = e;
            e = d + t;
            d = c;
            c = b;
            b = a;
            a = t + u;
        }
        const std::array<uint32_t, 8> delta{a, b, c, d, e, f, g, h};
        for (size_t i = 0; i < 8; ++i) {
            hash[i] += delta[i];
        }
    };
    const uint64_t bitCount = static_cast<uint64_t>(bytes.size()) * 8ull;
    while (bytes.size() >= 64u) {
        compress(bytes.data());
        bytes = bytes.subspan(64u);
    }
    std::array<std::byte, 128> tail{};
    std::copy(bytes.begin(), bytes.end(), tail.begin());
    tail[bytes.size()] = std::byte{0x80};
    const size_t total = bytes.size() < 56u ? 64u : 128u;
    for (size_t i = 0; i < 8u; ++i) {
        tail[total - 1u - i] = static_cast<std::byte>((bitCount >> (8u * i)) & 0xffu);
    }
    compress(tail.data());
    if (total > 64u) {
        compress(tail.data() + 64u);
    }
    std::array<uint8_t, 32> digest{};
    for (size_t i = 0; i < 8u; ++i) {
        digest[4 * i] = static_cast<uint8_t>((hash[i] >> 24u) & 0xffu);
        digest[4 * i + 1] = static_cast<uint8_t>((hash[i] >> 16u) & 0xffu);
        digest[4 * i + 2] = static_cast<uint8_t>((hash[i] >> 8u) & 0xffu);
        digest[4 * i + 3] = static_cast<uint8_t>(hash[i] & 0xffu);
    }
    return digest;
}

void AppendU8(std::vector<std::byte>& out, uint8_t value) {
    out.push_back(static_cast<std::byte>(value));
}

void AppendU32(std::vector<std::byte>& out, uint32_t value) {
    for (uint32_t i = 0; i < 4u; ++i) {
        out.push_back(static_cast<std::byte>((value >> (8u * i)) & 0xffu));
    }
}

void AppendU64(std::vector<std::byte>& out, uint64_t value) {
    for (uint32_t i = 0; i < 8u; ++i) {
        out.push_back(static_cast<std::byte>((value >> (8u * i)) & 0xffu));
    }
}

void AppendBytes(std::vector<std::byte>& out, std::span<const std::byte> data) {
    out.insert(out.end(), data.begin(), data.end());
}

void AppendText(std::vector<std::byte>& out, std::string_view text) {
    AppendU32(out, static_cast<uint32_t>(text.size()));
    const auto* raw = reinterpret_cast<const std::byte*>(text.data());
    out.insert(out.end(), raw, raw + text.size());
}

struct ByteReader {
    std::span<const std::byte> Data;
    size_t Cursor{0};

    [[nodiscard]] bool ReadU8(uint8_t& out) noexcept {
        if (Cursor + 1u > Data.size()) return false;
        out = std::to_integer<uint8_t>(Data[Cursor++]);
        return true;
    }

    [[nodiscard]] bool ReadBool(bool& out) noexcept {
        uint8_t raw = 0;
        if (!ReadU8(raw) || raw > 1u) return false;
        out = raw != 0u;
        return true;
    }

    [[nodiscard]] bool ReadU32(uint32_t& out) noexcept {
        if (Cursor + 4u > Data.size()) return false;
        uint32_t value = 0;
        for (uint32_t i = 0; i < 4u; ++i) {
            value |= std::to_integer<uint32_t>(Data[Cursor + i]) << (8u * i);
        }
        Cursor += 4u;
        out = value;
        return true;
    }

    [[nodiscard]] bool ReadBytes(size_t count, std::vector<std::byte>& out) {
        if (count > Data.size() - Cursor) return false;
        out.assign(Data.begin() + static_cast<std::ptrdiff_t>(Cursor),
                   Data.begin() + static_cast<std::ptrdiff_t>(Cursor + count));
        Cursor += count;
        return true;
    }

    [[nodiscard]] bool ReadExact(std::span<uint8_t> out) noexcept {
        if (out.size() > Data.size() - Cursor) return false;
        std::memcpy(out.data(), Data.data() + Cursor, out.size());
        Cursor += out.size();
        return true;
    }
};

void SetError(std::string* out, std::string_view message) {
    if (out) *out = std::string{message};
}

std::filesystem::path PathFromUtf8(std::string_view utf8) {
    std::u8string text;
    text.reserve(utf8.size());
    for (char ch : utf8) {
        text.push_back(static_cast<char8_t>(static_cast<unsigned char>(ch)));
    }
    return std::filesystem::path(text);
}

uint32_t CurrentProcessId() noexcept {
#if defined(LUCIORA_PLATFORM_WINDOWS)
    return static_cast<uint32_t>(::GetCurrentProcessId());
#else
    return static_cast<uint32_t>(::getpid());
#endif
}

bool AtomicReplaceFile(const std::filesystem::path& source, const std::filesystem::path& target) {
#if defined(LUCIORA_PLATFORM_WINDOWS)
    const auto src = source.wstring();
    const auto dst = target.wstring();
    if (::MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
        return true;
    }
    return ::MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
    std::error_code ec;
    std::filesystem::rename(source, target, ec);
    return !ec;
#endif
}

bool IsValidBindingRole(uint8_t raw) noexcept {
    return raw <= static_cast<uint8_t>(LuisaBindingRole::RWTexture2D);
}

bool IsValidParamKind(uint8_t raw) noexcept {
    return raw <= static_cast<uint8_t>(LuisaParamKind::RWImage2D);
}

bool IsValidChannelKind(uint8_t raw) noexcept {
    return raw <= static_cast<uint8_t>(LuisaChannelKind::Uint);
}

}  // namespace

uint64_t LuisaTargetConfig::PolicyHash() const noexcept {
    uint64_t state = kFnvOffsetBasis;
    FnvU32(state, kLuisaCacheFormatVersion);
    FnvBool(state, D3D12);
    FnvU32(state, MaxShaderModel);
    FnvU32(state, MinWaveLanes);
    FnvU32(state, MaxWaveLanes);
    FnvBool(state, SamplerAnisotropy);
    FnvBool(state, ShaderDemoteToHelperInvocation);
    FnvBool(state, ShaderFloat16);
    FnvBool(state, ShaderInt16);
    FnvBool(state, ShaderInt8);
    FnvBool(state, ShaderInt64);
    FnvBool(state, StorageBuffer16BitAccess);
    FnvBool(state, StorageBuffer8BitAccess);
    FnvBool(state, ShaderBufferInt64Atomics);
    FnvBool(state, ShaderSharedInt64Atomics);
    FnvBool(state, SubgroupBasic);
    FnvBool(state, SubgroupVote);
    FnvBool(state, SubgroupArithmetic);
    FnvBool(state, SubgroupBallot);
    FnvBool(state, SubgroupShuffle);
    FnvBool(state, DescriptorIndexing);
    FnvBool(state, WaveOps);
    FnvBool(state, VertexStoresAndAtomics);
    FnvBool(state, FragmentStoresAndAtomics);
    FnvBool(state, StorageImageWriteWithoutFormat);
    return state;
}

bool LuisaCompiledArtifact::ValidateLayout(std::string* error) const {
    if (PrimaryCode.empty() || PrimaryCode.size() > kMaxSerializedCodeBytes) {
        SetError(error, "invalid primary shader bytecode size");
        return false;
    }
    if (Kind == LuisaArtifactKind::Raster) {
        if (SecondaryCode.empty() || SecondaryCode.size() > kMaxSerializedCodeBytes) {
            SetError(error, "invalid fragment shader bytecode size");
            return false;
        }
        if (ColorCount > 8u) {
            SetError(error, "color target count exceeds 8");
            return false;
        }
        for (uint8_t i = 0; i < 8u; ++i) {
            if (ColorNumericClasses[i] > 2u || (i >= ColorCount && ColorNumericClasses[i] != 0u)) {
                SetError(error, "invalid raster color numeric class");
                return false;
            }
        }
    } else {
        if (!SecondaryCode.empty()) {
            SetError(error, "compute artifact must not carry secondary bytecode");
            return false;
        }
        if (BlockSize[0] == 0u || BlockSize[1] == 0u || BlockSize[2] == 0u) {
            SetError(error, "compute artifact has zero workgroup dimension");
            return false;
        }
    }
    if (!D3D12) {
        if ((PrimaryCode.size() % 4u) != 0u || (SecondaryCode.size() % 4u) != 0u) {
            SetError(error, "SPIR-V bytecode length is not 4-byte aligned");
            return false;
        }
    }
    if (ConstantUboData.size() > kMaxSerializedUboBytes) {
        SetError(error, "constant UBO exceeds maximum size");
        return false;
    }
    if ((PushConstantBytes % 4u) != 0u || PushConstantBytes > 256u) {
        SetError(error, "invalid push constant byte size");
        return false;
    }
    if (MetadataCount != 0u && ValidationWordCount != 0u) {
        SetError(error, "artifact cannot mix SPIR-V metadata and DXIL validation trailers");
        return false;
    }
    if (Group0Bindings.size() > kMaxSerializedBindings || Params.size() > kMaxSerializedParams ||
        VertexInputs.size() > kMaxSerializedVertexInputs) {
        SetError(error, "artifact metadata exceeds maximum counts");
        return false;
    }
    for (size_t i = 0; i < Group0Bindings.size(); ++i) {
        const auto& slot = Group0Bindings[i];
        if (slot.BindingId != static_cast<uint32_t>(i)) {
            SetError(error, "group 0 binding IDs must be contiguous from 0");
            return false;
        }
        if (slot.SpaceOrSet != 0u) {
            SetError(error, "group 0 binding must reside in space/set 0");
            return false;
        }
    }
    const auto validBinding = [&](uint32_t id) noexcept {
        return id == kLuisaInvalidIndex || id < Group0Bindings.size();
    };
    if (!validBinding(GlobalBindingId) || !validBinding(ConstantUboBindingId)) {
        SetError(error, "internal binding index out of range");
        return false;
    }
    if ((GlobalBlockBytes > 0u) != (GlobalBindingId != kLuisaInvalidIndex)) {
        SetError(error, "global argument block binding presence mismatch");
        return false;
    }
    if ((!ConstantUboData.empty()) != (ConstantUboBindingId != kLuisaInvalidIndex)) {
        SetError(error, "constant UBO binding presence mismatch");
        return false;
    }
    if (GlobalBlockBytes > 0u) {
        if ((GlobalBlockBytes % 4u) != 0u || TrailerOffsetBytes > GlobalBlockBytes) {
            SetError(error, "invalid global block size or trailer offset");
            return false;
        }
        const uint64_t trailerBytes = MetadataCount != 0u ? uint64_t{MetadataCount} * 32ull
                                                          : uint64_t{ValidationWordCount} * 4ull;
        if (uint64_t{TrailerOffsetBytes} + trailerBytes > GlobalBlockBytes) {
            SetError(error, "trailer extends past global argument block");
            return false;
        }
    } else if (MetadataCount != 0u || ValidationWordCount != 0u) {
        SetError(error, "non-empty trailer requires a global argument block");
        return false;
    }
    if (PushBiasWordCount > 0u) {
        if (D3D12 || Kind != LuisaArtifactKind::Compute || PushBiasWordOffset != 32u ||
            uint64_t{PushBiasWordOffset} + uint64_t{PushBiasWordCount} * 4ull > PushConstantBytes) {
            SetError(error, "invalid SPIR-V compute push-constant bias layout");
            return false;
        }
    }
    const uint32_t trailerLimit = MetadataCount != 0u ? MetadataCount : ValidationWordCount;
    for (const auto& param : Params) {
        if (!validBinding(param.ReadBindingId) || !validBinding(param.WriteBindingId)) {
            SetError(error, "parameter binding index out of range");
            return false;
        }
        if (param.Kind == LuisaParamKind::Value) {
            if (param.ByteSize == 0u || uint64_t{param.GlobalByteOffset} + param.ByteSize > TrailerOffsetBytes) {
                SetError(error, "value parameter falls outside global value region");
                return false;
            }
        } else if (param.TrailerIndex != kLuisaInvalidIndex && param.TrailerIndex >= trailerLimit) {
            SetError(error, "parameter trailer index out of range");
            return false;
        }
    }
    for (const auto& attr : VertexInputs) {
        if (attr.Location >= 8u || attr.ComponentKind > 2u || attr.ComponentCount == 0u || attr.ComponentCount > 4u) {
            SetError(error, "invalid vertex input attribute metadata");
            return false;
        }
    }
    return true;
}

LuisaSamplerHeapSlot DecodeLuisaSamplerHeapSlot(uint32_t slot) noexcept {
    // Upstream Luisa DXIL and SPIR-V codegen both index the 16-entry sampler
    // heap address-major and filter-minor: index = address * 4 + filter.
    return {
        static_cast<LuisaSamplerFilter>(slot & 3u),
        static_cast<LuisaSamplerAddress>((slot >> 2u) & 3u),
    };
}

bool PlanLuisaBufferBindingRange(
    const LuisaBufferRangeRequest& request,
    LuisaBufferRangePlan& out,
    std::string* error) {
    out = {};
    if (request.LogicalSize == 0u) {
        SetError(error, "buffer binding slice must be non-empty");
        return false;
    }
    if (request.RawOffset > request.TotalBufferBytes ||
        request.LogicalSize > request.TotalBufferBytes - request.RawOffset) {
        SetError(error, "buffer binding slice exceeds backing buffer size");
        return false;
    }
    if (request.ElementStride > 0u) {
        if ((request.RawOffset % request.ElementStride) != 0u ||
            (request.LogicalSize % request.ElementStride) != 0u) {
            SetError(error, "typed buffer slice offset or size is not a multiple of element stride");
            return false;
        }
    }

    const uint64_t logicalEnd = request.RawOffset + request.LogicalSize;
    if (!request.D3D12) {
        const uint64_t storageAlign = std::max<uint64_t>(1u, request.StorageOffsetAlignment);
        if (!std::has_single_bit(storageAlign)) {
            SetError(error, "storage buffer offset alignment must be a power of two");
            return false;
        }
        // SPIR-V byte buffers are backed by uint32 arrays; typed buffers require
        // descriptor-relative byte bias to remain a multiple of element stride.
        const uint64_t elemAlign = request.ElementStride == 0u ? 4u : request.ElementStride;
        const uint64_t alignFactor = storageAlign / std::gcd(storageAlign, elemAlign);
        if (elemAlign > std::numeric_limits<uint64_t>::max() / alignFactor) {
            SetError(error, "descriptor base alignment overflow");
            return false;
        }
        const uint64_t baseAlign = alignFactor * elemAlign;
        const uint64_t alignedOffset = (request.RawOffset / baseAlign) * baseAlign;
        const uint64_t biasBytes = request.RawOffset - alignedOffset;
        if (biasBytes > UINT32_MAX) {
            SetError(error, "descriptor-relative bias exceeds 32-bit range");
            return false;
        }
        if (logicalEnd > std::numeric_limits<uint64_t>::max() - 3u) {
            SetError(error, "buffer end overflows word rounding");
            return false;
        }
        const uint64_t addressableEnd = (logicalEnd + 3u) & ~uint64_t{3u};
        if (addressableEnd > request.TotalBufferBytes) {
            SetError(error, "buffer lacks trailing padding for 4-byte word-backed SPIR-V access");
            return false;
        }
        const uint64_t boundSize = addressableEnd - alignedOffset;
        if (boundSize == 0u) {
            SetError(error, "computed Vulkan storage buffer range is empty");
            return false;
        }
        if (request.MaxStorageBufferRange > 0u && boundSize > request.MaxStorageBufferRange) {
            SetError(error, "storage buffer descriptor range exceeds device MaxStorageBufferRange");
            return false;
        }
        out.BoundOffset = alignedOffset;
        out.BoundSize = boundSize;
        out.BiasBytes = biasBytes;
        out.LogicalSize = request.LogicalSize;
        out.D3D12Stride = 0u;
        return true;
    }

    const uint64_t stride = request.D3D12StructStride;
    const uint64_t d3dAlign = stride > 0u ? stride : 4u;
    if ((request.RawOffset % d3dAlign) != 0u) {
        SetError(error, "D3D12 buffer view offset is not aligned to SRV/UAV element stride");
        return false;
    }
    uint64_t boundSize = 0u;
    if (stride > 0u) {
        if ((request.LogicalSize % stride) != 0u || stride > UINT32_MAX) {
            SetError(error, "D3D12 structured buffer slice size is not a multiple of structure stride");
            return false;
        }
        boundSize = request.LogicalSize;
    } else {
        if (logicalEnd > std::numeric_limits<uint64_t>::max() - 3u) {
            SetError(error, "D3D12 raw buffer end overflows 4-byte word rounding");
            return false;
        }
        const uint64_t addressableEnd = (logicalEnd + 3u) & ~uint64_t{3u};
        if (addressableEnd > request.TotalBufferBytes) {
            SetError(error, "D3D12 raw buffer lacks trailing padding for 4-byte word access");
            return false;
        }
        boundSize = addressableEnd - request.RawOffset;
    }
    if (boundSize == 0u) {
        SetError(error, "computed D3D12 buffer range is empty");
        return false;
    }
    if (request.MaxStorageBufferRange > 0u && boundSize > request.MaxStorageBufferRange) {
        SetError(error, "D3D12 buffer range exceeds device MaxStorageBufferRange");
        return false;
    }
    out.BoundOffset = request.RawOffset;
    out.BoundSize = boundSize;
    out.BiasBytes = 0u;
    out.LogicalSize = request.LogicalSize;
    out.D3D12Stride = static_cast<uint32_t>(stride);
    return true;
}

LuisaCacheKey ComputeLuisaCacheKey(std::string_view shaderId,
                                   const LuisaTargetConfig& target,
                                   uint64_t extraSalt) {
    std::vector<std::byte> payload;
    payload.reserve(160u + shaderId.size());
    AppendU32(payload, kLuisaCacheMagic);
    AppendU32(payload, kLuisaCacheFormatVersion);
    AppendText(payload, LUCIORA_BUILD_ID);
    AppendText(payload, LUCIORA_LUISA_REVISION);
    AppendText(payload, LUCIORA_CONFIGURATION);
    AppendText(payload, shaderId);
    AppendU8(payload, target.D3D12 ? 1u : 0u);
    AppendU64(payload, target.PolicyHash());
    AppendU64(payload, extraSalt);
    return LuisaCacheKey{Sha256(payload)};
}

std::string FormatLuisaCacheKeyHex(const LuisaCacheKey& key) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string result;
    result.reserve(key.Digest.size() * 2u);
    for (uint8_t value : key.Digest) {
        result.push_back(kHex[value >> 4u]);
        result.push_back(kHex[value & 0x0fu]);
    }
    return result;
}

bool SerializeLuisaArtifact(const LuisaCacheKey& key,
                            const LuisaCompiledArtifact& artifact,
                            std::vector<std::byte>& bytes) {
    if (!artifact.ValidateLayout()) return false;
    std::vector<std::byte> body;
    body.reserve(256u + artifact.PrimaryCode.size() + artifact.SecondaryCode.size() + artifact.ConstantUboData.size());
    AppendU8(body, static_cast<uint8_t>(artifact.Kind));
    AppendU8(body, artifact.D3D12 ? 1u : 0u);
    AppendU8(body, artifact.HasSamplerHeap ? 1u : 0u);
    AppendU8(body, artifact.GlobalIsRawBuffer ? 1u : 0u);
    AppendU32(body, artifact.PushConstantBytes);
    AppendU32(body, artifact.GlobalBlockBytes);
    AppendU32(body, artifact.TrailerOffsetBytes);
    AppendU32(body, artifact.MetadataCount);
    AppendU32(body, artifact.ValidationWordCount);
    AppendU32(body, artifact.PushBiasWordOffset);
    AppendU32(body, artifact.PushBiasWordCount);
    AppendU32(body, artifact.GlobalBindingId);
    AppendU32(body, artifact.ConstantUboBindingId);
    AppendU8(body, artifact.ColorCount);
    for (uint8_t cls : artifact.ColorNumericClasses) {
        AppendU8(body, cls);
    }
    for (uint32_t dim : artifact.BlockSize) {
        AppendU32(body, dim);
    }
    AppendU32(body, static_cast<uint32_t>(artifact.Group0Bindings.size()));
    for (const auto& slot : artifact.Group0Bindings) {
        AppendU32(body, slot.BindingId);
        AppendU8(body, static_cast<uint8_t>(slot.Role));
        AppendU32(body, slot.RegisterOrBinding);
        AppendU32(body, slot.SpaceOrSet);
        AppendU32(body, slot.StructStride);
    }
    AppendU32(body, static_cast<uint32_t>(artifact.Params.size()));
    for (const auto& param : artifact.Params) {
        AppendU8(body, static_cast<uint8_t>(param.Kind));
        AppendU8(body, static_cast<uint8_t>(param.Channel));
        AppendU32(body, param.GlobalByteOffset);
        AppendU32(body, param.ByteSize);
        AppendU32(body, param.ReadBindingId);
        AppendU32(body, param.WriteBindingId);
        AppendU32(body, param.TrailerIndex);
        AppendU8(body, param.PushBiasUsesElements ? 1u : 0u);
        AppendU8(body, param.ShaderReads ? 1u : 0u);
        AppendU8(body, param.ShaderWrites ? 1u : 0u);
    }
    AppendU32(body, static_cast<uint32_t>(artifact.VertexInputs.size()));
    for (const auto& attr : artifact.VertexInputs) {
        AppendU32(body, attr.Location);
        AppendU8(body, attr.ComponentKind);
        AppendU8(body, attr.ComponentCount);
    }
    AppendU32(body, static_cast<uint32_t>(artifact.PrimaryCode.size()));
    AppendBytes(body, artifact.PrimaryCode);
    AppendU32(body, static_cast<uint32_t>(artifact.SecondaryCode.size()));
    AppendBytes(body, artifact.SecondaryCode);
    AppendU32(body, static_cast<uint32_t>(artifact.ConstantUboData.size()));
    AppendBytes(body, artifact.ConstantUboData);

    if (body.size() > std::numeric_limits<uint32_t>::max()) return false;
    const auto digest = Sha256(body);

    bytes.clear();
    bytes.reserve(kCacheHeaderBytes + body.size());
    AppendU32(bytes, kLuisaCacheMagic);
    AppendU32(bytes, kLuisaCacheFormatVersion);
    AppendU32(bytes, static_cast<uint32_t>(body.size()));
    AppendU32(bytes, 0u);
    for (uint8_t b : key.Digest) {
        AppendU8(bytes, b);
    }
    for (uint8_t b : digest) {
        AppendU8(bytes, b);
    }
    AppendBytes(bytes, body);
    return true;
}

bool DeserializeLuisaArtifact(std::span<const std::byte> bytes,
                              const LuisaCacheKey& expectedKey,
                              LuisaCompiledArtifact& out,
                              std::string* error) {
    if (bytes.size() < kCacheHeaderBytes) {
        SetError(error, "cache file truncated before header");
        return false;
    }
    ByteReader header{bytes};
    uint32_t magic = 0;
    uint32_t version = 0;
    uint32_t payloadSize = 0;
    uint32_t reserved = 0;
    LuisaCacheKey storedKey{};
    std::array<uint8_t, 32> storedDigest{};
    if (!header.ReadU32(magic) || !header.ReadU32(version) ||
        !header.ReadU32(payloadSize) || !header.ReadU32(reserved) ||
        !header.ReadExact(storedKey.Digest) || !header.ReadExact(storedDigest)) {
        SetError(error, "failed reading cache header");
        return false;
    }
    if (magic != kLuisaCacheMagic || version != kLuisaCacheFormatVersion || reserved != 0u) {
        SetError(error, "cache header magic or version mismatch");
        return false;
    }
    if (storedKey != expectedKey) {
        SetError(error, "cache key mismatch");
        return false;
    }
    if (payloadSize != bytes.size() - kCacheHeaderBytes) {
        SetError(error, "cache payload length mismatch");
        return false;
    }
    const auto bodySpan = bytes.subspan(kCacheHeaderBytes);
    if (Sha256(bodySpan) != storedDigest) {
        SetError(error, "cache payload SHA-256 mismatch");
        return false;
    }

    ByteReader reader{bodySpan};
    LuisaCompiledArtifact candidate{};
    uint8_t kindRaw = 0;
    if (!reader.ReadU8(kindRaw) || kindRaw > static_cast<uint8_t>(LuisaArtifactKind::Compute)) {
        SetError(error, "invalid artifact kind");
        return false;
    }
    candidate.Kind = static_cast<LuisaArtifactKind>(kindRaw);
    if (!reader.ReadBool(candidate.D3D12) ||
        !reader.ReadBool(candidate.HasSamplerHeap) ||
        !reader.ReadBool(candidate.GlobalIsRawBuffer) ||
        !reader.ReadU32(candidate.PushConstantBytes) ||
        !reader.ReadU32(candidate.GlobalBlockBytes) ||
        !reader.ReadU32(candidate.TrailerOffsetBytes) ||
        !reader.ReadU32(candidate.MetadataCount) ||
        !reader.ReadU32(candidate.ValidationWordCount) ||
        !reader.ReadU32(candidate.PushBiasWordOffset) ||
        !reader.ReadU32(candidate.PushBiasWordCount) ||
        !reader.ReadU32(candidate.GlobalBindingId) ||
        !reader.ReadU32(candidate.ConstantUboBindingId) ||
        !reader.ReadU8(candidate.ColorCount)) {
        SetError(error, "truncated artifact metadata");
        return false;
    }
    for (uint8_t& cls : candidate.ColorNumericClasses) {
        if (!reader.ReadU8(cls)) {
            SetError(error, "truncated raster color classes");
            return false;
        }
    }
    for (uint32_t& dim : candidate.BlockSize) {
        if (!reader.ReadU32(dim)) {
            SetError(error, "truncated compute block size");
            return false;
        }
    }
    uint32_t bindingCount = 0;
    if (!reader.ReadU32(bindingCount) || bindingCount > kMaxSerializedBindings) {
        SetError(error, "invalid binding count");
        return false;
    }
    candidate.Group0Bindings.resize(bindingCount);
    for (auto& slot : candidate.Group0Bindings) {
        uint8_t roleRaw = 0;
        if (!reader.ReadU32(slot.BindingId) || !reader.ReadU8(roleRaw) || !IsValidBindingRole(roleRaw) ||
            !reader.ReadU32(slot.RegisterOrBinding) || !reader.ReadU32(slot.SpaceOrSet) ||
            !reader.ReadU32(slot.StructStride)) {
            SetError(error, "invalid binding slot record");
            return false;
        }
        slot.Role = static_cast<LuisaBindingRole>(roleRaw);
    }
    uint32_t paramCount = 0;
    if (!reader.ReadU32(paramCount) || paramCount > kMaxSerializedParams) {
        SetError(error, "invalid parameter count");
        return false;
    }
    candidate.Params.resize(paramCount);
    for (auto& param : candidate.Params) {
        uint8_t paramKindRaw = 0;
        uint8_t channelRaw = 0;
        if (!reader.ReadU8(paramKindRaw) || !IsValidParamKind(paramKindRaw) ||
            !reader.ReadU8(channelRaw) || !IsValidChannelKind(channelRaw) ||
            !reader.ReadU32(param.GlobalByteOffset) || !reader.ReadU32(param.ByteSize) ||
            !reader.ReadU32(param.ReadBindingId) || !reader.ReadU32(param.WriteBindingId) ||
            !reader.ReadU32(param.TrailerIndex) || !reader.ReadBool(param.PushBiasUsesElements) ||
            !reader.ReadBool(param.ShaderReads) || !reader.ReadBool(param.ShaderWrites)) {
            SetError(error, "invalid parameter placement record");
            return false;
        }
        param.Kind = static_cast<LuisaParamKind>(paramKindRaw);
        param.Channel = static_cast<LuisaChannelKind>(channelRaw);
    }
    uint32_t attrCount = 0;
    if (!reader.ReadU32(attrCount) || attrCount > kMaxSerializedVertexInputs) {
        SetError(error, "invalid vertex attribute count");
        return false;
    }
    candidate.VertexInputs.resize(attrCount);
    for (auto& attr : candidate.VertexInputs) {
        if (!reader.ReadU32(attr.Location) || !reader.ReadU8(attr.ComponentKind) ||
            !reader.ReadU8(attr.ComponentCount)) {
            SetError(error, "invalid vertex input record");
            return false;
        }
    }
    uint32_t primaryBytes = 0;
    if (!reader.ReadU32(primaryBytes) || primaryBytes > kMaxSerializedCodeBytes ||
        !reader.ReadBytes(primaryBytes, candidate.PrimaryCode)) {
        SetError(error, "invalid primary bytecode payload");
        return false;
    }
    uint32_t secondaryBytes = 0;
    if (!reader.ReadU32(secondaryBytes) || secondaryBytes > kMaxSerializedCodeBytes ||
        !reader.ReadBytes(secondaryBytes, candidate.SecondaryCode)) {
        SetError(error, "invalid secondary bytecode payload");
        return false;
    }
    uint32_t uboBytes = 0;
    if (!reader.ReadU32(uboBytes) || uboBytes > kMaxSerializedUboBytes ||
        !reader.ReadBytes(uboBytes, candidate.ConstantUboData)) {
        SetError(error, "invalid constant UBO payload");
        return false;
    }
    if (reader.Cursor != bodySpan.size()) {
        SetError(error, "trailing bytes after serialized artifact");
        return false;
    }
    if (!candidate.ValidateLayout(error)) return false;
    out = std::move(candidate);
    return true;
}

bool LoadLuisaArtifactFromDisk(std::string_view cacheDir,
                               const LuisaCacheKey& key,
                               LuisaCompiledArtifact& out,
                               std::string* error) {
    if (cacheDir.empty()) return false;
    const auto filePath = PathFromUtf8(cacheDir) / (FormatLuisaCacheKeyHex(key) + ".lcsa");
    std::error_code ec;
    const auto fileSize = std::filesystem::file_size(filePath, ec);
    if (ec || fileSize < kCacheHeaderBytes || fileSize > (kMaxSerializedCodeBytes * 2u + kMaxSerializedUboBytes)) {
        if (!ec) SetError(error, "cached artifact file size out of range");
        return false;
    }
    std::ifstream stream(filePath, std::ios::binary);
    if (!stream) {
        SetError(error, "unable to open cached artifact file");
        return false;
    }
    std::vector<std::byte> raw(static_cast<size_t>(fileSize));
    stream.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
    if (!stream || stream.gcount() != static_cast<std::streamsize>(raw.size())) {
        SetError(error, "failed reading cached artifact file");
        return false;
    }
    return DeserializeLuisaArtifact(raw, key, out, error);
}

bool SaveLuisaArtifactToDisk(std::string_view cacheDir,
                             const LuisaCacheKey& key,
                             const LuisaCompiledArtifact& artifact,
                             std::string* error) {
    if (cacheDir.empty()) return false;
    std::vector<std::byte> serialized;
    if (!SerializeLuisaArtifact(key, artifact, serialized)) {
        SetError(error, "failed serializing artifact for disk cache");
        return false;
    }
    const auto dirPath = PathFromUtf8(cacheDir);
    std::error_code ec;
    std::filesystem::create_directories(dirPath, ec);
    if (ec) {
        SetError(error, "unable to create shader cache directory");
        return false;
    }
    static std::atomic<uint64_t> sTempCounter{0};
    const auto hex = FormatLuisaCacheKeyHex(key);
    const auto finalPath = dirPath / (hex + ".lcsa");
    const auto tempName = hex + ".tmp." + std::to_string(CurrentProcessId()) + "." +
                          std::to_string(sTempCounter.fetch_add(1u, std::memory_order_relaxed));
    const auto tempPath = dirPath / tempName;
    {
        std::ofstream stream(tempPath, std::ios::binary | std::ios::trunc);
        if (!stream) {
            SetError(error, "unable to create temporary shader cache file");
            return false;
        }
        stream.write(reinterpret_cast<const char*>(serialized.data()),
                     static_cast<std::streamsize>(serialized.size()));
        stream.flush();
        if (!stream) {
            stream.close();
            std::filesystem::remove(tempPath, ec);
            SetError(error, "failed writing temporary shader cache file");
            return false;
        }
    }
    if (!AtomicReplaceFile(tempPath, finalPath)) {
        std::filesystem::remove(tempPath, ec);
        SetError(error, "failed atomically publishing shader cache file");
        return false;
    }
    return true;
}

}  // namespace luciora::compiler
