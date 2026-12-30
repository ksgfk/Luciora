#pragma once

#include "abi/device_info.h"
#include "compiler/luisa_compiler.h"

#include <radray/gpu/tiled_pass.h>
#include <radray/gpu/types.h>
#include <radray/runtime/gpu_device.h>
#include <radray/runtime/gpu_resource.h>
#include <radray/types.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace radray {
class FrameSlot;
}  // namespace radray

namespace luciora {

struct LuisaGraphicsKey {
    radray::gpu::PrimitiveState Primitive{radray::gpu::PrimitiveState::Default()};
    std::optional<radray::gpu::DepthStencilState> DepthStencil{};
    radray::gpu::MultiSampleState MultiSample{radray::gpu::MultiSampleState::Default()};
    radray::vector<radray::gpu::ColorTargetState> ColorTargets;
    radray::vector<radray::gpu::VertexBufferLayout> VertexLayouts;
    radray::vector<radray::gpu::VertexAttribute> VertexAttributes;
    const radray::gpu::TiledPassLayout* TiledLayout{nullptr};
    uint32_t TiledStageIndex{0};

    friend bool operator==(const LuisaGraphicsKey&, const LuisaGraphicsKey&) = default;
};

class LuisaShaderRuntime;

class LuisaProgramObject final {
public:
    static radray::unique_ptr<LuisaProgramObject> Create(
        LuisaShaderRuntime& runtime,
        std::string_view id,
        compiler::LuisaCompiledArtifact artifact);

    LuisaProgramObject(const LuisaProgramObject&) = delete;
    LuisaProgramObject& operator=(const LuisaProgramObject&) = delete;

    [[nodiscard]] const compiler::LuisaCompiledArtifact& Artifact() const noexcept;
    [[nodiscard]] radray::gpu::PipelineLayout* Layout() const noexcept;
    [[nodiscard]] const radray::shared_ptr<radray::gpu::BindingGroupLayout>& Group0Layout() const noexcept;
    [[nodiscard]] radray::gpu::BindingGroupLayout* BindlessBufferLayout() const noexcept;
    [[nodiscard]] radray::gpu::BindingGroupLayout* BindlessTex2DLayout() const noexcept;
    [[nodiscard]] radray::gpu::BindingGroupLayout* BindlessTex3DLayout() const noexcept;
    [[nodiscard]] radray::GpuBuffer* ConstantUbo() const noexcept;
    [[nodiscard]] uint64_t GlobalSliceAlignment() const noexcept;
    [[nodiscard]] uint64_t GlobalSliceStride() const noexcept;
    [[nodiscard]] LuisaShaderRuntime& Runtime() const noexcept;
    [[nodiscard]] radray::gpu::GraphicsPipelineState* Graphics(const LuisaGraphicsKey& key);
    [[nodiscard]] radray::gpu::ComputePipelineState* Compute();

private:
    LuisaProgramObject(
        LuisaShaderRuntime& runtime,
        radray::string id,
        compiler::LuisaCompiledArtifact artifact,
        radray::unique_ptr<radray::gpu::Shader> primary,
        radray::unique_ptr<radray::gpu::Shader> secondary,
        radray::IntrusivePtr<radray::GpuBuffer> constantUbo,
        radray::shared_ptr<radray::gpu::BindingGroupLayout> group0Layout,
        radray::gpu::BindingGroupLayout* bindlessBufferLayout,
        radray::gpu::BindingGroupLayout* bindlessTex2DLayout,
        radray::gpu::BindingGroupLayout* bindlessTex3DLayout,
        radray::unique_ptr<radray::gpu::PipelineLayout> pipelineLayout,
        uint64_t globalAlignment,
        uint64_t globalStride);

