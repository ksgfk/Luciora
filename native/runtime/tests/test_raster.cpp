#include <luciora/core/shader_binder.h>
#include <luciora/core/raster_limits.h>
#include <luciora/resources/resource_warehouse.h>
#include "features/ui_feature.h"
#include "resource_handles.h"

#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/readback_queue.h>
#include <radray/runtime/render_graph_pipeline.h>
#include <luisa/dsl/raster/raster_kernel.h>
#include <luisa/dsl/syntax.h>
#include <array>
#include <cstdio>
#include <exception>

struct VertexIndex {
    unsigned Id, Instance;
    static auto luisa_compute_member_attributes() { return std::array{luisa::compute::Attribute{"vertex_id", ""}, luisa::compute::Attribute{"instance_id", ""}}; }
};
LUISA_STRUCT(VertexIndex, Id, Instance){};

struct PullVertex {
    float X, Y, Z;
};
LUISA_STRUCT(PullVertex, X, Y, Z){};
static_assert(sizeof(PullVertex) == 12);

namespace {
namespace gpu = radray::gpu;
namespace dsl = luisa::compute;
namespace shader_codegen = luciora::shader_codegen;
using luciora::CreateDynamicStructuredBuffer, luciora::GlobalArgPacker, luciora::ndcYFlip, luciora::RasterProgram, luciora::ShaderAbiBinder;
using radray::AsyncReadbackQueue, radray::DeviceContext, radray::Environment, radray::FrameRunResult, radray::FrameScheduler, radray::FrameSlot;
using radray::RDGBufferHandle, radray::RDGBuilder, radray::RDGPrepareContext, radray::RDGRasterPassBuilder, radray::RDGRasterPassContext, radray::RDGUploadSource;
using radray::ReadbackResultInfo, radray::ReadbackStatus, radray::RenderGraphFramePipeline;
using dsl::AppData, dsl::BufferFloat, dsl::BufferVar, dsl::BufferView, dsl::Constant, dsl::Float, dsl::Float4, dsl::ImageFloat, dsl::Var;
using dsl::MeshFormat, dsl::PixelFormat, dsl::RasterStageKernel, dsl::SamplerAddress, dsl::SamplerFilter, dsl::VertexAttribute, dsl::VertexAttributeType;
using dsl::cast, dsl::make_float2, dsl::make_float4, dsl::make_uint2, dsl::raster_base_instance, dsl::raster_object_id, dsl::select;
constexpr uint32_t kWidth = 16, kHeight = 8;
constexpr auto kFormat = gpu::TextureFormat::RGBA8_UNORM;

#define CHECK(expr)                                                 \
    do {                                                            \
        if (!(expr)) {                                              \
            std::fprintf(stderr, "Line %d: %s\n", __LINE__, #expr); \
            return false;                                           \
        }                                                           \
    } while (false)

// Exercise abnormal adapter reports without depending on a particular driver or creating a GPU device.
bool CheckLimits() {
    RasterStageKernel vs = [](Var<VertexIndex> a) noexcept { return make_float4(cast<float>(a.Id), 0.f, 0.f, 1.f); };
    RasterStageKernel ps = [](Float4 p) noexcept { return p; };
    struct WaveCase {
        bool Supported;
        uint32_t Minimum, Maximum, Lower, Upper;
    };
    constexpr WaveCase kCases[]{
        {true, 0, 32, 32, 32},
        {true, 17, 0, 32, 32},
        {true, 3, UINT32_MAX, 4, 128},
        {true, 17, 96, 32, 64},
        {true, 32, 64, 32, 64},
        {true, 33, 48, 0, 0},
        {true, 64, 32, 0, 0},
        {true, 0, 0, 0, 0},
        {true, UINT32_MAX, 0, 0, 0},
        {true, 0, 2, 0, 0},
        {false, 32, 64, 0, 0},
    };
    for (auto c : kCases) {
        lc::dxil::DxilTarget target;
        luciora::detail::ConfigureWaveOps(target, c.Supported, c.Minimum, c.Maximum);
        CHECK(target.enable_wave_ops == (c.Lower != 0) && target.wave_lane_count_min == c.Lower && target.wave_lane_count_max == c.Upper);
        CHECK(shader_codegen::CompileRasterDxil({}, vs.function(), ps.function(), {}, target).Artifact);
    }

    VkPhysicalDeviceLimits limits{};
    limits.maxViewports = 1;
    limits.maxPushConstantsSize = 16;
    limits.maxVertexOutputComponents = 12;
    limits.maxFragmentInputComponents = 8;
    limits.maxFragmentOutputAttachments = 1;
    limits.maxFragmentCombinedOutputResources = 3;
    lc::raster::Interface io{.color_count = 1, .varying_locations = 2, .varying_components = 8, .fragment_storage_resources = 2};
    auto supported = [&] { return !luciora::detail::VulkanRasterLimitError(limits, io); };
    CHECK(supported());
    limits.maxVertexOutputComponents = 11;
    CHECK(!supported());
    limits.maxVertexOutputComponents = 3;
    CHECK(!supported());
    limits.maxVertexOutputComponents = 12;
    limits.maxFragmentInputComponents = 7;
    CHECK(!supported());
    limits.maxFragmentInputComponents = 8;
    io.varying_locations = 3;
    CHECK(!supported());
    io.varying_locations = 2;
    io.fragment_storage_resources = UINT32_MAX;
    CHECK(!supported());
    io.fragment_storage_resources = 3;
    CHECK(!supported());
    io.fragment_storage_resources = 1;
    io.color_count = 2;
    CHECK(!supported());
    return true;
}

struct Programs {
    std::unique_ptr<RasterProgram> Background, Mesh, Pull;

    bool Compile(ShaderAbiBinder& binder, gpu::GpuBackend backend) {
        std::string diagnostic;
        const auto flip = ndcYFlip(backend);
        const std::array colors{gpu::ColorTargetState::Default(kFormat)};
        const luciora::RasterState state{colors};
        Background = binder.CompileFullscreen(diagnostic);
        if (!Background) std::fprintf(stderr, "%s\n", diagnostic.c_str());
        CHECK(Background && !Background->Artifact().Global.TotalBytes);

        MeshFormat mesh;
        mesh.emplace_vertex_stream(std::array{VertexAttribute{VertexAttributeType::Position, PixelFormat::RGBA32F}});
        RasterStageKernel vs = [flip](Var<AppData> a) noexcept { return make_float4(a.position.x, a.position.y * flip, 0.f, 1.f); };
        RasterStageKernel ps = [](Float4 p, ImageFloat image, BufferFloat weights) noexcept {
            auto xy = make_uint2(p.xy());
            image.write(xy, make_float4(1.f - p.x + .5f, p.x - .5f, p.y - .5f, 1.f));
            weights.write(xy.y * 2u + xy.x, p.x - .5f);
            return make_float4(0.f, 0.f, 1.f, 1.f);
        };
        Mesh = binder.Compile(mesh, vs.function(), ps.function(), state, diagnostic);
        if (!Mesh) std::fprintf(stderr, "%s\n", diagnostic.c_str());
        CHECK(Mesh && Mesh->Artifact().Interface.mesh.stream_count == 1);

        RasterStageKernel pull = [](Var<VertexIndex> a, BufferVar<PullVertex> vertices, Float sign) noexcept {
            auto inRange = (a.Id >= 1u) & (a.Id <= 3u);
            auto v = vertices.read(select(0u, a.Id, inRange));
            auto valid = inRange & (vertices.size() == 4u) & (raster_object_id() == 17u) & (raster_base_instance() == 5u) & (a.Instance == 5u);
            return make_float4(v.X, v.Y * sign, v.Z, select(-1.f, 1.f, valid));
        };
        std::array<float, 1024> table{};
        for (size_t i = 0; i < table.size(); ++i) table[i] = float(i % 16) / 16.f;
        RasterStageKernel sample = [&](Float4 p, ImageFloat image, BufferFloat weights, Float intensity) noexcept {
            Constant<float> values{table};
            auto texel = image.sample(make_float2(.375f, .25f), SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
            auto border = image.sample(make_float2(-1.f, .25f), SamplerFilter::POINT, SamplerAddress::ZERO);
            return make_float4(texel.xy() * intensity * weights.read(0u), values[cast<unsigned>(p.x)] + texel.z, 1.f - border.w);
        };
        Pull = binder.Compile({}, pull.function(), sample.function(), state, diagnostic);
        if (!Pull) std::fprintf(stderr, "%s\n", diagnostic.c_str());
        CHECK(Pull && Pull->Artifact().Interface.mesh.deferred());
        CHECK(Pull->Artifact().Arguments[0].ElementStride == sizeof(PullVertex));
        if (backend == gpu::GpuBackend::Vulkan) CHECK(Pull->Artifact().ConstantUboBinding != shader_codegen::kNoSlot);
        GlobalArgPacker invalid{*Pull};
        CHECK(!invalid.Set(0, 1.f) && !invalid.Set(1, 1u) && !invalid.Set(99, 0.f));
        CHECK(!binder.Compile({}, pull.function(), sample.function(), {}, diagnostic) && !diagnostic.empty());
        const BufferView<float> capture{nullptr, 1, sizeof(float), 0, 1, 1};
        RasterStageKernel implicit = [&](Float4 p) noexcept { return p * capture->read(0u); };
        CHECK(!binder.Compile(mesh, vs.function(), implicit.function(), state, diagnostic));
        CHECK(diagnostic.find("implicit") != std::string::npos);
        return true;
    }
};

struct Draws {
    GlobalArgPacker Left, Right;
    RDGBufferHandle Indices;
};

class Offscreen final : public RenderGraphFramePipeline {
public:
    Offscreen(DeviceContext& device, const Programs& programs, AsyncReadbackQueue& reads, luciora::ResourceWarehouse& resources)
        : RenderGraphFramePipeline(device, 2), _programs(programs), _reads(reads), _resources(resources), _flip(ndcYFlip(device.GetDevice().GetBackend())) {}
    bool Built{};
    luciora::TextureViewRecord* Face{};
    luciora::UiFeature* Ui{};
    luciora::UiPacket Packet;

private:
    const Programs& _programs;
    AsyncReadbackQueue& _reads;
    luciora::ResourceWarehouse& _resources;
    float _flip;
    uint64_t _request{};

    void Wait(FrameSlot& slot) noexcept override { slot.GetQueue().Wait(); }
    void ExtractFrameData(FrameSlot&) noexcept override {}
    void SetupGraph(RDGBuilder& graph, FrameSlot& slot) noexcept override {
        Built = false;
        try {
            _resources.RecordPendingUploads(graph);
            Built = Build(graph);
        } catch (const std::exception& error) {
            std::fprintf(stderr, "Raster graph setup failed: %s\n", error.what());
        }
    }

    bool Build(RDGBuilder& graph) {
        ++_request;
        _reads.BeginFrame();
        const auto target = graph.CreateTexture({gpu::TextureDimension::Dim2D, kWidth, kHeight, 1, 1, 1, kFormat,
                                                 gpu::MemoryType::DeviceLocal, gpu::TextureUse::RenderTarget | gpu::TextureUse::CopySource});
        if (Ui) {
            CHECK(Packet.Fits(kWidth, kHeight) && Ui->Render(graph, _resources, target, {}, Packet));
            return _reads.EnqueueTexture(graph, _request, target);
        }
        const auto image = graph.CreateTexture({gpu::TextureDimension::Dim2D, 4, 4, 1, 2, 1, kFormat,
                                                gpu::MemoryType::DeviceLocal, gpu::TextureUse::UnorderedAccess | gpu::TextureUse::Resource});
        const auto depth = graph.CreateTexture({gpu::TextureDimension::Dim2D, 4, 4, 1, 1, 1, gpu::TextureFormat::D24_UNORM_S8_UINT,
                                                gpu::MemoryType::DeviceLocal, gpu::TextureUse::DepthStencilRead | gpu::TextureUse::Resource});
        const auto weights = graph.CreateBuffer({.Size = 16, .Usage = gpu::BufferUse::UnorderedAccess | gpu::BufferUse::Resource});
        static constexpr std::array<float, 12> kMesh{-1, -1, 0, 1, 3, -1, 0, 1, -1, 3, 0, 1};
        // Skip one element via SetBuffer and another via firstVertex or indices[1..3] + vertexOffset.
        static constexpr std::array<uint32_t, 4> kIndices{0, 3, 4, 5};
        static constexpr std::array<PullVertex, 5> kPositions{{{}, {}, {-1, -1, 0}, {3, -1, 0}, {-1, 0, 0}}};
        const auto vb = graph.CreateDynamicBuffer({sizeof(kMesh), gpu::BufferUse::Vertex, 16}, RDGUploadSource::BorrowedBytes(std::as_bytes(std::span{kMesh})));
        const auto ib = graph.CreateDynamicBuffer({sizeof(kIndices), gpu::BufferUse::Index, 4}, RDGUploadSource::BorrowedBytes(std::as_bytes(std::span{kIndices})));
        CHECK(!CreateDynamicStructuredBuffer<PullVertex>(graph, RDGUploadSource::BorrowedBytes(std::as_bytes(std::span{kIndices}))).IsValid());
        const auto vertices = CreateDynamicStructuredBuffer<PullVertex>(graph, RDGUploadSource::BorrowedBytes(std::as_bytes(std::span{kPositions})));
        CHECK(vb.IsValid() && ib.IsValid() && vertices.IsValid());
        struct FirstPass {
            GlobalArgPacker Background, Mesh;
            RDGBufferHandle VertexBuffer;
        };
        FirstPass first{GlobalArgPacker{*_programs.Background}, GlobalArgPacker{*_programs.Mesh}, vb};
        CHECK(first.Background.Upload(graph));
        CHECK(first.Mesh.SetTexture(0, image, 2) && first.Mesh.SetBuffer(1, weights) && !first.Mesh.Upload(graph));
        CHECK(first.Mesh.SetTexture(0, image, 1) && first.Mesh.Upload(graph));
        auto setupMesh = [&](RDGRasterPassBuilder& pass, FirstPass& data) {
            pass.WriteColor(0, target, gpu::LoadAction::Clear, gpu::StoreAction::Store, {{1, 0, 1, 1}});
            pass.ReadBuffer(vb, gpu::BufferSyncState::Vertex());
            data.Background.DeclareResources(pass);
            data.Mesh.DeclareResources(pass);
        };
        auto recordMesh = +[](const FirstPass& data, RDGRasterPassContext& ctx) noexcept {
            auto& enc = ctx.GetEncoder();
            enc.SetViewport({0, 0, kWidth, kHeight, 0, 1});
            enc.SetScissor({0, 0, kWidth, kHeight});
            CHECK(data.Background.Draw(enc, {3, 1}));
            enc.SetViewport({0, 0, 2, 2, 0, 1});
            CHECK(!data.Mesh.Draw(enc, {3, 1}));
            auto slice = ctx.ResolveBuffer(data.VertexBuffer);
            CHECK(slice.Buffer);
            const gpu::VertexBufferBinding binding{0, {slice.Buffer.Get(), slice.Offset, slice.Size}};
            CHECK(data.Mesh.Draw(enc, {3, 1}, 0, {&binding, 1}));
            return true;
        };
        auto prepareMesh = +[](FirstPass& data, RDGPrepareContext& ctx) noexcept { return data.Background.Prepare(ctx) && data.Mesh.Prepare(ctx); };
        graph.AddRasterPass("Mesh and UAVs", std::move(first), setupMesh, recordMesh, prepareMesh);

        Draws draws{GlobalArgPacker{*_programs.Pull}, GlobalArgPacker{*_programs.Pull}, ib};
        const auto rightImage = Face ? _resources.ImportToGraph(graph, *Face) : image;
        const auto desc = graph.GetTextureDescriptor(rightImage);
        CHECK(desc && desc->Dim == gpu::TextureDimension::Dim2D && desc->DepthOrArraySize == 1);
        for (auto* args : {&draws.Left, &draws.Right}) {
            CHECK(args->SetBuffer(0, vertices, {sizeof(PullVertex), 4 * sizeof(PullVertex)}) && args->Set(1, _flip));
            CHECK(args->SetTexture(2, image, 1) && args->SetBuffer(3, weights, {4, 4}));
            CHECK(!args->Upload(graph));  // Missing intensity. Retry with the original nonzero buffer subranges.
            CHECK(args->Set(4, args == &draws.Left ? 1.f : float(_request) * .25f));
            CHECK(args->SetTexture(2, depth) && !args->Upload(graph));
            CHECK(args->SetTexture(2, args == &draws.Right ? rightImage : image, 1) && args->Upload(graph));
            CHECK(!args->Set(1, 0.f) && !args->SetBuffer(0, vertices) && !args->SetTexture(2, depth) && !args->Upload(graph));
        }
        auto setupPull = [&](RDGRasterPassBuilder& pass, Draws& data) {
            pass.WriteColor(0, target, gpu::LoadAction::Load, gpu::StoreAction::Store);
            pass.ReadBuffer(data.Indices, gpu::BufferSyncState::Index());
            data.Left.DeclareResources(pass);
            data.Right.DeclareResources(pass);
        };
        auto recordPull = +[](const Draws& data, RDGRasterPassContext& ctx) noexcept {
            auto& enc = ctx.GetEncoder();
            enc.SetViewport({2, 0, kWidth - 2, kHeight, 0, 1});
            enc.SetScissor({2, 0, 6, kHeight});
            CHECK(data.Left.Draw(enc, {3, 1, 1, 5}, 17));
            enc.SetScissor({8, 0, 8, kHeight});
            const auto slice = ctx.ResolveBuffer(data.Indices);
            CHECK(slice.Buffer && slice.Offset <= UINT32_MAX);
            const gpu::IndexBufferView indices{slice.Buffer.Get(), static_cast<uint32_t>(slice.Offset), sizeof(uint32_t)};
            CHECK(data.Right.DrawIndexed(enc, {3, 1, 1, -2, 5}, indices, 17));
            return true;
        };
        auto preparePull = +[](Draws& data, RDGPrepareContext& ctx) noexcept { return data.Left.Prepare(ctx) && data.Right.Prepare(ctx); };
        graph.AddRasterPass("Programmable pulling", std::move(draws), setupPull, recordPull, preparePull);
        return _reads.EnqueueTexture(graph, _request, target);
    }
};

bool Run(gpu::GpuBackend backend) {
    auto env = Environment::Create(backend, true, "Luciora raster").Release();
    CHECK(env);
    auto device = DeviceContext::Create(*env).Release();
    CHECK(device);
    auto binder = ShaderAbiBinder::Create(*device, true);
    CHECK(binder);
    Programs programs;
    CHECK(programs.Compile(*binder, backend));
    AsyncReadbackQueue reads{device->GetDevice()};
    using namespace luciora;
    ResourceWarehouse resources{*device, true};
    UiFeature feature{*binder, device->GetDevice()};
    auto pipeline = radray::make_unique<Offscreen>(*device, programs, reads, resources);
    auto* offscreen = pipeline.get();
    auto scheduler = FrameScheduler::Create(*device, std::move(pipeline), 2).Release();
    CHECK(scheduler);
    const TextureRegion region{1, 5, 0, 0, 2, 2};
    std::array<uint32_t, 4> colors{};
    for (unsigned i = 1; i <= 4; ++i) {
        if (i == 3) {
            // Sample mip 1 of a nonzero face in the same graph as its upload, then reuse the cached face in frame 4.
            const TextureDesc cube{4, 4, 6, 2, gpu::TextureFormat::RGBA8_UNORM};
            const TextureViewDesc face{1, 1, 5, 1};
            TextureRecord* texture{};
            CHECK(resources.Create(cube, texture) == ResourceStatus::Ok);
            CHECK(resources.CreateView(*texture, face, offscreen->Face) == ResourceStatus::Ok);
            colors.fill(0xff008040);
            CHECK(resources.Upload(*scheduler, *texture, region, colors.data(), sizeof(colors), 8) == ResourceStatus::Ok);
            texture->Close();
        }
        if (i == 4) {
            auto& slot = scheduler->BeginFrame();
            CHECK(resources.Readback(*scheduler, *offscreen->Face, region, colors.data(), sizeof(colors)) == ResourceStatus::Error);
            CHECK(scheduler->GetCurrentSlot().Get() == &slot);
        }
        CHECK(scheduler->RunFrame() == FrameRunResult::Submitted && offscreen->Built);
        reads.MarkSubmitted(i);
    }
    offscreen->Face->Release();
    offscreen->Face = nullptr;
    scheduler->WaitIdle();
    for (unsigned i = 1; i <= 4; ++i) {
        ReadbackResultInfo info{};
        std::array<unsigned char, kWidth * kHeight * 4> pixels{};
        auto bytes = std::as_writable_bytes(std::span{pixels});
        CHECK(reads.Poll(i, 4, info, bytes.data(), bytes.size()) == ReadbackStatus::Ready);
        auto pixel = [&](unsigned x, unsigned y, int r, int g, int b) {
            auto p = &pixels[(y * kWidth + x) * 4];
            if (std::abs(p[0] - r) <= 1 && std::abs(p[1] - g) <= 1 && std::abs(p[2] - b) <= 1 && p[3] == 255) return true;
            std::fprintf(stderr, "frame %u (%u,%u): got %u %u %u %u expected %d %d %d 255\n", i, x, y, p[0], p[1], p[2], p[3], r, g, b);
            return false;
        };
        CHECK(pixel(0, 0, 0, 0, 255));
        CHECK(pixel(3, 0, 191, 64, 48));
        if (i < 3)
            CHECK(pixel(9, 0, 48 * i, 16 * i, 143));
        else
            CHECK(pixel(9, 0, 16 * i, 32 * i, 143));
        CHECK(pixel(3, 7, 0, 0, 0) && pixel(9, 7, 0, 0, 0));
    }
    const TextureDesc cube{1, 1, 6, 1, gpu::TextureFormat::RGBA8_UNORM};
    TextureRecord* pano{};
    CHECK(resources.Create(cube, pano) == ResourceStatus::Ok);
    for (uint32_t layer = 0; layer < 6; ++layer) {
        const TextureRegion face{0, layer, 0, 0, 1, 1};
        const auto color = 0xff000000u | (layer << 20);
        CHECK(resources.Upload(*scheduler, *pano, face, &color, 4, 4) == ResourceStatus::Ok);
    }
    const TextureDesc glyphDesc{2, 1, 1, 1, gpu::TextureFormat::R8_UNORM};
    const TextureRegion glyphRegion{0, 0, 0, 0, 2, 1};
    const TextureViewDesc viewDesc{0, 1, 0, 1};
    const uint8_t coverage[]{16, 192};
    TextureRecord* glyph{};
    TextureViewRecord* view{};
    CHECK(resources.Create(glyphDesc, glyph) == ResourceStatus::Ok);
    CHECK(resources.CreateView(*glyph, viewDesc, view) == ResourceStatus::Ok);
    CHECK(resources.Upload(*scheduler, *glyph, glyphRegion, coverage, sizeof(coverage), 2) == ResourceStatus::Ok);
    glyph->Close();
    std::array<luciora_ui_vertex, 8> quad{{{0, 0}, {0, 8}, {16, 8}, {16, 0}, {12, 0, 1}, {12, 4, 1}, {16, 4, 2}, {16, 0, 2}}};
    for (size_t i = 0; i < quad.size(); ++i) quad[i].Color = i < 4 ? 0x800000ff : 0xffffffff;
    std::array<luciora_ui_batch, 6> batches{};
    for (uint32_t i = 0; i < 5; ++i) batches[i] = {nullptr, int32_t(i * 2), 0, 2, 4, 0, 1, i, 0};
    batches[5] = {handle(view), 12, 0, 4, 4, 1, 1, LUCIORA_UI_OPAQUE, LUCIORA_UI_GRAYSCALE | LUCIORA_UI_REPEAT};
    luciora_ui_frame_desc ui{.PanoramaTexture = handle(pano), .VertexCount = 8, .Vertices = quad.data(), .Batches = batches.data(), .BatchCount = 6};
    ui.VertexCount = 4;
    CHECK(!offscreen->Packet.Snapshot(resources, ui));
    ui.VertexCount = 8;
    batches[5].ScissorX = -1;
    CHECK(!offscreen->Packet.Snapshot(resources, ui));
    batches[5].ScissorX = 12;
    offscreen->Ui = &feature;
    for (uint32_t i = 5; i <= 7; ++i) {
        if (i == 6) {
            ui.BlurRadius = 1;
            ui.BlurSplitBatch = 1;
        } else if (i == 7) {
            ui.BlurRadius = 0;
            ui.PanoramaSpinDegrees = 90;
        }
        CHECK(offscreen->Packet.Snapshot(resources, ui));
        CHECK(!offscreen->Packet.Snapshot(resources, ui) && !offscreen->Packet.Fits(15, 8));
        if (i == 7) {
            view->Release();
            pano->Close();
            batches = {};
            quad = {};
            ui = {};
        }
        CHECK(scheduler->RunFrame() == FrameRunResult::Submitted && offscreen->Built);
        offscreen->Packet.Reset();
        reads.MarkSubmitted(i);
        scheduler->WaitIdle();
        ReadbackResultInfo info{};
        std::array<uint32_t, kWidth * kHeight> pixels{};
        CHECK(reads.Poll(i, i, info, reinterpret_cast<std::byte*>(pixels.data()), sizeof(pixels)) == ReadbackStatus::Ready);
        // Mip zero, repeat across U=1, discard low coverage, replicate R into all four channels.
        CHECK((pixels[12] >> 24) == 255 && pixels[14] == 0xc0c0c0c0);
        if (i == 5) {
            CHECK(pixels[6 * kWidth + 8] == 0xff400000 && pixels[6 * kWidth] == 0xff100000 && pixels[6 * kWidth + 15] == 0xff000000);
            CHECK((pixels[0] & 255) == 128 && (pixels[2] & 255) == 128 && (pixels[4] & 255) == 255 && pixels[6] == 0x800000ff && (pixels[8] & 255) == 255);
        } else if (i == 6) {
            CHECK((pixels[4 * kWidth] & 255) > 0 && (pixels[4 * kWidth] & 255) < 128 && pixels[6] == 0x800000ff);
        } else {
            // A quarter turn moves the central ray from +Z to -X.
            CHECK(pixels[6 * kWidth + 8] == 0xff100000);
        }
    }
    return true;
}

// The native debug layer warns on an expected pipeline-library miss. Exercise the production cache separately.
bool CheckPipelineCache() {
    auto env = Environment::Create(gpu::GpuBackend::D3D12, false, "Luciora pipeline cache").Release();
    CHECK(env);
    auto device = DeviceContext::Create(*env).Release();
    CHECK(device);
    auto binder = ShaderAbiBinder::Create(*device, false);
    CHECK(binder);
    const auto empty = device->GetPipelineCacheData().size();
    std::string diagnostic;
    CHECK(binder->CompileFullscreen(diagnostic));
    const auto filled = device->GetPipelineCacheData().size();
    // Pipeline libraries are an optional D3D12 driver feature.
    CHECK(!empty || filled > empty);
    CHECK(binder->CompileFullscreen(diagnostic));
    CHECK(device->GetPipelineCacheData().size() == filled);
    std::printf("D3D12 pipeline library: %zu -> %zu bytes\n", empty, filled);
    return true;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    const std::string_view backend{argv[1]};
    if (backend == "limits") return CheckLimits() ? 0 : 1;
    if (backend == "d3d12-cache") return CheckPipelineCache() ? 0 : 1;
    if (backend == "vulkan") return Run(gpu::GpuBackend::Vulkan) ? 0 : 1;
    if (backend == "d3d12") return Run(gpu::GpuBackend::D3D12) ? 0 : 1;
    return 1;
}
