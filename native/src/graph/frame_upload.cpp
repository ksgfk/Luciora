#include "graph/frame_upload.h"

#include <algorithm>
#include <bit>
#include <cstring>

#include <radray/gpu/capabilities.h>
#include <radray/logger.h>
#include "graph/frame_plan.h"
#include "platform/capture_probe.h"

namespace luciora {
uint64_t ComputePersistentBufferCapacity(
    uint64_t requiredBytes,
    uint64_t minBytes,
    uint64_t maxBufferSize) noexcept {
    if (requiredBytes == 0u) return 0u;
    constexpr uint64_t kMaxPowerOfTwoBytes = uint64_t{1} << 62;
    if (requiredBytes > kMaxPowerOfTwoBytes || minBytes > kMaxPowerOfTwoBytes) {
        return 0u;
    }
    if (maxBufferSize != 0u && requiredBytes > maxBufferSize) {
        return 0u;
    }
    uint64_t floorBytes = std::max<uint64_t>(256u, minBytes);
    if (maxBufferSize != 0u) {
        floorBytes = std::min(floorBytes, maxBufferSize);
    }
    const uint64_t baseBytes = std::max(floorBytes, requiredBytes);
    const uint64_t roundedBytes = std::bit_ceil(baseBytes);
    if (maxBufferSize != 0u && roundedBytes > maxBufferSize) {
        return baseBytes;
    }
    return roundedBytes;
}

bool EnsurePersistentDeviceBuffer(
    radray::FrameSlot& slot,
    radray::gpu::Device& device,
    radray::IntrusivePtr<radray::GpuBuffer>& buffer,
    uint64_t& capacity,
    uint64_t requiredBytes,
    radray::gpu::BufferUses usage,
    std::string_view debugName,
    uint64_t minBytes,
    uint64_t maxBufferSize) {
    if (requiredBytes == 0u) return true;
    if (buffer && capacity >= requiredBytes) return true;
    const uint64_t deviceMaxBytes = device.GetCapability(radray::gpu::capabilities::MaxBufferSize);
    const uint64_t effectiveMaxBytes =
        (maxBufferSize != 0u && deviceMaxBytes != 0u) ? std::min(maxBufferSize, deviceMaxBytes)
        : (maxBufferSize != 0u)                       ? maxBufferSize
                                                      : deviceMaxBytes;
    const uint64_t targetBytes = ComputePersistentBufferCapacity(requiredBytes, minBytes, effectiveMaxBytes);
    if (targetBytes == 0u) {
        RADRAY_ERR_LOG("Persistent device buffer '{}' request exceeds limit ({} bytes, max {} bytes)",
                       debugName, requiredBytes, effectiveMaxBytes);
        return false;
    }
    auto created = radray::GpuBuffer::Create(device, {.Size = targetBytes,
                                                      .Usage = usage | radray::gpu::BufferUse::CopyDestination,
                                                      .Memory = radray::GpuBufferMemory::DeviceLocal});
    if (!created) {
        RADRAY_ERR_LOG("Failed allocating persistent device buffer '{}' ({} bytes)", debugName, targetBytes);
        return false;
    }
    if (buffer) {
        slot.Emplace<radray::IntrusivePtr<radray::GpuBuffer>>(std::move(buffer));
    }
    buffer = created.Release();
    if (!debugName.empty()) {
        buffer->GetBuffer()->SetDebugName(debugName);
    }
    capacity = targetBytes;
    return true;
}

radray::DynamicBufferResidency ResolveDynamicBufferResidency(radray::DynamicBufferResidency requested) noexcept {
    if (requested == radray::DynamicBufferResidency::HostOnly) {
        return radray::DynamicBufferResidency::HostOnly;
    }
    return platform::IsGpuUploadHeapDisabled()
               ? radray::DynamicBufferResidency::HostOnly
               : requested;
}

radray::RDGBufferHandle FrameConstantBuffer(radray::RDGBuilder& graph, std::span<const radray::byte> bytes,
                                            radray::DynamicBufferResidency residency, uint64_t alignment) {
    const auto size = bytes.size() + (alignment - bytes.size() % alignment) % alignment;
    const auto effectiveResidency = ResolveDynamicBufferResidency(residency);
    return graph.CreateDynamicBuffer({.MaxSize = size, .Usage = radray::gpu::BufferUse::CBuffer, .Residency = effectiveResidency},
                                     radray::RDGUploadSource::Generated(size, bytes, +[](const std::span<const radray::byte>& source, radray::RDGUploadWriteContext& ctx) noexcept {
            std::memcpy(ctx.Bytes.data(), source.data(), source.size());
            std::fill(ctx.Bytes.begin() + source.size(), ctx.Bytes.end(), radray::byte{});
            return true; }));
}

radray::DynamicBufferResidency StreamResidency(size_t bytes) noexcept {
    constexpr size_t kDeviceResidencyLimit = 64u << 10;
    if (bytes > kDeviceResidencyLimit) {
        return radray::DynamicBufferResidency::HostOnly;
    }
    return ResolveDynamicBufferResidency(radray::DynamicBufferResidency::PreferDevice);
}

std::span<const radray::byte> FramePushConstants(
    std::pmr::memory_resource& memory,
    std::span<const radray::byte> bytes,
    size_t required) {
    // Record reads push constants after the producer may reuse the command stream.
    if (!required) return {};
    bytes = bytes.first(std::min(bytes.size(), required));
    auto padded = FrameArray<radray::byte>(memory, required);
    std::copy(bytes.begin(), bytes.end(), padded.begin());
    return padded;
}

FrameParameterBindings::FrameParameterBindings(radray::FrameSlot& slot)
    : _memory(_storage.data(), _storage.size(), &slot.GetScratchMemoryResource()),
      _groups{
          std::pmr::vector<radray::TransientParameterBinding>(&_memory),
          std::pmr::vector<radray::TransientParameterBinding>(&_memory),
          std::pmr::vector<radray::TransientParameterBinding>(&_memory),
          std::pmr::vector<radray::TransientParameterBinding>(&_memory),
      } {
    _groups[0].reserve(16);
    _groups[1].reserve(16);
}

std::pmr::vector<radray::TransientParameterBinding>& FrameParameterBindings::Group(size_t index) noexcept {
    return _groups[index];
}

void ImmediatePassStateCache::Invalidate() noexcept {
    *this = ImmediatePassStateCache{};
}

void ImmediatePassStateCache::SeedScissor(const radray::Rect& scissor) noexcept {
    _scissor = scissor;
}

void ImmediatePassStateCache::BindPipeline(radray::gpu::GraphicsCommandEncoder& enc, radray::gpu::GraphicsPipelineState* nextPso) noexcept {
    if (_pso == nextPso) return;
    auto* nextLayout = nextPso ? nextPso->GetLayout().Get() : nullptr;
    const bool sameLayout = _pso != nullptr && nextLayout != nullptr && _layout == nextLayout;
    enc.BindGraphicsPipelineState(nextPso);
    _pso = nextPso;
    _layout = nextLayout;
    if (!sameLayout) _sets = {};
}

void ImmediatePassStateCache::SetScissor(radray::gpu::GraphicsCommandEncoder& enc, const radray::Rect& next) noexcept {
    if (_scissor.X == next.X && _scissor.Y == next.Y && _scissor.Width == next.Width && _scissor.Height == next.Height) return;
    enc.SetScissor(next);
    _scissor = next;
}

void ImmediatePassStateCache::SetStencil(radray::gpu::GraphicsCommandEncoder& enc, uint32_t next) noexcept {
    if (_stencil == next) return;
    enc.SetStencilReference(uint8_t(next));
    _stencil = next;
}

void ImmediatePassStateCache::BindParameterSet(radray::gpu::GraphicsCommandEncoder& enc, uint32_t group, radray::gpu::ShaderParameterSet* set) noexcept {
    if (group < _sets.size()) {
        if (_sets[group] == set) return;
        _sets[group] = set;
    }
    enc.BindShaderParameterSet(group, set);
}

void ImmediatePassStateCache::BindIndexBuffer(radray::gpu::GraphicsCommandEncoder& enc, const radray::gpu::IndexBufferView& next) noexcept {
    if (_hasIndexView && _indexView.Target == next.Target && _indexView.Offset == next.Offset && _indexView.Stride == next.Stride) return;
    enc.BindIndexBuffer(next);
    _indexView = next;
    _hasIndexView = true;
}

void EnsureOrderedBindings(std::span<radray::TransientParameterBinding> group) noexcept {
    if (group.size() <= 1) return;
    bool sorted = true;
    for (size_t i = 1; i < group.size(); ++i) {
        const auto& a = group[i - 1];
        const auto& b = group[i];
        if (a.BindingId > b.BindingId || (a.BindingId == b.BindingId && a.ArrayElement > b.ArrayElement)) {
            sorted = false;
            break;
        }
    }
    if (!sorted) {
        std::sort(group.begin(), group.end(), [](const radray::TransientParameterBinding& a, const radray::TransientParameterBinding& b) noexcept {
            return a.BindingId != b.BindingId ? a.BindingId < b.BindingId : a.ArrayElement < b.ArrayElement;
        });
    }
}

radray::TransientParameterBinding FrameConstantBinding(uint32_t binding, radray::RDGBufferSlice slice) noexcept {
    return {binding, 0, radray::gpu::ShaderBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}}};
}

radray::gpu::VertexBufferView FrameVertexView(radray::RDGBufferSlice slice) noexcept {
    return {slice.Buffer.Get(), slice.Offset, slice.Size};
}

radray::gpu::IndexBufferView FrameIndexView(radray::RDGBufferSlice slice) noexcept {
    if (slice.Offset > UINT32_MAX) RADRAY_ABORT("Index slice offset cannot be represented: {}", slice.Offset);
    return {slice.Buffer.Get(), uint32_t(slice.Offset), 4};
}
}  // namespace luciora