    LuisaShaderRuntime& _runtime;
    radray::string _id;
    compiler::LuisaCompiledArtifact _artifact;
    radray::unique_ptr<radray::gpu::Shader> _primary;
    radray::unique_ptr<radray::gpu::Shader> _secondary;
    radray::IntrusivePtr<radray::GpuBuffer> _constantUbo;
    radray::shared_ptr<radray::gpu::BindingGroupLayout> _group0Layout;
    radray::gpu::BindingGroupLayout* _bindlessBufferLayout{nullptr};
    radray::gpu::BindingGroupLayout* _bindlessTex2DLayout{nullptr};
    radray::gpu::BindingGroupLayout* _bindlessTex3DLayout{nullptr};
    radray::unique_ptr<radray::gpu::PipelineLayout> _pipelineLayout;
    uint64_t _globalAlignment{16};
    uint64_t _globalStride{0};
    radray::vector<std::pair<LuisaGraphicsKey, radray::unique_ptr<radray::gpu::GraphicsPipelineState>>> _graphics;
    radray::unique_ptr<radray::gpu::ComputePipelineState> _compute;
};

template <class Sig>
class LuisaRasterProgram final {
public:
    using Signature = Sig;

    LuisaRasterProgram() noexcept = default;
    explicit LuisaRasterProgram(LuisaProgramObject* object) noexcept : _object(object) {}

    [[nodiscard]] explicit operator bool() const noexcept { return _object != nullptr; }
    [[nodiscard]] LuisaProgramObject* Object() const noexcept { return _object; }
    [[nodiscard]] const compiler::LuisaCompiledArtifact& Artifact() const noexcept { return _object->Artifact(); }
    [[nodiscard]] radray::gpu::GraphicsPipelineState* Graphics(const LuisaGraphicsKey& key) const {
        return _object ? _object->Graphics(key) : nullptr;
    }

private:
    LuisaProgramObject* _object{nullptr};
};

template <class Sig>
class LuisaComputeProgram final {
public:
    using Signature = Sig;

    LuisaComputeProgram() noexcept = default;
    explicit LuisaComputeProgram(LuisaProgramObject* object) noexcept : _object(object) {}

    [[nodiscard]] explicit operator bool() const noexcept { return _object != nullptr; }
    [[nodiscard]] LuisaProgramObject* Object() const noexcept { return _object; }
    [[nodiscard]] const compiler::LuisaCompiledArtifact& Artifact() const noexcept { return _object->Artifact(); }
    [[nodiscard]] radray::gpu::ComputePipelineState* Compute() const {
        return _object ? _object->Compute() : nullptr;
    }

private:
    LuisaProgramObject* _object{nullptr};
};

class LuisaShaderRuntime final {
public:
    static radray::unique_ptr<LuisaShaderRuntime> Create(
        radray::DeviceContext& device,
        const DeviceCaps& caps,
        std::string_view cacheDir = {});

    LuisaShaderRuntime(const LuisaShaderRuntime&) = delete;
    LuisaShaderRuntime& operator=(const LuisaShaderRuntime&) = delete;

    static constexpr uint32_t kMaxBindlessDescriptors = kRequiredBindlessBufferDescriptors;

    [[nodiscard]] radray::gpu::Device& Device() const noexcept;
    [[nodiscard]] const DeviceCaps& Caps() const noexcept;
    [[nodiscard]] radray::gpu::PipelineCache* PipelineCache() const noexcept;
    [[nodiscard]] const compiler::LuisaTargetConfig& TargetConfig() const noexcept;
    [[nodiscard]] radray::gpu::BindingGroupLayout* SamplerGroupLayout(bool compute) const noexcept;
    // Cached startup probes for bindless buffer support (graphics vs compute kept distinct so
    // a rejected graphics heap steers vanilla terrain to non-bindless native-raw deterministically,
    // while compute-only rejection still allows graphics bindless terrain) and independent blending.
    [[nodiscard]] bool ValidateGraphicsBindlessBufferSupport();
    [[nodiscard]] bool ValidateComputeBindlessBufferSupport();
    [[nodiscard]] bool ValidateBindlessBufferSupport();
    [[nodiscard]] bool ValidateIndependentBlendSupport();
    [[nodiscard]] radray::gpu::BindingGroupLayout* BindlessGroupLayout(
        radray::gpu::BindingKind kind,
        bool compute,
        uint32_t spaceOrSet);
    [[nodiscard]] radray::gpu::ShaderParameterSet* AcquireBindlessSet(
        radray::FrameSlot& slot,
        radray::gpu::BindingGroupLayout* layout,
        uint32_t requiredCount);
    [[nodiscard]] radray::gpu::ShaderParameterSet* SamplerSet(bool compute, uint32_t requestedAnisotropy);
    [[nodiscard]] LuisaProgramObject* AcquireProgram(
        std::string_view id,
        compiler::LuisaCompileFn compile,
        bool compute);

