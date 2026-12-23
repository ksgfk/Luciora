#include <luciora/world/rigid_depth.h>
#include <luciora/world/world_pipeline.h>
#include <luciora/geometry/static_geometry_registry.h>
#include <luciora/shader/rhi_pipeline_library.h>
#include <luciora/abi/exception.h>
#include <radray/logger.h>
#include <algorithm>
#include <array>
#include <cstddef>

namespace luciora {
namespace {
struct DepthBatch {
    const InstanceBatch* Batch{};
    radray::RDGBufferHandle Page;
    std::array<radray::gpu::VertexBufferBinding, 2> Streams{};
};

struct RigidDepth {
    RhiPipelineLibrary* Library;
    radray::Rect Area;
    std::span<DepthBatch> Draws;
    radray::RDGBufferHandle Instances, Indices, View;
    radray::gpu::GraphicsPipelineState* Pipeline{};
    radray::gpu::ShaderParameterSet* Parameters{};
    radray::gpu::IndexBufferView IndexView{};
};

void Declare(radray::RDGRasterPassBuilder& pass, RigidDepth& data) {
    using radray::gpu::BufferSyncState;
    pass.ReadBuffer(data.View, BufferSyncState::CBuffer());
    pass.ReadBuffer(data.Instances, BufferSyncState::Vertex());
    pass.ReadBuffer(data.Indices, BufferSyncState::Index());
    for (auto& draw : data.Draws) pass.ReadBuffer(draw.Page, BufferSyncState::Vertex());
}

bool Prepare(RigidDepth& data, radray::RDGPrepareContext& ctx) noexcept try {
    using radray::gpu::VertexFormat;
    using radray::gpu::VertexStepMode;
    auto* builtin = data.Library->Builtin("luciora:terrain");
    const auto* shader = builtin ? builtin->Find("luciora:rigid_depth", 0) : nullptr;
    if (!shader) return false;
    auto layout = data.Library->Layout(*shader, 0).Release();
    if (!layout) return false;
    RhiGraphicsKey key{};
    key.Shader = shader->Shader.get();
    key.ExplicitLayout = layout;
    key.Primitive.Cull = radray::gpu::CullMode::None;
    key.DepthStencil = radray::gpu::DepthStencilState{.Format = radray::gpu::TextureFormat::D32_FLOAT,
                                                      .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
    key.DepthStencil->DepthTestEnable = key.DepthStencil->DepthWriteEnable = true;
    key.VertexLayouts.push_back({0, StaticGeometryRegistry::kModelVertexStride, VertexStepMode::Vertex});
    key.VertexLayouts.push_back({1, sizeof(luciora_rigid_instance_desc), VertexStepMode::Instance});
    key.VertexAttributes.push_back({0, 0, "TEXCOORD", 0, VertexFormat::FLOAT32X3});
    for (uint32_t col = 0; col < 4; ++col) {
        key.VertexAttributes.push_back({1, uint32_t(offsetof(luciora_rigid_instance_desc, world_rel_matrix)) + 16 * col, "TEXCOORD", 1 + col, VertexFormat::FLOAT32X4});
    }
    data.Pipeline = data.Library->Graphics(key, nullptr).Get();
    auto group = layout->GetGroupLayout(0).Release();
    auto binding = shader->Shader->FindBinding("View");
    if (!group || !binding || !data.Pipeline) return false;
    auto view = FrameConstantBinding(binding->Reference.BindingId, ctx.ResolveBuffer(data.View));
    data.Parameters = ctx.GetSlot().AcquireParameterSet(group, {&view, 1}).Get();
    if (!data.Parameters) return false;
    data.IndexView = FrameIndexView(ctx.ResolveBuffer(data.Indices));
    for (auto& draw : data.Draws) {
        auto page = ctx.ResolveBuffer(draw.Page);
        auto instances = ctx.ResolveBuffer(data.Instances);
        page.Offset += draw.Batch->MeshOffset;
        page.Size = draw.Batch->MeshBytes;
        instances.Offset += draw.Batch->InstanceOffset;
        instances.Size = draw.Batch->InstanceBytes;
        draw.Streams[0] = {0, FrameVertexView(page)};
        draw.Streams[1] = {1, FrameVertexView(instances)};
    }
    return true;
} catch (...) {
    AbortUnexpectedException("RigidDepth::Prepare");
}

bool Record(const RigidDepth& data, radray::RDGRasterPassContext& ctx) noexcept {
    auto& encoder = ctx.GetEncoder();
    auto area = data.Area;
    encoder.SetViewport({float(area.X), float(area.Y), float(area.Width), float(area.Height), 0, 1});
    encoder.SetScissor(area);
    encoder.BindGraphicsPipelineState(data.Pipeline);
    encoder.BindShaderParameterSet(0, data.Parameters);
    encoder.BindIndexBuffer(data.IndexView);
    for (const auto& draw : data.Draws) {
        encoder.BindVertexBuffers(draw.Streams);
        encoder.DrawIndexed(draw.Batch->IndexCount, draw.Batch->Count, 0, 0, 0);
    }
    static const bool announced = []() {
        RADRAY_INFO_LOG("World rigid depth active");
        return true;
    }();
    (void)announced;
    return encoder.IsValid();
}
}  // namespace

bool AddRigidDepth(WorldGraph& graph, const CompiledWorldFrame& frame) {
    auto& scene = *frame.Scene;
    auto& memory = graph.Imports.Slot().GetMemoryResource();
    auto& builder = graph.Graph;
    auto view = scene.View();
    radray::Rect area{};
    for (const auto& node : frame.Nodes) {
        if (node.Domain == LUCIORA_WORLD_LIT && node.Draw && node.Draw->Instances()) {
            area = node.Pass->Area();
            break;
        }
    }
    for (uint32_t eye = 0; eye < scene.DepthViews(); ++eye) {
        auto draws = FrameArray<DepthBatch>(memory, frame.Rigid.size());
        size_t count = 0;
        for (auto* batch : frame.Rigid) {
            if (!(batch->Capabilities & LUCIORA_CAP_VERTEX_POSITION_KNOWN)) continue;
            auto& draw = draws[count++];
            draw.Batch = batch;
            draw.Page = builder.ImportPersistentOwned(radray::IntrusivePtr<radray::GpuBuffer>(batch->Mesh));
        }
        if (!count) return true;
        auto& params = FrameArray<compiler::TerrainParameters>(memory, 1).front();
        std::copy_n(view.projection, 16, params.Projection);
        std::copy_n(view.view_rotation, 16, params.Rotation);
        for (int j = 0; j < 4; ++j) {
            float x = view.view_rotation[j];
            view.view_rotation[j] = view.view_rotation[8 + j];
            view.view_rotation[8 + j] = -x;
        }
        auto constant = FrameConstantBuffer(builder, std::as_bytes(std::span{&params, 1}));
        auto depth = scene.DepthTarget(builder, eye, area.X + area.Width, area.Y + area.Height);
        const auto desc = *builder.GetTextureDescriptor(depth);
        auto pass = builder.AddRasterPass("Depth.Rigid", RigidDepth{&graph.Shaders, {0, 0, desc.Width, desc.Height}, draws.first(count), graph.Instances, scene.Indices(), constant}, Declare, Record, Prepare);
        pass.SetRenderArea({0, 0, desc.Width, desc.Height});
        pass.SetDepthStencil(depth, radray::gpu::TextureSyncState::DepthStencilWrite(), radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                             radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0, 0});
    }
    return true;
}
}  // namespace luciora
