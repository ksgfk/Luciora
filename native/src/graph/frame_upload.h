#pragma once

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <string_view>

#include <radray/runtime/frame_slot.h>
#include <radray/runtime/gpu_resource.h>
#include <radray/runtime/rdg.h>
#include <radray/runtime/transient_parameter_pool.h>
#include <radray/types.h>

namespace luciora {
radray::DynamicBufferResidency StreamResidency(size_t bytes) noexcept;
radray::RDGBufferHandle FrameConstantBuffer(radray::RDGBuilder& graph, std::span<const radray::byte> bytes,
                                            radray::DynamicBufferResidency residency = radray::DynamicBufferResidency::PreferDevice, uint64_t alignment = 256);

// Ensures a persistent grow-only power-of-2 DeviceLocal GpuBuffer with at least requiredBytes capacity.
// On growth, the old buffer owner is retired onto the current FrameSlot so in-flight GPU work stays valid.
[[nodiscard]] bool EnsurePersistentDeviceBuffer(
    radray::FrameSlot& slot,
    radray::gpu::Device& device,
    radray::IntrusivePtr<radray::GpuBuffer>& buffer,
    uint64_t& capacity,
    uint64_t requiredBytes,
    radray::gpu::BufferUses usage,
    std::string_view debugName = {},
    uint64_t minBytes = 64u << 10);

std::span<const radray::byte> FramePushConstants(
    std::pmr::memory_resource& memory,
    std::span<const radray::byte> bytes,
    size_t required);

inline constexpr size_t kRasterBindingGroups = 4;

class FrameParameterBindings final {
public:
    explicit FrameParameterBindings(radray::FrameSlot& slot);
    std::pmr::vector<radray::TransientParameterBinding>& Group(size_t index) noexcept;

private:
    alignas(radray::TransientParameterBinding) radray::array<radray::byte, 32 * sizeof(radray::TransientParameterBinding)> _storage;
    std::pmr::monotonic_buffer_resource _memory;
    radray::array<std::pmr::vector<radray::TransientParameterBinding>, kRasterBindingGroups> _groups;
};

class ImmediatePassStateCache final {
public:
    void Invalidate() noexcept;
    void SeedScissor(const radray::Rect& scissor) noexcept;
    void BindPipeline(radray::gpu::GraphicsCommandEncoder& enc, radray::gpu::GraphicsPipelineState* nextPso) noexcept;
    void SetScissor(radray::gpu::GraphicsCommandEncoder& enc, const radray::Rect& next) noexcept;
    void SetStencil(radray::gpu::GraphicsCommandEncoder& enc, uint32_t next) noexcept;
    void BindParameterSet(radray::gpu::GraphicsCommandEncoder& enc, uint32_t group, radray::gpu::ShaderParameterSet* set) noexcept;
    void BindIndexBuffer(radray::gpu::GraphicsCommandEncoder& enc, const radray::gpu::IndexBufferView& next) noexcept;

private:
    radray::gpu::GraphicsPipelineState* _pso{};
    radray::gpu::PipelineLayout* _layout{};
    radray::Rect _scissor{-1, -1, 0, 0};
    uint32_t _stencil{UINT32_MAX};
    radray::array<radray::gpu::ShaderParameterSet*, kRasterBindingGroups> _sets{};
    radray::gpu::IndexBufferView _indexView{};
    bool _hasIndexView{};
};

void EnsureOrderedBindings(std::span<radray::TransientParameterBinding> group) noexcept;

radray::TransientParameterBinding FrameConstantBinding(uint32_t binding, radray::RDGBufferSlice slice) noexcept;
radray::gpu::VertexBufferView FrameVertexView(radray::RDGBufferSlice slice) noexcept;
radray::gpu::IndexBufferView FrameIndexView(radray::RDGBufferSlice slice) noexcept;
}  // namespace luciora
