#include <luciora/world/rigid_depth.h>

#include <luciora/abi/exception.h>
#include <luciora/geometry/static_geometry_registry.h>
#include <luciora/pipeline/luisa_pass.h>
#include <luciora/shader/builtin_terrain_shaders.h>
#include <luciora/shader/luisa_program.h>
#include <luciora/world/world_pipeline.h>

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
    LuisaRasterProgram<compiler::RigidDepthSignature> Program;
    LuisaBoundArgs BoundArgs;
    LuisaGlobalAllocation Globals;
    radray::Rect Area;
    std::span<DepthBatch> Draws;
    radray::RDGBufferHandle Instances, Indices;
    radray::gpu::GraphicsPipelineState* Pipeline{};
    LuisaPreparedBinding Prepared{};
    radray::gpu::IndexBufferView IndexView{};
};

void Declare(radray::RDGRasterPassBuilder& pass, RigidDepth& data) {
    using radray::gpu::BufferSyncState;
    DeclareLuisaRasterResources(pass, data.BoundArgs, data.Globals);
    pass.ReadBuffer(data.Instances, BufferSyncState::Vertex());
    pass.ReadBuffer(data.Indices, BufferSyncState::Index());
    for (auto& draw : data.Draws) pass.ReadBuffer(draw.Page, BufferSyncState::Vertex());
}

bool Prepare(RigidDepth& data, radray::RDGPrepareContext& ctx) noexcept try {
    using radray::gpu::VertexFormat;
    using radray::gpu::VertexStepMode;
    LuisaGraphicsKey key{};
    key.Primitive.Cull = radray::gpu::CullMode::None;
    key.DepthStencil = radray::gpu::DepthStencilState{
        .Format = radray::gpu::TextureFormat::D32_FLOAT,
        .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
    key.DepthStencil->DepthTestEnable = key.DepthStencil->DepthWriteEnable = true;
    key.VertexLayouts.push_back({0u, StaticGeometryRegistry::kModelVertexStride, VertexStepMode::Vertex});
    key.VertexLayouts.push_back({1u, sizeof(luciora_rigid_instance_desc), VertexStepMode::Instance});
    key.VertexAttributes.push_back({0u, 0u, "ATTR", 0u, VertexFormat::FLOAT32X3, 0u});
    for (uint32_t col = 0; col < 4u; ++col) {
        key.VertexAttributes.push_back({1u,
                                        uint32_t(offsetof(luciora_rigid_instance_desc, world_rel_matrix)) + 16u * col,
                                        "ATTR",
                                        1u + col,
                                        VertexFormat::FLOAT32X4,
                                        1u + col});
    }
    data.Pipeline = data.Program.Graphics(key);
    if (!data.Pipeline) return false;
    if (!PrepareLuisaBinding(ctx, data.BoundArgs, data.Globals, 0u, data.Prepared)) return false;
    data.IndexView = FrameIndexView(ctx.ResolveBuffer(data.Indices));
    for (auto& draw : data.Draws) {
        auto page = ctx.ResolveBuffer(draw.Page);
        auto instances = ctx.ResolveBuffer(data.Instances);
        page.Offset += draw.Batch->MeshOffset;
        page.Size = draw.Batch->MeshBytes;
        instances.Offset += draw.Batch->InstanceOffset;
        instances.Size = draw.Batch->InstanceBytes;
        draw.Streams[0] = {0u, FrameVertexView(page)};
        draw.Streams[1] = {1u, FrameVertexView(instances)};
    }
    return true;
} catch (...) {
    AbortUnexpectedException("RigidDepth::Prepare");
}

bool Record(const RigidDepth& data, radray::RDGRasterPassContext& ctx) noexcept {
    auto& encoder = ctx.GetEncoder();
    const auto area = data.Area;
    encoder.SetViewport({float(area.X), float(area.Y), float(area.Width), float(area.Height), 0, 1});
    encoder.SetScissor(area);
    encoder.BindGraphicsPipelineState(data.Pipeline);
    if (!BindPreparedLuisa(encoder, data.Prepared)) return false;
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
    auto program = graph.Luisa.Acquire(compiler::RigidDepthShaderDesc());
    if (!program) return false;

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
        const auto view = DepthView(scene.View(), eye);
        compiler::TerrainVertexParameters params{};
        std::copy_n(view.projection, 16, params.Projection);
        std::copy_n(view.view_rotation, 16, params.Rotation);
        auto boundArgs = BindLuisaArgs(program, params);
        const auto globals = AllocateLuisaGlobalBuffer(builder, *program.Object(), 1u);
        auto depth = scene.DepthTarget(builder, eye, area.X + area.Width, area.Y + area.Height);
        const auto desc = *builder.GetTextureDescriptor(depth);
        auto pass = builder.AddRasterPass(
            "Depth.Rigid",
            RigidDepth{program, std::move(boundArgs), globals, {0, 0, desc.Width, desc.Height}, draws.first(count), graph.Instances, scene.Indices()},
            Declare, Record, Prepare);
        pass.SetRenderArea({0, 0, desc.Width, desc.Height});
        pass.SetDepthStencil(depth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                             radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                             radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0, 0});
    }
    return true;
}
}  // namespace luciora
