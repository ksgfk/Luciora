#pragma once

#include <radray/runtime/gpu_device.h>
#include <radray/runtime/rdg.h>
#include <luciora/shader_codegen.h>
#include <luisa/ast/type_registry.h>

#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace luciora {
namespace gpu = radray::gpu;

// Positive-height viewports, screen space +Y down. Apply once to clip-space Y in the VS.
constexpr float ndcYFlip(gpu::GpuBackend backend) noexcept { return backend == gpu::GpuBackend::Vulkan ? 1.f : -1.f; }

struct RasterState {
    std::span<const gpu::ColorTargetState> Colors;
    gpu::PrimitiveState Primitive = [] {
        auto primitive = gpu::PrimitiveState::Default();
        primitive.UnclippedDepth = false;
        primitive.Cull = gpu::CullMode::None;
        return primitive;
    }();
    std::optional<gpu::DepthStencilState> DepthStencil;
    gpu::MultiSampleState MultiSample = gpu::MultiSampleState::Default();
};

// RDG combines Alignment with device limits by LCM. A page offset must also be a whole number of T's.
template <class T>
[[nodiscard]] radray::RDGBufferHandle CreateDynamicStructuredBuffer(radray::RDGBuilder& graph, radray::RDGUploadSource source) {
    static_assert(std::is_trivially_copyable_v<T>);
    const auto size = source.GetMaxSize();
    if (!size || size % sizeof(T)) return {};
    return graph.CreateDynamicBuffer({.MaxSize = size, .Usage = gpu::BufferUse::Resource, .Alignment = sizeof(T)}, std::move(source));
}

// The DXIL vertex shader adds these offsets to its system IDs. Vulkan includes them in the IDs already.
struct DrawConstants {
    uint32_t ObjectId{}, BaseInstance{}, BaseVertex{}, Reserved{};
};
static_assert(sizeof(DrawConstants) == 16);

class RasterProgram;

// One per device. The scheduler must drain before programs, sampler set and device are released.
class ShaderAbiBinder {
public:
    static std::unique_ptr<ShaderAbiBinder> Create(radray::DeviceContext& context, bool validation);
    std::unique_ptr<RasterProgram> CompileFullscreen(std::string& diagnostic);
    std::unique_ptr<RasterProgram> Compile(const luisa::compute::MeshFormat& mesh, luisa::compute::Function vertex,
                                           luisa::compute::Function pixel, const RasterState& state, std::string& diagnostic,
                                           const luisa::compute::ShaderOption& options = {});

private:
    friend class GlobalArgPacker;
    explicit ShaderAbiBinder(radray::DeviceContext& context) : _context(context) {}
    radray::DeviceContext& _context;
    radray::unique_ptr<gpu::BindingGroupLayout> _samplerLayout;
    radray::unique_ptr<gpu::ShaderParameterSet> _samplers;
    gpu::PipelineCache* _cache{};
    uint64_t _storageAlignment{}, _maxStorageRange{};
    shader_codegen::SpirvTarget _spirv;
    lc::dxil::DxilTarget _dxil;
};

// An immutable shader pair and PSO for one attachment/vertex/state combination. Reuse across frames.
class RasterProgram {
public:
    const shader_codegen::RasterShaderArtifact& Artifact() const noexcept { return _artifact; }

private:
    friend class ShaderAbiBinder;
    friend class GlobalArgPacker;
    RasterProgram(ShaderAbiBinder& owner, shader_codegen::RasterShaderArtifact&& artifact) : _owner(owner), _artifact(std::move(artifact)) {}
    ShaderAbiBinder& _owner;
    shader_codegen::RasterShaderArtifact _artifact;
    radray::unique_ptr<gpu::Shader> _vertex, _pixel;
    radray::unique_ptr<gpu::Buffer> _constants;
    radray::shared_ptr<gpu::BindingGroupLayout> _resources;
    radray::unique_ptr<gpu::PipelineLayout> _layout;
    radray::unique_ptr<gpu::GraphicsPipelineState> _pipeline;
};

// One per draw. Set root arguments in artifact order, upload before adding the raster pass,
// then move into its slot-owned data. The program is borrowed until the slot retires.
class GlobalArgPacker {
public:
    explicit GlobalArgPacker(const RasterProgram& program);
    template <class T>
    bool Set(uint32_t index, const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        if (_state != State::Packing || index >= _roots.size()) return false;
        const auto& arg = _program.Artifact().Arguments[index];
        if (arg.IsResource() || arg.ByteSize != sizeof(T) || arg.TypeDescription != luisa::compute::Type::of<T>()->description()) return false;
        std::memcpy(_bytes.data() + arg.GlobalByteOffset, &value, sizeof(T));
        _roots[index].Assigned = true;
        return true;
    }
    // Dynamic Buffer<T> slices require Alignment = sizeof(T); use CreateDynamicStructuredBuffer<T>.
    bool SetBuffer(uint32_t index, radray::RDGBufferHandle buffer, gpu::BufferRange range = gpu::BufferRange::AllRange());
    bool SetTexture(uint32_t index, radray::RDGTextureHandle texture, uint32_t baseMip = 0);
    // Argument errors can be corrected and retried. Once graph registration begins the packer is sealed.
    bool Upload(radray::RDGBuilder& graph);
    void DeclareResources(radray::RDGRasterPassBuilder& pass) const;
    bool Prepare(radray::RDGPrepareContext& context);
    // Direct draws use RadRay's argument structs to keep push constants and draw offsets in sync.
    [[nodiscard]] bool Draw(gpu::GraphicsCommandEncoder& encoder, gpu::DrawIndirectArguments args, uint32_t objectId = 0,
                            std::span<const gpu::VertexBufferBinding> vertices = {}) const;
    [[nodiscard]] bool DrawIndexed(gpu::GraphicsCommandEncoder& encoder, gpu::DrawIndexedIndirectArguments args, gpu::IndexBufferView indices,
                                   uint32_t objectId = 0, std::span<const gpu::VertexBufferBinding> vertices = {}) const;

private:
    enum class State { Packing,
                       Failed,
                       Uploaded };
    bool Bind(gpu::GraphicsCommandEncoder& encoder, DrawConstants draw, std::span<const gpu::VertexBufferBinding> vertices) const;
    struct Root {
        bool Assigned{};
        radray::RDGBufferHandle Buffer;
        gpu::BufferRange Range, DescriptorRange;
        radray::RDGTextureHandle Texture;
        gpu::SubresourceRange Mips;
    };
    const RasterProgram& _program;
    std::vector<Root> _roots;
    radray::vector<std::byte> _bytes;
    radray::RDGBufferHandle _global, _constants;
    gpu::ShaderParameterSet* _set{};
    State _state{State::Packing};
};
}  // namespace luciora