    template <class Sig>
    [[nodiscard]] LuisaRasterProgram<Sig> Acquire(const compiler::LuisaRasterShaderDesc<Sig>& desc) {
        return LuisaRasterProgram<Sig>{AcquireProgram(desc.Id, desc.Compile, false)};
    }

    template <class Sig>
    [[nodiscard]] LuisaComputeProgram<Sig> Acquire(const compiler::LuisaComputeShaderDesc<Sig>& desc) {
        return LuisaComputeProgram<Sig>{AcquireProgram(desc.Id, desc.Compile, true)};
    }

    [[nodiscard]] bool SupportsWireframe();
    [[nodiscard]] uint64_t DiskCacheHits() const noexcept;
    [[nodiscard]] uint64_t DiskCacheMisses() const noexcept;

private:
    static constexpr size_t kAnisoTierCount = 5u;
    struct SamplerTier {
        radray::unique_ptr<radray::gpu::ShaderParameterSet> Graphics;
        radray::unique_ptr<radray::gpu::ShaderParameterSet> Compute;
    };
    struct BindlessLayoutEntry {
        radray::gpu::BindingKind Kind{radray::gpu::BindingKind::RawBuffer};
        bool Compute{false};
        uint32_t SpaceOrSet{0};
        radray::unique_ptr<radray::gpu::BindingGroupLayout> Layout;
    };
    struct BindlessSetEntry {
        uint32_t Capacity{0};
        radray::unique_ptr<radray::gpu::ShaderParameterSet> Set;
    };
    struct BindlessSlotPool {
        uint32_t SlotIndex{0};
        radray::gpu::BindingGroupLayout* Layout{nullptr};
        uint64_t FrameId{UINT64_MAX};
        size_t UsedInFrame{0};
        radray::vector<BindlessSetEntry> Sets;
    };

    LuisaShaderRuntime(
        radray::DeviceContext& device,
        const DeviceCaps& caps,
        radray::string cacheDir,
        compiler::LuisaTargetConfig target,
        radray::unique_ptr<radray::gpu::BindingGroupLayout> graphicsSamplerLayout,
        radray::unique_ptr<radray::gpu::BindingGroupLayout> computeSamplerLayout);

    bool ProbeBindlessBufferStage(bool compute);
    radray::gpu::ShaderParameterSet* BuildSamplerSet(bool compute, size_t tierIndex);

    radray::gpu::Device& _device;
    DeviceCaps _caps;
    radray::gpu::PipelineCache* _pipelineCache{nullptr};
    radray::string _cacheDir;
    compiler::LuisaTargetConfig _target;
    radray::unique_ptr<radray::gpu::BindingGroupLayout> _graphicsSamplerLayout;
    radray::unique_ptr<radray::gpu::BindingGroupLayout> _computeSamplerLayout;
    radray::vector<BindlessLayoutEntry> _bindlessLayouts;
    radray::vector<BindlessSlotPool> _bindlessSlotPools;
    std::array<SamplerTier, kAnisoTierCount> _samplerTiers{};
    radray::unordered_map<radray::string, radray::unique_ptr<LuisaProgramObject>> _programs;
    std::optional<bool> _graphicsBindlessBufferSupported;
    std::optional<bool> _computeBindlessBufferSupported;
    std::optional<bool> _independentBlendSupported;
    uint64_t _diskHits{0};
    uint64_t _diskMisses{0};
};

}  // namespace luciora
