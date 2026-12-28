#include "world_depth_test.h"

#include <luciora/gpu.h>
#include <luciora/platform.h>

#include "abi/resource_handles.h"
#include "core/terrain_packer.h"
#include "core/visible_scene.h"
#include "geometry/static_geometry_registry.h"
#include "graph/frame_readbacks.h"
#include "graph/resource_uploads.h"
#include "graph/timestamp_queries.h"
#include "pipeline/luisa_pass.h"
#include "pipeline/raster_records.h"
#include "program/luisa_program.h"
#include "shader/titan_cull_shaders.h"
#include "shader/titan_pipeline_shaders.h"
#include "tape/command_tape.h"
#include "world/titan_cull.h"
#include "world/world_pipeline.h"
#include "world/world_renderer.h"

#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/gpu_device.h>
#include <radray/runtime/gpu_env.h>
#include <radray/runtime/gpu_resource.h>
#include <radray/runtime/rdg.h>
#include <radray/runtime/render_graph_pipeline.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace luciora {
namespace {

constexpr uint32_t kWidth = 64u;
constexpr uint32_t kHeight = 64u;
constexpr uint32_t kAtlasSize = 16u;
constexpr uint32_t kAtlasMips = 5u;

#define CHECK(expr)                                                                            \
    do {                                                                                       \
        if (!(expr)) {                                                                         \
            std::fprintf(stderr, "world_depth_test: %s failed on line %d\n", #expr, __LINE__); \
            return false;                                                                      \
        }                                                                                      \
    } while (0)

struct QuadSpec {
    std::array<std::array<float, 3>, 4> Pos{};
    std::array<std::array<float, 2>, 4> Uv{};
    uint8_t R{220u};
    uint8_t G{40u};
    uint8_t B{40u};
    uint8_t Alpha{255u};
};

struct DrawSpec {
    uint32_t Layer{1u};  // 1=SOLID, 2=CUTOUT, 3=TRANSLUCENT; |4 = ExtendedColor
    uint32_t Kind{3u};   // 3=DrawIndirect, 1=DrawSeparate
    radray::Rect Scissor{0, 0, kWidth, kHeight};
    uint8_t AtlasFormat{28u};  // linear min/mag/mip (4|8|16)
    luciora_gpu_texture_sampling AtlasSampling{0u, kAtlasMips, 1000.0f, 4u};
};

struct FrameSpec {
    uint64_t Epoch{1u};
    uint32_t DepthViews{0u};
    bool UseCanvas{false};
    bool ExtendedColorContext{false};
    uint32_t ContextAtlasFormat{28u};
    luciora_gpu_texture_sampling ContextAtlasSampling{0u, kAtlasMips, 1000.0f, 4u};
    std::vector<luciora_terrain_section_desc> Updates;
    std::vector<uint32_t> Visible;
    std::vector<DrawSpec> Draws;
    bool AppendOffscreenDepthPass{false};
    bool ReadColor{false};
    bool ReadMainDepth{false};
    uint32_t ReadExtraDepthView{UINT32_MAX};
};

struct FrameReadout {
    std::vector<uint8_t> Color;
    std::vector<float> MainDepth;
    std::vector<float> ExtraDepth;
    uint32_t ExtraWidth{};
    uint32_t ExtraHeight{};
};

void WriteU32(std::vector<uint8_t>& buf, size_t offset, uint32_t value) {
    std::memcpy(buf.data() + offset, &value, sizeof(value));
}

void WriteF32(std::vector<uint8_t>& buf, size_t offset, float value) {
    std::memcpy(buf.data() + offset, &value, sizeof(value));
}

void AppendBytes(std::vector<radray::byte>& out, const void* data, size_t size) {
    const auto* ptr = static_cast<const radray::byte*>(data);
    out.insert(out.end(), ptr, ptr + size);
}

template <class T>
void AppendPod(std::vector<radray::byte>& out, const T& value) {
    AppendBytes(out, &value, sizeof(T));
}

void Pad8(std::vector<radray::byte>& out) {
    while ((out.size() % 8u) != 0u) {
        out.push_back(radray::byte{0});
    }
}

luciora_world_view_desc MakeBaseView() {
    luciora_world_view_desc view{};
    view.struct_size = sizeof(view);
    // OpenGL-style reversed-Z infinite projection matching Minecraft 26.4.1 (m[5] = +1, m[11] = -1, m[14] = 0.1).
    view.projection[0] = 1.0f;
    view.projection[5] = 1.0f;
    view.projection[11] = -1.0f;
    view.projection[14] = 0.1f;
    for (int i = 0; i < 16; i += 5) {
        view.view_rotation[i] = 1.0f;
        view.inv_view_rotation[i] = 1.0f;
    }
    view.fog_color[0] = 0.0f;
    view.fog_color[1] = 0.0f;
    view.fog_color[2] = 0.0f;
    view.fog_color[3] = 0.0f;
    view.fog_distances[0] = 1000.0f;
    view.fog_distances[1] = 2000.0f;
    view.fog_distances[2] = 1000.0f;
    view.fog_distances[3] = 2000.0f;
    return view;
}

// Front-of-camera quad at z = -d (facing +Z, CW in framebuffer space).
QuadSpec MakeFrontQuad(float d, float px0, float py0, float px1, float py1, uint8_t alpha = 255u) {
    const float x0 = d * (2.0f * px0 / float(kWidth) - 1.0f);
    const float x1 = d * (2.0f * px1 / float(kWidth) - 1.0f);
    const float y0 = d * (2.0f * py0 / float(kHeight) - 1.0f);
    const float y1 = d * (2.0f * py1 / float(kHeight) - 1.0f);
    QuadSpec q{};
    // Bottom-left -> Top-left -> Top-right -> Bottom-right in framebuffer coords -> CW front-facing.
    q.Pos[0] = {x0, y1, -d};
    q.Pos[1] = {x0, y0, -d};
    q.Pos[2] = {x1, y0, -d};
    q.Pos[3] = {x1, y1, -d};
    q.Uv[0] = {0.0f, 1.0f};
    q.Uv[1] = {0.0f, 0.0f};
    q.Uv[2] = {1.0f, 0.0f};
    q.Uv[3] = {1.0f, 1.0f};
    q.Alpha = alpha;
    return q;
}

// Rear-of-camera quad at z = +d (visible in DepthView(view, 2), facing -Z, CW in view-2 framebuffer space).
QuadSpec MakeRearQuad(float d, float px0, float py0, float px1, float py1, uint8_t alpha = 255u) {
    const float xLeft = d * (1.0f - 2.0f * px0 / float(kWidth));
    const float xRight = d * (1.0f - 2.0f * px1 / float(kWidth));
    const float yTop = d * (2.0f * py0 / float(kHeight) - 1.0f);
    const float yBot = d * (2.0f * py1 / float(kHeight) - 1.0f);
    QuadSpec q{};
    q.Pos[0] = {xLeft, yBot, d};
    q.Pos[1] = {xLeft, yTop, d};
    q.Pos[2] = {xRight, yTop, d};
    q.Pos[3] = {xRight, yBot, d};
    q.Uv[0] = {0.0f, 1.0f};
    q.Uv[1] = {0.0f, 0.0f};
    q.Uv[2] = {1.0f, 0.0f};
    q.Uv[3] = {1.0f, 1.0f};
    q.Alpha = alpha;
    return q;
}

bool AppendSectionToHeap(
    std::vector<uint8_t>& heapBytes,
    uint32_t sectionId,
    const std::array<int32_t, 3>& origin,
    luciora_terrain_layer layerKind,
    luciora_gpu_terrain_layout layout,
    bool extendedColor,
    std::span<const QuadSpec> quads,
    uint64_t heapResourceId,
    luciora_terrain_section_desc& outSection) {
    const uint32_t faceCount = static_cast<uint32_t>(quads.size());
    std::vector<uint8_t> raw(uint64_t(faceCount) * (kVanillaRawHeaderBytes + kVanillaRawBakedQuadBytes), 0u);
    std::array<float, 3> minP{1e9f, 1e9f, 1e9f};
    std::array<float, 3> maxP{-1e9f, -1e9f, -1e9f};
    for (uint32_t i = 0u; i < faceCount; ++i) {
        const auto& q = quads[i];
        const size_t hBase = size_t(i) * kVanillaRawHeaderBytes;
        // Grid offset (0, 0, 0) encoded as 7 in each lane.
        WriteU32(raw, hBase + 0u, 7u | (7u << 8u) | (7u << 16u));
        WriteU32(raw, hBase + 4u, uint32_t(q.Alpha) | (uint32_t(q.R) << 8u) | (uint32_t(q.G) << 16u) | (uint32_t(q.B) << 24u));
        WriteU32(raw, hBase + 8u, 0xFFFFFFFFu);
        WriteU32(raw, hBase + 12u, 0xF0F0F0F0u);
        WriteU32(raw, hBase + 16u, 0xF0F0F0F0u);
        WriteU32(raw, hBase + 20u, i);

        const size_t qBase = size_t(faceCount) * kVanillaRawHeaderBytes + size_t(i) * kVanillaRawBakedQuadBytes;
        for (uint32_t c = 0u; c < 4u; ++c) {
            const float lx = q.Pos[c][0] - float(origin[0]);
            const float ly = q.Pos[c][1] - float(origin[1]);
            const float lz = q.Pos[c][2] - float(origin[2]);
            minP[0] = std::min(minP[0], lx);
            minP[1] = std::min(minP[1], ly);
            minP[2] = std::min(minP[2], lz);
            maxP[0] = std::max(maxP[0], lx);
            maxP[1] = std::max(maxP[1], ly);
            maxP[2] = std::max(maxP[2], lz);
            const size_t vBase = qBase + size_t(c) * 32u;
            WriteF32(raw, vBase + 0u, lx);
            WriteF32(raw, vBase + 4u, ly);
            WriteF32(raw, vBase + 8u, lz);
            WriteF32(raw, vBase + 12u, q.Uv[c][0]);
            WriteF32(raw, vBase + 16u, q.Uv[c][1]);
            WriteU32(raw, vBase + 20u, 0xFFFFFFFFu);
        }
    }

    while ((heapBytes.size() % 16u) != 0u) heapBytes.push_back(0u);
    const uint64_t byteOffset = heapBytes.size();

    outSection = {};
    outSection.struct_size = sizeof(outSection);
    outSection.section_id = sectionId;
    outSection.origin[0] = origin[0];
    outSection.origin[1] = origin[1];
    outSection.origin[2] = origin[2];
    outSection.layer_count = 1u;

    auto& layer = outSection.layers[0];
    layer.struct_size = sizeof(layer);
    layer.heap_resource_id = heapResourceId;
    layer.layer = layerKind;
    layer.face_count = faceCount;
    layer.index_count = faceCount * 6u;
    layer.byte_offset = byteOffset;
    layer.face_texel_offset = static_cast<uint32_t>(byteOffset / 16u);

    if (layout == LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW) {
        heapBytes.insert(heapBytes.end(), raw.begin(), raw.end());
        layer.format = LUCIORA_TERRAIN_VANILLA_PACKED;
        layer.byte_size = raw.size();
        layer.baked_texel_offset = static_cast<uint32_t>((byteOffset + uint64_t(faceCount) * kVanillaRawHeaderBytes) / 16u);
        layer.buckets[6] = {0u, faceCount};
        for (int a = 0; a < 3; ++a) {
            outSection.min_xyz[a] = minP[a];
            outSection.max_xyz[a] = maxP[a];
        }
        return true;
    }

    uint64_t packedBytes = 0u;
    if (!MeasureTerrainLayer(layout, layerKind, raw.size(), faceCount, packedBytes)) return false;
    std::vector<uint8_t> packed(packedBytes, 0u);
    luciora_gpu_pack_terrain_result res{};
    const uint32_t packFlags = extendedColor ? LUCIORA_GPU_PACK_EXTENDED_COLOR : LUCIORA_GPU_PACK_NONE;
    if (!PackTerrainLayer(layout, layerKind, packFlags, raw.data(), raw.size(), faceCount, packed.data(), packed.size(), res)) {
        return false;
    }
    heapBytes.insert(heapBytes.end(), packed.begin(), packed.begin() + static_cast<ptrdiff_t>(res.packed_bytes));
    layer.format = static_cast<luciora_terrain_format>(res.format);
    layer.byte_size = res.packed_bytes;
    if (res.format == LUCIORA_TERRAIN_TITAN_CLUSTER_SOA) {
        const uint64_t dictOff = uint64_t(faceCount) * (kTitanHotQuadBytes + kTitanColdQuadBytes);
        layer.baked_texel_offset = static_cast<uint32_t>((byteOffset + dictOff) / 16u);
    } else {
        layer.baked_texel_offset = 0u;
    }
    for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) {
        layer.buckets[b] = res.buckets[b];
    }
    for (int a = 0; a < 3; ++a) {
        outSection.min_xyz[a] = res.bounds[a];
        outSection.max_xyz[a] = res.bounds[a + 3];
    }
    return true;
}

class TestFramePipeline final : public radray::RenderGraphFramePipeline {
public:
    TestFramePipeline(
        radray::DeviceContext& device,
        radray::unique_ptr<LuisaShaderRuntime> luisa,
        radray::unique_ptr<StaticGeometryRegistry> staticGeometry)
        : radray::RenderGraphFramePipeline(device, 1u, 4u << 20),
          _luisa(std::move(luisa)),
          _staticGeometry(std::move(staticGeometry)) {}

    LuisaShaderRuntime& Luisa() noexcept { return *_luisa; }
    const StaticGeometryRegistry& StaticGeometry() const noexcept { return *_staticGeometry; }

    struct RunParams {
        FrameTapePlan* Tape{};
        FrameTimestamps* Timestamps{};
        FrameReadbacks* Readbacks{};
        const luciora_gpu_texture* ReadColorTex{};
        const luciora_gpu_texture* ReadMainDepthTex{};
        uint32_t ReadExtraDepthView{UINT32_MAX};
        radray::gpu::Buffer* ColorReadback{};
        radray::gpu::Buffer* MainDepthReadback{};
        radray::gpu::Buffer* ExtraDepthReadback{};
        uint32_t ExtraWidth{};
        uint32_t ExtraHeight{};
        bool Ok{};
        bool (*SetupHook)(void* userData, radray::RDGBuilder& graph, radray::FrameSlot& slot){};
        void* HookData{};
    };

    RunParams* Active{};

    void Wait(radray::FrameSlot& slot) noexcept override { slot.WaitCompletion(); }
    void ExtractFrameData(radray::FrameSlot&) noexcept override {}

    void SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot& slot) noexcept override {
        auto& params = *Active;
        if (params.SetupHook) {
            params.Ok = params.SetupHook(params.HookData, graph, slot);
            return;
        }
        params.Timestamps->Reset(graph);
        FrameTextureImports imports{graph, slot, _luisa->Caps()};
        params.Ok = params.Tape->Replay(
            graph, imports, *_luisa, *params.Timestamps, *params.Readbacks, {}, _terrainIndices);
        if (!params.Ok) return;

        auto copyTex = [&](radray::RDGTextureHandle src, radray::gpu::Buffer* dstBuf, bool depth) {
            if (!src.IsValid() || !dstBuf) return;
            const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
            struct CopyData {
                radray::RDGTextureHandle Tex;
                radray::RDGBufferHandle Buf;
                bool Depth;
                radray::gpu::Texture* Image{};
            };
            auto pass = graph.AddCopyPass(
                "TestReadbackCopy",
                CopyData{src, dst, depth},
                +[](const CopyData& d, radray::RDGCopyPassContext& ctx) noexcept {
                    const auto slice = ctx.ResolveBuffer(d.Buf);
                    auto& cmd = ctx.GetCommandBuffer();
                    const auto aspect = d.Depth ? radray::gpu::TextureAspect::Depth : radray::gpu::TextureAspect::Color;
                    cmd.CopyTextureToBuffer(slice.Buffer.Get(), slice.Offset, d.Image, {0u, 1u, 0u, 1u, aspect});
                    return cmd.IsValid();
                },
                +[](CopyData& d, radray::RDGPrepareContext& ctx) noexcept {
                    d.Image = &ctx.Resolve(d.Tex);
                    return true;
                });
            pass.ReadTexture(src, {0u, 1u, 0u, 1u}).WriteBuffer(dst);
            graph.MarkOutput(dst);
        };

        if (params.ReadColorTex && params.ColorReadback) {
            copyTex(imports.Import(params.ReadColorTex), params.ColorReadback, false);
        }
        if (params.ReadMainDepthTex && params.MainDepthReadback) {
            copyTex(imports.Import(params.ReadMainDepthTex), params.MainDepthReadback, true);
        }
        if (params.ReadExtraDepthView < 4u && params.ExtraDepthReadback) {
            auto* scene = params.Tape->WorldFrame().Scene;
            if (scene) {
                const auto handle = scene->DepthTargetHandle(params.ReadExtraDepthView);
                if (handle.IsValid()) {
                    const auto desc = graph.GetTextureDescriptor(handle);
                    if (desc) {
                        params.ExtraWidth = desc->Width;
                        params.ExtraHeight = desc->Height;
                    }
                    copyTex(handle, params.ExtraDepthReadback, true);
                }
            }
        }
    }

    bool SubmitFrame(radray::FrameSlot& slot, radray::RDGSubmitPlan& plan) noexcept override {
        if (!Active || !Active->Ok) return false;
        const auto signal = slot.ReserveCompletionSignal();
        if (!signal) return false;
        plan.AddSignalFence(signal->Target, signal->Value);
        return plan.Submit(slot.GetQueue());
    }

private:
    radray::unique_ptr<LuisaShaderRuntime> _luisa;
    radray::unique_ptr<StaticGeometryRegistry> _staticGeometry;
    radray::IntrusivePtr<radray::GpuBuffer> _terrainIndices;
};

struct TestHarness {
    radray::unique_ptr<radray::Environment> Env;
    radray::unique_ptr<radray::DeviceContext> DeviceCtx;
    radray::unique_ptr<radray::FrameScheduler> Scheduler;
    TestFramePipeline* Pipeline{};
    luciora_gpu_renderer* FakeOwner{reinterpret_cast<luciora_gpu_renderer*>(uintptr_t(0x1000))};

    luciora_gpu_texture AtlasTex{};
    luciora_gpu_texture LightTex{};
    luciora_gpu_texture ColorTex{};
    luciora_gpu_texture DepthTex{};
    luciora_gpu_texture OffscreenDepthTex{};
    luciora_gpu_buffer HeapBuf{};

    radray::unique_ptr<radray::gpu::Buffer> ColorReadback;
    radray::unique_ptr<radray::gpu::Buffer> MainDepthReadback;
    radray::unique_ptr<radray::gpu::Buffer> ExtraDepthReadback;
    uint32_t ReadbackPitch{};

    VisibleScene Scene;
    radray::unique_ptr<TapeCompiler> Tape;
    FrameTimestamps Timestamps;
    FrameReadbacks Readbacks;

    static bool Create(radray::gpu::GpuBackend backend, radray::unique_ptr<TestHarness>& out) {
        auto h = radray::make_unique<TestHarness>();
        h->Env = radray::Environment::Create(backend, true, "LucioraWorldDepthTest").Release();
        if (!h->Env) return false;
        h->DeviceCtx = radray::DeviceContext::Create(*h->Env, radray::gpu::NativeSurfaceHandle{}).Release();
        if (!h->DeviceCtx) return false;

        const auto caps = QueryDeviceCaps(h->DeviceCtx->GetDevice());
        auto luisa = LuisaShaderRuntime::Create(*h->DeviceCtx, caps, "");
        if (!luisa) return false;
        radray::unique_ptr<StaticGeometryRegistry> staticGeo;
        if (!StaticGeometryRegistry::Create(h->DeviceCtx->GetDevice(), caps.MaxBufferSize, staticGeo)) return false;

        auto pipe = radray::make_unique<TestFramePipeline>(*h->DeviceCtx, std::move(luisa), std::move(staticGeo));
        h->Pipeline = pipe.get();
        h->Scheduler = radray::FrameScheduler::Create(*h->DeviceCtx, std::move(pipe), 1u).Release();
        if (!h->Scheduler) return false;

        auto& device = h->DeviceCtx->GetDevice();
        const auto initTex = [&](luciora_gpu_texture& outTex, const radray::GpuTextureDescriptor& desc, uint32_t flags) {
            outTex.Owner = h->FakeOwner;
            outTex.Live = true;
            outTex.Desc = desc;
            outTex.Flags = flags;
            outTex.Texture = radray::GpuTexture::Create(device, desc).Release();
            return static_cast<bool>(outTex.Texture);
        };

        using radray::gpu::TextureDimension;
        using radray::gpu::TextureFormat;
        using radray::gpu::TextureUse;

        if (!initTex(h->AtlasTex,
                     {.Dim = TextureDimension::Dim2D,
                      .Width = kAtlasSize,
                      .Height = kAtlasSize,
                      .ArrayLayers = 1u,
                      .MipLevels = kAtlasMips,
                      .Format = TextureFormat::RGBA8_UNORM,
                      .Usage = TextureUse::Resource | TextureUse::CopyDestination},
                     0u)) {
            return false;
        }
        if (!initTex(h->LightTex,
                     {.Dim = TextureDimension::Dim2D,
                      .Width = 16u,
                      .Height = 16u,
                      .ArrayLayers = 1u,
                      .MipLevels = 1u,
                      .Format = TextureFormat::RGBA8_UNORM,
                      .Usage = TextureUse::Resource | TextureUse::CopyDestination},
                     0u)) {
            return false;
        }
        if (!initTex(h->ColorTex,
                     {.Dim = TextureDimension::Dim2D,
                      .Width = kWidth,
                      .Height = kHeight,
                      .ArrayLayers = 1u,
                      .MipLevels = 1u,
                      .Format = TextureFormat::RGBA8_UNORM,
                      .Usage = TextureUse::RenderTarget | TextureUse::Resource | TextureUse::CopySource | TextureUse::CopyDestination | TextureUse::PixelLocal},
                     LUCIORA_GPU_TEXTURE_ATTACHMENT | LUCIORA_GPU_TEXTURE_READBACK)) {
            return false;
        }
        if (!initTex(h->DepthTex,
                     {.Dim = TextureDimension::Dim2D,
                      .Width = kWidth,
                      .Height = kHeight,
                      .ArrayLayers = 1u,
                      .MipLevels = 1u,
                      .Format = TextureFormat::D32_FLOAT,
                      .Usage = TextureUse::DepthStencilWrite | TextureUse::DepthStencilRead | TextureUse::Resource | TextureUse::CopySource | TextureUse::CopyDestination | TextureUse::PixelLocal},
                     LUCIORA_GPU_TEXTURE_ATTACHMENT | LUCIORA_GPU_TEXTURE_READBACK)) {
            return false;
        }
        if (!initTex(h->OffscreenDepthTex,
                     {.Dim = TextureDimension::Dim2D,
                      .Width = 8u,
                      .Height = 8u,
                      .ArrayLayers = 1u,
                      .MipLevels = 1u,
                      .Format = TextureFormat::D32_FLOAT,
                      .Usage = TextureUse::DepthStencilWrite | TextureUse::DepthStencilRead | TextureUse::Resource | TextureUse::CopySource | TextureUse::CopyDestination | TextureUse::PixelLocal},
                     LUCIORA_GPU_TEXTURE_ATTACHMENT)) {
            return false;
        }

        const uint64_t rowBytes = uint64_t(kWidth) * 4u;
        const uint64_t pitchAlign = std::lcm(uint64_t(4u), std::max<uint64_t>(4u, caps.TextureDataPitchAlignment));
        h->ReadbackPitch = static_cast<uint32_t>((rowBytes + pitchAlign - 1u) / pitchAlign * pitchAlign);
        const uint64_t readbackSize = uint64_t(h->ReadbackPitch) * kHeight;
        auto makeReadback = [&]() {
            return device
                .CreateBuffer({.Size = readbackSize,
                               .Memory = radray::gpu::MemoryType::HostReadBack,
                               .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                .Release();
        };
        h->ColorReadback = makeReadback();
        h->MainDepthReadback = makeReadback();
        h->ExtraDepthReadback = makeReadback();
        if (!h->ColorReadback || !h->MainDepthReadback || !h->ExtraDepthReadback) return false;

        // Allocate a reusable 64 KB terrain heap buffer.
        h->HeapBuf.Owner = h->FakeOwner;
        h->HeapBuf.Live = true;
        h->HeapBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
        h->HeapBuf.Size = 65536u;
        h->HeapBuf.Gpu = radray::GpuBuffer::Create(
                             device,
                             {.Size = h->HeapBuf.Size,
                              .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                             .Release();
        if (!h->HeapBuf.Gpu) return false;

        out = std::move(h);
        return true;
    }

    ~TestHarness() {
        if (Scheduler) Scheduler->WaitIdle();
    }

    bool UploadStaticTextures(WorldPipeline& worldPipe) {
        std::vector<radray::byte> cmds;
        std::vector<radray::byte> uploadData;

        // Upload 5-mip 16x16 atlas: mip 0 left opaque / right transparent; mips 1..4 all opaque.
        for (uint32_t mip = 0u; mip < kAtlasMips; ++mip) {
            const uint32_t dim = std::max(1u, kAtlasSize >> mip);
            const uint64_t offset = uploadData.size();
            for (uint32_t y = 0u; y < dim; ++y) {
                for (uint32_t x = 0u; x < dim; ++x) {
                    const uint8_t alpha = (mip == 0u && x >= dim / 2u) ? 0u : 255u;
                    const uint8_t px[4]{220u, 40u, 40u, alpha};
                    AppendBytes(uploadData, px, 4u);
                }
            }
            struct WireUploadCmd {
                uint32_t Op, Size;
                luciora_gpu_texture* Id;
                uint32_t Mip, Layer, X, Y, W, H;
                uint32_t Pitch, Reserved;
                uint64_t Offset;
            } cmd{4u, sizeof(WireUploadCmd), &AtlasTex, mip, 0u, 0u, 0u, dim, dim, dim * 4u, 0u, offset};
            AppendPod(cmds, cmd);
        }

        // Upload 16x16 white lightmap.
        {
            const uint64_t offset = uploadData.size();
            const std::vector<uint8_t> white(16u * 16u * 4u, 255u);
            AppendBytes(uploadData, white.data(), white.size());
            struct WireUploadCmd {
                uint32_t Op, Size;
                luciora_gpu_texture* Id;
                uint32_t Mip, Layer, X, Y, W, H;
                uint32_t Pitch, Reserved;
                uint64_t Offset;
            } cmd{4u, sizeof(WireUploadCmd), &LightTex, 0u, 0u, 0u, 0u, 16u, 16u, 64u, 0u, offset};
            AppendPod(cmds, cmd);
        }

        return ExecuteBatch(worldPipe, cmds, uploadData, false, false, UINT32_MAX, nullptr);
    }

    bool UploadHeap(WorldPipeline& worldPipe, std::span<const uint8_t> data) {
        std::vector<radray::byte> cmds;
        std::vector<radray::byte> uploadData;
        AppendBytes(uploadData, data.data(), data.size());
        struct WireWriteBufferCmd {
            uint32_t Op, Size;
            luciora_gpu_buffer* Id;
            uint64_t Offset;
            uint64_t ByteSize;
            uint64_t UploadOffset;
        } cmd{8u, sizeof(WireWriteBufferCmd), &HeapBuf, 0u, data.size(), 0u};
        AppendPod(cmds, cmd);
        return ExecuteBatch(worldPipe, cmds, uploadData, false, false, UINT32_MAX, nullptr);
    }

    bool RunWorldFrame(WorldPipeline& worldPipe, const FrameSpec& spec, FrameReadout& out) {
        std::vector<radray::byte> cmds;
        const auto appendPhase = [&](uint32_t phase) {
            struct PhaseCmd {
                uint32_t Op, Size, Phase, Reserved;
            } p{25u, sizeof(PhaseCmd), phase, 0u};
            AppendPod(cmds, p);
        };

        appendPhase(1u);

        // Build Opcode::Scene (26)
        {
            const luciora_world_view_desc view = MakeBaseView();
            WorldFrameContext ctx{};
            ctx.Block = &AtlasTex;
            ctx.Lightmap = &LightTex;
            ctx.MainDepth = &DepthTex;
            ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
            ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
            ctx.AtlasSamplerFormat = spec.ContextAtlasFormat;
            ctx.TerrainFlags = spec.ExtendedColorContext ? 1u : 0u;
            ctx.AtlasSampling = spec.ContextAtlasSampling;

            std::vector<radray::byte> corePayload;
            AppendPod(corePayload, view);
            Pad8(corePayload);
            AppendPod(corePayload, ctx);

            struct ResEntry {
                uint64_t Id;
                luciora_gpu_buffer* Buf;
            } resEntry{1u, &HeapBuf};
            std::vector<radray::byte> resPayload;
            AppendPod(resPayload, resEntry);

            std::vector<radray::byte> deltaPayload;
            const uint32_t updatedBytes = static_cast<uint32_t>(spec.Updates.size() * sizeof(luciora_terrain_section_desc));
            const uint32_t visibleBytes = static_cast<uint32_t>(spec.Visible.size() * sizeof(uint32_t));
            const uint32_t removedBytes = 0u;
            const uint32_t deltaReserved = 0u;
            AppendPod(deltaPayload, updatedBytes);
            AppendPod(deltaPayload, visibleBytes);
            AppendPod(deltaPayload, removedBytes);
            AppendPod(deltaPayload, deltaReserved);
            if (!spec.Updates.empty()) {
                AppendBytes(deltaPayload, spec.Updates.data(), updatedBytes);
            }
            if (!spec.Visible.empty()) {
                AppendBytes(deltaPayload, spec.Visible.data(), visibleBytes);
            }

            std::vector<radray::byte> sceneBody;
            auto appendChunk = [&](uint32_t tag, const std::vector<radray::byte>& payload) {
                struct ChunkHdr {
                    uint32_t Tag, PayloadBytes;
                } hdr{tag, static_cast<uint32_t>(payload.size())};
                AppendPod(sceneBody, hdr);
                sceneBody.insert(sceneBody.end(), payload.begin(), payload.end());
                Pad8(sceneBody);
            };
            appendChunk(1u, corePayload);
            appendChunk(2u, resPayload);
            appendChunk(3u, deltaPayload);

            struct SceneEnvelope {
                uint32_t Op, TotalSize;
                uint64_t Epoch;
                uint32_t Options, ChunkCount;
                int64_t Now, Fade;
            } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), spec.Epoch, spec.DepthViews, 3u, 1000, 0};
            AppendPod(cmds, env);
            cmds.insert(cmds.end(), sceneBody.begin(), sceneBody.end());
        }

        // Main world pass (BeginCanvas for Titan or BeginPass for Vanilla)
        {
            wire::Pass pass{};
            pass.Opcode = spec.UseCanvas ? 28u : 12u;
            pass.Size = sizeof(wire::Pass) + 2u * sizeof(wire::Attachment);
            pass.Colors = 1u;
            pass.Depth = 1u;
            pass.Area = {0, 0, kWidth, kHeight};
            AppendPod(cmds, pass);

            wire::Attachment colorAtt{};
            colorAtt.View = {&ColorTex, 0u, 0u};
            colorAtt.Clear = 1u;
            colorAtt.Value = {{0.05f, 0.1f, 0.25f, 1.0f}};
            AppendPod(cmds, colorAtt);

            wire::Attachment depthAtt{};
            depthAtt.View = {&DepthTex, 0u, 0u};
            depthAtt.Clear = 1u;
            depthAtt.Value = {{0.0f, 0.0f, 0.0f, 0.0f}};
            AppendPod(cmds, depthAtt);

            for (const auto& draw : spec.Draws) {
                WorldDraw domain{};
                domain.Opcode = 27u;
                domain.Size = sizeof(WorldDraw);
                domain.Domain = LUCIORA_WORLD_LIT;
                domain.Layer = draw.Layer;
                domain.Atlas = 0u;
                domain.Light = 1u;
                domain.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                domain.Semantic = static_cast<uint32_t>(SemanticKind::ManagedTerrain);
                domain.Sky = UINT32_MAX;
                domain.Clouds = UINT32_MAX;
                domain.CloudsDepth = UINT32_MAX;
                domain.Water = UINT32_MAX;
                domain.Overlay = UINT32_MAX;
                AppendPod(cmds, domain);

                wire::Draw d{};
                d.Opcode = 14u;
                d.Size = sizeof(wire::Draw) + 2u * sizeof(wire::Binding);
                d.Kind = draw.Kind;
                d.Count = 1u;
                d.Instances = 1u;
                d.Scissor = draw.Scissor;
                d.Bindings = 2u;
                AppendPod(cmds, d);

                wire::Binding bAtlas{};
                bAtlas.Resource = reinterpret_cast<uint64_t>(&AtlasTex);
                bAtlas.Kind = 5u;
                bAtlas.Format = draw.AtlasFormat;
                bAtlas.Slot = 0u;
                bAtlas.Routing = 0u;
                bAtlas.Sampling = draw.AtlasSampling;
                AppendPod(cmds, bAtlas);

                wire::Binding bLight{};
                bLight.Resource = reinterpret_cast<uint64_t>(&LightTex);
                bLight.Kind = 5u;
                bLight.Format = 12u;
                bLight.Slot = 1u;
                bLight.Routing = 0u;
                bLight.Sampling = {0u, 1u, 0.0f, 1u};
                AppendPod(cmds, bLight);
            }

            struct EndPassCmd {
                uint32_t Op, Size;
            } endPass{13u, sizeof(EndPassCmd)};
            AppendPod(cmds, endPass);
        }

        // Optional adversarial 8x8 offscreen depth pass in phase == 1 (must NOT hijack ExtraDepthOnly!).
        if (spec.AppendOffscreenDepthPass) {
            wire::Pass offPass{};
            offPass.Opcode = 12u;
            offPass.Size = sizeof(wire::Pass) + sizeof(wire::Attachment);
            offPass.Colors = 0u;
            offPass.Depth = 1u;
            offPass.Area = {0, 0, 8u, 8u};
            AppendPod(cmds, offPass);

            wire::Attachment offDepth{};
            offDepth.View = {&OffscreenDepthTex, 0u, 0u};
            offDepth.Clear = 1u;
            offDepth.Value = {{0.0f, 0.0f, 0.0f, 0.0f}};
            AppendPod(cmds, offDepth);

            struct EndPassCmd {
                uint32_t Op, Size;
            } endPass{13u, sizeof(EndPassCmd)};
            AppendPod(cmds, endPass);
        }

        appendPhase(2u);

        return ExecuteBatch(worldPipe, cmds, {}, spec.ReadColor, spec.ReadMainDepth, spec.ReadExtraDepthView, &out);
    }

    bool ExecuteBatch(
        WorldPipeline& worldPipe,
        const std::vector<radray::byte>& cmds,
        const std::vector<radray::byte>& uploadData,
        bool readColor,
        bool readMainDepth,
        uint32_t readExtraDepthView,
        FrameReadout* out) {
        auto& slot = Scheduler->BeginFrame();
        if (!Tape) {
            Tape = radray::make_unique<TapeCompiler>(slot);
        } else {
            Tape->Reset();
        }
        Tape->Pipeline = &worldPipe;

        luciora_gpu_batch_desc batch{};
        batch.struct_size = sizeof(batch);
        batch.commands = cmds.data();
        batch.command_bytes = cmds.size();
        batch.uploads = uploadData.empty() ? nullptr : uploadData.data();
        batch.upload_bytes = uploadData.size();

        if (!Tape->Compile(batch, FakeOwner, Pipeline->Luisa(), Pipeline->StaticGeometry(), Scene, Readbacks, Timestamps)) {
            std::fprintf(stderr, "world_depth_test: TapeCompiler::Compile failed\n");
            return false;
        }

        TestFramePipeline::RunParams params{};
        params.Tape = Tape.get();
        params.Timestamps = &Timestamps;
        params.Readbacks = &Readbacks;
        params.ReadColorTex = readColor ? &ColorTex : nullptr;
        params.ReadMainDepthTex = readMainDepth ? &DepthTex : nullptr;
        params.ReadExtraDepthView = readExtraDepthView;
        params.ColorReadback = readColor ? ColorReadback.get() : nullptr;
        params.MainDepthReadback = readMainDepth ? MainDepthReadback.get() : nullptr;
        params.ExtraDepthReadback = readExtraDepthView < 4u ? ExtraDepthReadback.get() : nullptr;
        Pipeline->Active = &params;

        const auto run = Scheduler->RunFrame();
        Scheduler->WaitIdle();
        Pipeline->Active = nullptr;
        if (run == radray::FrameRunResult::DeviceLost || !params.Ok) {
            std::fprintf(stderr, "world_depth_test: FrameScheduler::RunFrame failed\n");
            return false;
        }

        if (out) {
            const uint64_t readSize = uint64_t(ReadbackPitch) * kHeight;
            if (readColor) {
                CHECK(ColorReadback->InvalidateMappedRange({0u, readSize}));
                const auto* src = static_cast<const uint8_t*>(ColorReadback->GetMappedData().Get());
                out->Color.resize(size_t(kWidth) * kHeight * 4u);
                for (uint32_t y = 0u; y < kHeight; ++y) {
                    std::memcpy(out->Color.data() + size_t(y) * kWidth * 4u, src + size_t(y) * ReadbackPitch, kWidth * 4u);
                }
            }
            if (readMainDepth) {
                CHECK(MainDepthReadback->InvalidateMappedRange({0u, readSize}));
                const auto* src = static_cast<const uint8_t*>(MainDepthReadback->GetMappedData().Get());
                out->MainDepth.resize(size_t(kWidth) * kHeight);
                for (uint32_t y = 0u; y < kHeight; ++y) {
                    std::memcpy(out->MainDepth.data() + size_t(y) * kWidth, src + size_t(y) * ReadbackPitch, kWidth * 4u);
                }
            }
            if (readExtraDepthView < 4u) {
                out->ExtraWidth = params.ExtraWidth;
                out->ExtraHeight = params.ExtraHeight;
                CHECK(ExtraDepthReadback->InvalidateMappedRange({0u, readSize}));
                const auto* src = static_cast<const uint8_t*>(ExtraDepthReadback->GetMappedData().Get());
                out->ExtraDepth.resize(size_t(kWidth) * kHeight);
                for (uint32_t y = 0u; y < kHeight; ++y) {
                    std::memcpy(out->ExtraDepth.data() + size_t(y) * kWidth, src + size_t(y) * ReadbackPitch, kWidth * 4u);
                }
            }
        }
        return true;
    }
};

bool RunBackendTests(radray::gpu::GpuBackend backend, const char* backendName) {
    radray::unique_ptr<TestHarness> h;
    if (!TestHarness::Create(backend, h)) {
        std::fprintf(stderr, "world_depth_test: failed initializing %s backend\n", backendName);
        return false;
    }

    auto vanilla = WorldPipeline::Create("luciora:vanilla");
    auto titan = WorldPipeline::Create("luciora:titan");
    CHECK(vanilla && titan);
    CHECK(titan->Configure(R"({"autoExposure":false,"exposureEv":0.0,"bloomStrength":0.0,"viewTransform":"clamp"})"));
    CHECK(h->UploadStaticTextures(*vanilla));

    const bool hasBindless = h->Pipeline->Luisa().Caps().DescriptorIndexing;

    // -------------------------------------------------------------------------
    // Suite 1: Vanilla partial scissor + DrawSeparate (Kind=1) + repeated split-scissor draws
    // -------------------------------------------------------------------------
    {
        std::vector<uint8_t> heap;
        luciora_terrain_section_desc frontSec{};
        const QuadSpec fullFront = MakeFrontQuad(2.0f, 0.0f, 0.0f, float(kWidth), float(kHeight));
        CHECK(AppendSectionToHeap(heap, 1u, {-2, -2, -2}, LUCIORA_SOLID, LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW, false,
                                  {&fullFront, 1u}, 1u, frontSec));
        CHECK(h->UploadHeap(*vanilla, heap));

        // 1A: Partial scissor (0,0,32,64) with DrawIndirect (Kind=3)
        FrameSpec f1a{};
        f1a.Epoch = 10u;
        f1a.Updates = {frontSec};
        f1a.Visible = {1u};
        f1a.Draws = {{1u, 3u, {0, 0, 32u, kHeight}}};
        f1a.ReadColor = true;
        f1a.ReadMainDepth = true;
        FrameReadout r1a{};
        CHECK(h->RunWorldFrame(*vanilla, f1a, r1a));
        CHECK(r1a.MainDepth[32u * kWidth + 16u] > 0.04f);
        CHECK(r1a.MainDepth[32u * kWidth + 48u] == 0.0f);
        CHECK(r1a.Color[(32u * kWidth + 16u) * 4u + 0u] > 150u);
        CHECK(r1a.Color[(32u * kWidth + 48u) * 4u + 0u] < 30u);

        // 1B: Partial scissor (32,0,32,64) with DrawSeparate (Kind=1, non-MDI)
        FrameSpec f1b{};
        f1b.Epoch = 10u;
        f1b.Visible = {1u};
        f1b.Draws = {{1u, 1u, {32, 0, 32u, kHeight}}};
        f1b.ReadMainDepth = true;
        FrameReadout r1b{};
        CHECK(h->RunWorldFrame(*vanilla, f1b, r1b));
        CHECK(r1b.MainDepth[32u * kWidth + 16u] == 0.0f);
        CHECK(r1b.MainDepth[32u * kWidth + 48u] > 0.04f);

        // 1C: Repeated SOLID draws in one pass with split scissors [0..16) and [48..64)
        FrameSpec f1c{};
        f1c.Epoch = 10u;
        f1c.Visible = {1u};
        f1c.Draws = {
            {1u, 3u, {0, 0, 16u, kHeight}},
            {1u, 3u, {48, 0, 16u, kHeight}},
        };
        f1c.ReadMainDepth = true;
        FrameReadout r1c{};
        CHECK(h->RunWorldFrame(*vanilla, f1c, r1c));
        CHECK(r1c.MainDepth[32u * kWidth + 8u] > 0.04f);
        CHECK(r1c.MainDepth[32u * kWidth + 32u] == 0.0f);
        CHECK(r1c.MainDepth[32u * kWidth + 56u] > 0.04f);
    }

    // -------------------------------------------------------------------------
    // Suite 2: Titan TITAN_CLUSTER_SOA DrawSeparate (Kind=1) + partial scissor (VisBuffer) + split scissor (ForwardOrdered0A)
    // -------------------------------------------------------------------------
    if (hasBindless) {
        std::vector<uint8_t> heap;
        luciora_terrain_section_desc frontSec{};
        const QuadSpec fullFront = MakeFrontQuad(2.0f, 0.0f, 0.0f, float(kWidth), float(kHeight));
        CHECK(AppendSectionToHeap(heap, 1u, {-2, -2, -2}, LUCIORA_SOLID, LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                  {&fullFront, 1u}, 1u, frontSec));
        CHECK(h->UploadHeap(*titan, heap));

        // 2A: Single TITAN_CLUSTER_SOA SOLID draw with Kind=1 (DrawSeparate, non-MDI) + partial scissor (0,0,32,64)
        FrameSpec f2a{};
        f2a.Epoch = 20u;
        f2a.UseCanvas = true;
        f2a.Updates = {frontSec};
        f2a.Visible = {1u};
        f2a.Draws = {{1u, 1u, {0, 0, 32u, kHeight}}};
        f2a.ReadColor = true;
        f2a.ReadMainDepth = true;
        FrameReadout r2a{};
        CHECK(h->RunWorldFrame(*titan, f2a, r2a));
        CHECK(r2a.MainDepth[32u * kWidth + 16u] > 0.04f);
        CHECK(r2a.MainDepth[32u * kWidth + 48u] == 0.0f);

        // 2B: Repeated TITAN_CLUSTER_SOA SOLID draws with split scissors [0..16) and [48..64) -> Titan.ForwardOrdered0A
        FrameSpec f2b{};
        f2b.Epoch = 20u;
        f2b.UseCanvas = true;
        f2b.Visible = {1u};
        f2b.Draws = {
            {1u, 1u, {0, 0, 16u, kHeight}},
            {1u, 1u, {48, 0, 16u, kHeight}},
        };
        f2b.ReadMainDepth = true;
        FrameReadout r2b{};
        CHECK(h->RunWorldFrame(*titan, f2b, r2b));
        CHECK(r2b.MainDepth[32u * kWidth + 8u] > 0.04f);
        CHECK(r2b.MainDepth[32u * kWidth + 32u] == 0.0f);
        CHECK(r2b.MainDepth[32u * kWidth + 56u] > 0.04f);
    }

    // -------------------------------------------------------------------------
    // Suite 3: CUTOUT Extra-Depth sampling parity (alpha holes + distant mip + ExtendedColor + offscreen isolation)
    // Tested on both Vanilla (VANILLA_PACKED) and Titan (TITAN_CLUSTER_SOA).
    // -------------------------------------------------------------------------
    const auto runCutoutParity = [&](WorldPipeline& pipe, luciora_gpu_terrain_layout layout, bool useCanvas, uint64_t baseEpoch) -> bool {
        std::vector<uint8_t> heap;
        luciora_terrain_section_desc frontCutout{};
        luciora_terrain_section_desc rearNearCutout{};
        luciora_terrain_section_desc rearFarCutout{};
        luciora_terrain_section_desc rearExtCutout{};

        const QuadSpec qFront = MakeFrontQuad(2.0f, 0.0f, 0.0f, 16.0f, 16.0f, 255u);
        // Near rear quad: 16x16 pixels [8..24) x [8..24) at z=+2 -> samples mip 0 (left opaque, right hole).
        const QuadSpec qRearNear = MakeRearQuad(2.0f, 8.0f, 8.0f, 24.0f, 24.0f, 255u);
        // Distant rear quad: 4x4 pixels [40..44) x [40..44) at z=+8 -> samples mip 2 (all opaque, whereas mip 0 right is transparent!).
        const QuadSpec qRearFar = MakeRearQuad(8.0f, 40.0f, 40.0f, 44.0f, 44.0f, 255u);
        // ExtendedColor rear quad: 8x8 pixels [48..56) x [8..16) at z=+2 with face alpha=64 (<0.5).
        const QuadSpec qRearExt = MakeRearQuad(2.0f, 48.0f, 8.0f, 56.0f, 16.0f, 64u);

        CHECK(AppendSectionToHeap(heap, 1u, {-2, -2, -2}, LUCIORA_CUTOUT, layout, false, {&qFront, 1u}, 1u, frontCutout));
        CHECK(AppendSectionToHeap(heap, 2u, {0, -2, 2}, LUCIORA_CUTOUT, layout, false, {&qRearNear, 1u}, 1u, rearNearCutout));
        CHECK(AppendSectionToHeap(heap, 3u, {-4, 0, 8}, LUCIORA_CUTOUT, layout, false, {&qRearFar, 1u}, 1u, rearFarCutout));
        CHECK(h->UploadHeap(pipe, heap));

        // 3A: Direct main-view CUTOUT draw -> DepthTarget(2) inherits real LINEAR+mip+aniso sampler from the main draw.
        FrameSpec direct{};
        direct.Epoch = baseEpoch;
        direct.DepthViews = 4u;
        direct.UseCanvas = useCanvas;
        direct.Updates = {frontCutout, rearNearCutout, rearFarCutout};
        direct.Visible = {1u};
        direct.Draws = {{2u, 3u, {0, 0, kWidth, kHeight}, 28u, {0u, kAtlasMips, 1000.0f, 4u}}};
        direct.ReadExtraDepthView = 2u;
        FrameReadout rDirect{};
        CHECK(h->RunWorldFrame(pipe, direct, rDirect));
        CHECK(rDirect.ExtraWidth == kWidth && rDirect.ExtraHeight == kHeight);

        // Near rear quad: left opaque > 0, right alpha=0 hole == 0.
        CHECK(rDirect.ExtraDepth[16u * kWidth + 11u] > 0.04f);
        CHECK(rDirect.ExtraDepth[16u * kWidth + 20u] == 0.0f);
        // Distant rear quad: right side samples mip 2 (opaque) -> depth > 0!
        CHECK(rDirect.ExtraDepth[42u * kWidth + 43u] > 0.01f);

        // 3B: Pure-sky synthesized ExtraDepthOnly (NO main CUTOUT draw!) + adversarial 8x8 offscreen depth pass in phase == 1.
        FrameSpec synth{};
        synth.Epoch = baseEpoch;
        synth.DepthViews = 4u;
        synth.UseCanvas = useCanvas;
        synth.Visible = {};
        synth.Draws = {};
        synth.AppendOffscreenDepthPass = true;
        synth.ReadExtraDepthView = 2u;
        FrameReadout rSynth{};
        CHECK(h->RunWorldFrame(pipe, synth, rSynth));
        // Must preserve full 64x64 extent (NOT hijacked by 8x8 offscreen pass!).
        CHECK(rSynth.ExtraWidth == kWidth && rSynth.ExtraHeight == kHeight);
        // Near alpha hole and distant mip must match direct main-view CUTOUT depth pixel-for-pixel!
        CHECK(rSynth.ExtraDepth[16u * kWidth + 11u] > 0.04f);
        CHECK(rSynth.ExtraDepth[16u * kWidth + 20u] == 0.0f);
        CHECK(rSynth.ExtraDepth[42u * kWidth + 43u] > 0.01f);
        CHECK(rSynth.ExtraDepth == rDirect.ExtraDepth);

        // 3C: ExtendedColor parity on pure-sky ExtraDepthOnly (VANILLA_PACKED evaluates ExtendedColor dynamically in shader).
        if (layout == LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW) {
            std::vector<uint8_t> extHeap;
            CHECK(AppendSectionToHeap(extHeap, 4u, {-2, -2, 2}, LUCIORA_CUTOUT, layout, true, {&qRearExt, 1u}, 1u, rearExtCutout));
            CHECK(h->UploadHeap(pipe, extHeap));

            FrameSpec extOff{};
            extOff.Epoch = baseEpoch + 1u;
            extOff.DepthViews = 4u;
            extOff.UseCanvas = useCanvas;
            extOff.ExtendedColorContext = false;
            extOff.Updates = {rearExtCutout};
            extOff.ReadExtraDepthView = 2u;
            FrameReadout rExtOff{};
            CHECK(h->RunWorldFrame(pipe, extOff, rExtOff));
            // Left of rearExtCutout (u < 0.5 -> opaque atlas, face alpha=64 ignored when ExtendedColor=0) -> depth > 0.
            CHECK(rExtOff.ExtraDepth[12u * kWidth + 50u] > 0.04f);

            FrameSpec extOn = extOff;
            extOn.Updates.clear();
            extOn.ExtendedColorContext = true;
            FrameReadout rExtOn{};
            CHECK(h->RunWorldFrame(pipe, extOn, rExtOn));
            // Same geometry with ExtendedColor=1 -> face alpha 64/255 = 0.25 < 0.5 -> discarded (depth == 0)!
            CHECK(rExtOn.ExtraDepth[12u * kWidth + 50u] == 0.0f);
        }
        return true;
    };

    CHECK(runCutoutParity(*vanilla, LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW, false, 30u));
    if (hasBindless) {
        CHECK(runCutoutParity(*titan, LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, true, 40u));

        // ---------------------------------------------------------------------
        // Suite 4: [P2-3] Bindless 360-degree resident page pre-registration + PackResidentClusters
        // Page A holds the front visible section; Page B holds a behind-camera resident section
        // (omitted from main visible list) with non-zero byte_offset, >64-quad multi-bucket layout,
        // and skipped non-empty bucket verification.
        // ---------------------------------------------------------------------
        {
            luciora_gpu_buffer rearHeapBuf{};
            rearHeapBuf.Owner = h->FakeOwner;
            rearHeapBuf.Live = true;
            rearHeapBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
            rearHeapBuf.Size = 65536u;
            rearHeapBuf.Gpu = radray::GpuBuffer::Create(
                                  h->DeviceCtx->GetDevice(),
                                  {.Size = rearHeapBuf.Size,
                                   .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                                  .Release();
            CHECK(rearHeapBuf.Gpu);

            luciora_gpu_buffer unregHeapBuf{};
            unregHeapBuf.Owner = h->FakeOwner;
            unregHeapBuf.Live = true;
            unregHeapBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
            unregHeapBuf.Size = 65536u;
            unregHeapBuf.Gpu = radray::GpuBuffer::Create(
                                   h->DeviceCtx->GetDevice(),
                                   {.Size = unregHeapBuf.Size,
                                    .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                                   .Release();
            CHECK(unregHeapBuf.Gpu);

            // Page A: 1 front quad at z = -2.
            std::vector<uint8_t> pageA;
            luciora_terrain_section_desc frontSec{};
            const QuadSpec frontQuad = MakeFrontQuad(2.0f, 0.0f, 0.0f, 16.0f, 16.0f);
            CHECK(AppendSectionToHeap(pageA, 1u, {0, 0, -2}, LUCIORA_SOLID,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                      {&frontQuad, 1u}, 1u, frontSec));

            // Page B: 64-byte leading padding (non-zero byte_offset) + 65 +Y quads (bucket 2) + 1 sloped quad (bucket 6).
            std::vector<uint8_t> pageB(64u, 0u);
            std::vector<QuadSpec> rearQuads;
            rearQuads.reserve(66u);
            for (uint32_t i = 0u; i < 65u; ++i) {
                const float ox = float(i % 8u);
                const float oz = 4.0f + float(i / 8u);
                QuadSpec q{};
                // +Y axial quad (facing +Y, CW winding check matches FaceBuckets bucket 2).
                q.Pos[0] = {ox + 0.0625f, 1.0f, oz + 0.0625f};
                q.Pos[1] = {ox + 0.0625f, 1.0f, oz + 0.9375f};
                q.Pos[2] = {ox + 0.9375f, 1.0f, oz + 0.9375f};
                q.Pos[3] = {ox + 0.9375f, 1.0f, oz + 0.0625f};
                q.Uv[0] = {0.0f, 0.0f};
                q.Uv[1] = {0.0f, 1.0f};
                q.Uv[2] = {1.0f, 1.0f};
                q.Uv[3] = {1.0f, 0.0f};
                rearQuads.push_back(q);
            }
            {
                QuadSpec sloped{};
                sloped.Pos[0] = {0.0f, 0.0f, 4.0f};
                sloped.Pos[1] = {1.0f, 0.5f, 4.0f};
                sloped.Pos[2] = {1.0f, 1.0f, 5.0f};
                sloped.Pos[3] = {0.0f, 0.5f, 5.0f};
                sloped.Uv[0] = {0.0f, 0.0f};
                sloped.Uv[1] = {1.0f, 0.0f};
                sloped.Uv[2] = {1.0f, 1.0f};
                sloped.Uv[3] = {0.0f, 1.0f};
                rearQuads.push_back(sloped);
            }
            luciora_terrain_section_desc rearSec{};
            CHECK(AppendSectionToHeap(pageB, 2u, {0, 0, 4}, LUCIORA_SOLID,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                      rearQuads, 2u, rearSec));
            CHECK(rearSec.layers[0].byte_offset == 64u);
            CHECK(rearSec.layers[0].buckets[2].quad_count == 65u);
            CHECK(rearSec.layers[0].buckets[6].quad_count == 1u);

            // Build Scene TLV referencing both Page A (id=1) and Page B (id=2); only front section (1) is visible.
            const luciora_world_view_desc view = MakeBaseView();
            WorldFrameContext ctx{};
            ctx.Block = &h->AtlasTex;
            ctx.Lightmap = &h->LightTex;
            ctx.MainDepth = &h->DepthTex;
            ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
            ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
            ctx.AtlasSamplerFormat = 28u;
            ctx.AtlasSampling = {0u, kAtlasMips, 1000.0f, 4u};

            std::vector<radray::byte> corePayload;
            AppendPod(corePayload, view);
            Pad8(corePayload);
            AppendPod(corePayload, ctx);

            struct ResEntry {
                uint64_t Id;
                luciora_gpu_buffer* Buf;
            };
            std::vector<radray::byte> resPayload;
            AppendPod(resPayload, ResEntry{1u, &h->HeapBuf});
            AppendPod(resPayload, ResEntry{2u, &rearHeapBuf});
            AppendPod(resPayload, ResEntry{3u, &unregHeapBuf});

            const luciora_terrain_section_desc updates[]{frontSec, rearSec};
            const uint32_t visible[]{1u};
            std::vector<radray::byte> deltaPayload;
            const uint32_t updatedBytes = static_cast<uint32_t>(sizeof(updates));
            const uint32_t visibleBytes = static_cast<uint32_t>(sizeof(visible));
            const uint32_t zero = 0u;
            AppendPod(deltaPayload, updatedBytes);
            AppendPod(deltaPayload, visibleBytes);
            AppendPod(deltaPayload, zero);
            AppendPod(deltaPayload, zero);
            AppendBytes(deltaPayload, updates, updatedBytes);
            AppendBytes(deltaPayload, visible, visibleBytes);

            std::vector<radray::byte> sceneBody;
            auto appendChunk = [&](uint32_t tag, const std::vector<radray::byte>& payload) {
                struct ChunkHdr {
                    uint32_t Tag, PayloadBytes;
                } hdr{tag, static_cast<uint32_t>(payload.size())};
                AppendPod(sceneBody, hdr);
                sceneBody.insert(sceneBody.end(), payload.begin(), payload.end());
                Pad8(sceneBody);
            };
            appendChunk(1u, corePayload);
            appendChunk(2u, resPayload);
            appendChunk(3u, deltaPayload);

            struct SceneEnvelope {
                uint32_t Op, TotalSize;
                uint64_t Epoch;
                uint32_t Options, ChunkCount;
                int64_t Now, Fade;
            } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), 77u, 0u, 3u, 1000, 0};
            std::vector<radray::byte> sceneBytes;
            AppendPod(sceneBytes, env);
            sceneBytes.insert(sceneBytes.end(), sceneBody.begin(), sceneBody.end());

            struct HookState {
                TestHarness* Harness{};
                std::span<const radray::byte> SceneBytes;
                std::span<const uint8_t> PageB;
                luciora_terrain_section_desc FrontSec{};
                luciora_terrain_section_desc RearSec{};
                luciora_gpu_buffer* UnregBuf{};
            } hook{h.get(), sceneBytes, pageB, frontSec, rearSec, &unregHeapBuf};

            TestFramePipeline::RunParams params{};
            params.HookData = &hook;
            params.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                auto* st = static_cast<HookState*>(ud);
                auto& memory = slot.GetMemoryResource();
                VisibleScene localScene;
                WorldRenderer world;
                if (!world.Capture(memory, st->SceneBytes, localScene, st->Harness->FakeOwner, st->Harness->Pipeline->Luisa())) {
                    return false;
                }
                // UploadBindless must pre-register Page B from the 360-degree resident scene even though only Page A is visible.
                if (!world.UploadBindless(graph)) return false;
                if (world.TerrainPageCount() != 2u) {
                    std::fprintf(stderr, "world_depth_test: expected 2 pre-registered bindless pages, got %u\n", world.TerrainPageCount());
                    return false;
                }

                // Collect behind-camera section skipping non-empty bucket 2 (only bucket 6 enabled).
                std::pmr::vector<VisibleLayer> rearLayers(&memory);
                const int32_t bMin[]{-1, -1, 3};
                const int32_t bMax[]{10, 4, 14};
                world.RawScene()->CollectResidentAabb(bMin, bMax, 1u << 6u, LUCIORA_SOLID, rearLayers);
                if (rearLayers.size() != 1u || rearLayers[0].Section->section_id != 2u) return false;

                std::span<shaders::TitanClusterInstanceData> outClusters;
                if (!world.PackResidentClusters(memory, rearLayers, false, outClusters)) return false;
                if (outClusters.size() != 1u) return false;
                if (outClusters[0].PageSlot >= world.TerrainPageCount()) return false;

                // Confirm front Page A and behind-camera Page B got distinct pre-registered slots.
                std::span<shaders::TitanClusterInstanceData> frontClusters;
                VisibleLayer frontLayer{&st->FrontSec, &st->FrontSec.layers[0], 0x7Fu, 0u};
                if (!world.PackResidentClusters(memory, {&frontLayer, 1u}, false, frontClusters)) return false;
                if (frontClusters.size() != 1u || frontClusters[0].PageSlot == outClusters[0].PageSlot) return false;

                // Read the real 16B ClusterTable word directly from Page B using ClusterTexelOffset.
                const uint64_t bytePos = uint64_t(outClusters[0].ClusterTexelOffset) * 16u;
                if (bytePos + 16u > st->PageB.size()) return false;
                uint32_t word[4]{};
                std::memcpy(word, st->PageB.data() + bytePos, sizeof(word));
                const uint32_t expectedMeta = (65u & 0xFFFFFu) | (0u << 20u) | (6u << 26u);
                if (word[3] != expectedMeta) {
                    std::fprintf(stderr, "world_depth_test: unexpected ClusterTable meta 0x%08x != 0x%08x\n", word[3], expectedMeta);
                    return false;
                }

                // 0-cluster early exit when only empty bucket 0 is selected.
                world.RawScene()->CollectResidentAabb(bMin, bMax, 1u << 0u, LUCIORA_SOLID, rearLayers);
                if (rearLayers.size() != 1u) return false;
                if (!world.PackResidentClusters(memory, rearLayers, false, outClusters) || !outClusters.empty()) {
                    return false;
                }

                // Verify unregistered known resource (id=3) is rejected by _bindlessUploaded guard after UploadBindless.
                auto unregSec = st->RearSec;
                unregSec.layers[0].heap_resource_id = 3u;
                VisibleLayer unregLayer{&unregSec, &unregSec.layers[0], 0x7Fu, 0u};
                if (world.PackResidentClusters(memory, {&unregLayer, 1u}, false, outClusters) || !outClusters.empty()) {
                    return false;
                }

                // Verify unknown resource (id=999) is also rejected atomically.
                auto badSec = st->RearSec;
                badSec.layers[0].heap_resource_id = 999u;
                VisibleLayer badLayer{&badSec, &badSec.layers[0], 0x7Fu, 0u};
                if (world.PackResidentClusters(memory, {&badLayer, 1u}, false, outClusters) || !outClusters.empty()) {
                    return false;
                }
                return true;
            };

            h->Scheduler->BeginFrame();
            h->Pipeline->Active = &params;
            const auto run = h->Scheduler->RunFrame();
            h->Scheduler->WaitIdle();
            h->Pipeline->Active = nullptr;
            CHECK(run != radray::FrameRunResult::DeviceLost && params.Ok);
        }

        // ---------------------------------------------------------------------
        // Suite 5: [CP-1] GPU Cluster Culling + DrawIndexedIndirectCount parity
        // and odd-resolution (127 x 71) conservative Reverse-Z min Hi-Z pyramid
        // ---------------------------------------------------------------------
        {
            // Part A: GPU cluster culling (frustum, 6-axis backface, subpixel) + pixel-exact VisBuffer parity.
            std::vector<uint8_t> pageBytes;
            std::vector<luciora_terrain_section_desc> sections;
            std::vector<uint32_t> visibleIds;
            auto pushSec = [&](uint32_t id, const std::array<int32_t, 3>& origin,
                               luciora_terrain_layer layer, const QuadSpec& q) {
                luciora_terrain_section_desc sec{};
                if (!AppendSectionToHeap(pageBytes, id, origin, layer,
                                         LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                         {&q, 1u}, 1u, sec)) {
                    return false;
                }
                sections.push_back(sec);
                visibleIds.push_back(id);
                return true;
            };

            const QuadSpec qVisSolid = MakeFrontQuad(2.0f, 8.0f, 8.0f, 24.0f, 24.0f);
            QuadSpec qOffFrustum = MakeFrontQuad(2.0f, 8.0f, 8.0f, 24.0f, 24.0f);
            for (auto& p : qOffFrustum.Pos) p[0] += 30.0f;
            QuadSpec qBackface = MakeFrontQuad(2.0f, 24.0f, 24.0f, 40.0f, 40.0f);
            std::swap(qBackface.Pos[1], qBackface.Pos[3]);  // Flip winding to -Z (bucket 5) at z = -2.
            const QuadSpec qSubpixelCull = MakeFrontQuad(2.0f, 10.15f, 10.15f, 10.35f, 10.35f);
            const QuadSpec qSubpixelKeep = MakeFrontQuad(2.0f, 10.40f, 10.40f, 10.60f, 10.60f);
            // Asymmetric upper-half micro-clusters testing [P1-1] left-edge pixel center (no false cull)
            // and [P1-2] D3D12/Vulkan screen-Y agreement (no redundant clip.y flip in compute).
            const QuadSpec qUpperLeftEdge = MakeFrontQuad(2.0f, 10.50f, 4.50f, 10.60f, 4.60f);
            const QuadSpec qLeftEdgeSpan = MakeFrontQuad(2.0f, 20.50f, 5.50f, 21.40f, 6.40f);
            const QuadSpec qVisCutout = MakeFrontQuad(2.0f, 32.0f, 8.0f, 48.0f, 24.0f);
            QuadSpec qOffCutout = MakeFrontQuad(2.0f, 32.0f, 8.0f, 48.0f, 24.0f);
            for (auto& p : qOffCutout.Pos) p[0] -= 30.0f;

            CHECK(pushSec(1u, {0, 0, -2}, LUCIORA_SOLID, qVisSolid));
            CHECK(pushSec(2u, {30, 0, -2}, LUCIORA_SOLID, qOffFrustum));
            CHECK(pushSec(3u, {0, 0, -2}, LUCIORA_SOLID, qBackface));
            CHECK(pushSec(4u, {0, 0, -2}, LUCIORA_SOLID, qSubpixelCull));
            CHECK(pushSec(5u, {0, 0, -2}, LUCIORA_SOLID, qSubpixelKeep));
            CHECK(pushSec(6u, {0, 0, -2}, LUCIORA_SOLID, qUpperLeftEdge));
            CHECK(pushSec(7u, {0, 0, -2}, LUCIORA_SOLID, qLeftEdgeSpan));
            CHECK(pushSec(8u, {0, 0, -2}, LUCIORA_CUTOUT, qVisCutout));
            CHECK(pushSec(9u, {-30, 0, -2}, LUCIORA_CUTOUT, qOffCutout));

            CHECK(sections[0].layers[0].buckets[4].quad_count == 1u);
            CHECK(sections[2].layers[0].buckets[5].quad_count == 1u);
            CHECK(sections[3].layers[0].buckets[4].quad_count == 1u);
            CHECK(sections[4].layers[0].buckets[4].quad_count == 1u);
            CHECK(sections[5].layers[0].buckets[4].quad_count == 1u);
            CHECK(sections[6].layers[0].buckets[4].quad_count == 1u);
            CHECK(sections[7].layers[0].buckets[4].quad_count == 1u);

            constexpr uint32_t kSolidCandidates = 7u;
            constexpr uint32_t kCutoutCandidates = 2u;
            constexpr uint32_t kTotalCandidates = kSolidCandidates + kCutoutCandidates;

            // Upload cluster page data into a fresh buffer sized for this test.
            auto& device = h->DeviceCtx->GetDevice();
            luciora_gpu_buffer pageBuf{};
            pageBuf.Owner = h->FakeOwner;
            pageBuf.Live = true;
            pageBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
            pageBuf.Size = std::max<uint64_t>(256u, (pageBytes.size() + 15u) & ~uint64_t{15u});
            pageBuf.Gpu = radray::GpuBuffer::Create(
                              device,
                              {.Size = pageBuf.Size,
                               .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                              .Release();
            CHECK(pageBuf.Gpu);

            // Build Scene TLV.
            const luciora_world_view_desc view = MakeBaseView();
            WorldFrameContext ctx{};
            ctx.Block = &h->AtlasTex;
            ctx.Lightmap = &h->LightTex;
            ctx.MainDepth = &h->DepthTex;
            ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
            ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
            ctx.AtlasSamplerFormat = 28u;
            ctx.AtlasSampling = {0u, kAtlasMips, 1000.0f, 4u};

            std::vector<radray::byte> corePayload;
            AppendPod(corePayload, view);
            Pad8(corePayload);
            AppendPod(corePayload, ctx);

            struct ResEntry {
                uint64_t Id;
                luciora_gpu_buffer* Buf;
            };
            std::vector<radray::byte> resPayload;
            AppendPod(resPayload, ResEntry{1u, &pageBuf});

            std::vector<radray::byte> deltaPayload;
            const uint32_t updatedBytes = static_cast<uint32_t>(sections.size() * sizeof(luciora_terrain_section_desc));
            const uint32_t visibleBytes = static_cast<uint32_t>(visibleIds.size() * sizeof(uint32_t));
            const uint32_t zero = 0u;
            AppendPod(deltaPayload, updatedBytes);
            AppendPod(deltaPayload, visibleBytes);
            AppendPod(deltaPayload, zero);
            AppendPod(deltaPayload, zero);
            AppendBytes(deltaPayload, sections.data(), updatedBytes);
            AppendBytes(deltaPayload, visibleIds.data(), visibleBytes);

            std::vector<radray::byte> sceneBody;
            auto appendChunk = [&](uint32_t tag, const std::vector<radray::byte>& payload) {
                struct ChunkHdr {
                    uint32_t Tag, PayloadBytes;
                } hdr{tag, static_cast<uint32_t>(payload.size())};
                AppendPod(sceneBody, hdr);
                sceneBody.insert(sceneBody.end(), payload.begin(), payload.end());
                Pad8(sceneBody);
            };
            appendChunk(1u, corePayload);
            appendChunk(2u, resPayload);
            appendChunk(3u, deltaPayload);

            struct SceneEnvelope {
                uint32_t Op, TotalSize;
                uint64_t Epoch;
                uint32_t Options, ChunkCount;
                int64_t Now, Fade;
            } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), 88u, 0u, 3u, 1000, 0};
            std::vector<radray::byte> sceneBytes;
            AppendPod(sceneBytes, env);
            sceneBytes.insert(sceneBytes.end(), sceneBody.begin(), sceneBody.end());

            // Allocate readback buffers for counts, indirect words, surviving clusters, visBuffer, and depth.
            const uint64_t countsBytes = 16u;
            const uint64_t indirectBytes = uint64_t{kTotalCandidates} * 20u;
            const uint64_t clustersBytes = uint64_t{kTotalCandidates} * sizeof(shaders::TitanClusterInstanceData);
            const uint64_t imgReadbackBytes = uint64_t(h->ReadbackPitch) * kHeight;
            auto makeRb = [&](uint64_t size) {
                return device
                    .CreateBuffer({.Size = size,
                                   .Memory = radray::gpu::MemoryType::HostReadBack,
                                   .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                    .Release();
            };
            auto rbCounts = makeRb(countsBytes);
            auto rbIndirect = makeRb(indirectBytes);
            auto rbClusters = makeRb(clustersBytes);
            auto rbVisCulled = makeRb(imgReadbackBytes);
            auto rbVisRef = makeRb(imgReadbackBytes);
            auto rbVisFallback = makeRb(imgReadbackBytes);
            auto rbDepthCulled = makeRb(imgReadbackBytes);
            auto rbDepthRef = makeRb(imgReadbackBytes);
            auto rbCutoutOnlyCounts = makeRb(countsBytes);
            CHECK(rbCounts && rbIndirect && rbClusters && rbVisCulled && rbVisRef && rbVisFallback &&
                  rbDepthCulled && rbDepthRef && rbCutoutOnlyCounts);

            struct CullHookState {
                TestHarness* Harness{};
                std::span<const radray::byte> SceneBytes;
                std::span<const uint8_t> PageBytes;
                luciora_gpu_buffer* PageBuf{};
                radray::gpu::Buffer* RbCounts{};
                radray::gpu::Buffer* RbIndirect{};
                radray::gpu::Buffer* RbClusters{};
                radray::gpu::Buffer* RbVisCulled{};
                radray::gpu::Buffer* RbVisRef{};
                radray::gpu::Buffer* RbVisFallback{};
                radray::gpu::Buffer* RbDepthCulled{};
                radray::gpu::Buffer* RbDepthRef{};
                radray::gpu::Buffer* RbCutoutOnlyCounts{};
                uint32_t SolidCount{};
                uint32_t CutoutCount{};
                bool UsedIndirectCount{};
                bool FallbackUsedIndirectCount{};
                VisibleScene LocalScene{};
                WorldRenderer World{};
            } cullHook{
                h.get(), sceneBytes, pageBytes, &pageBuf,
                rbCounts.get(), rbIndirect.get(), rbClusters.get(),
                rbVisCulled.get(), rbVisRef.get(), rbVisFallback.get(),
                rbDepthCulled.get(), rbDepthRef.get(), rbCutoutOnlyCounts.get(),
                kSolidCandidates, kCutoutCandidates};

            TestFramePipeline::RunParams cullParams{};
            cullParams.HookData = &cullHook;
            cullParams.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                auto* st = static_cast<CullHookState*>(ud);
                auto& memory = slot.GetMemoryResource();
                auto& luisa = st->Harness->Pipeline->Luisa();

                // Upload pageBytes to PageBuf before bindless passes read it.
                const auto pageHandle = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                graph.UploadBuffer(
                    pageHandle, 0u,
                    radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));

                auto& localScene = st->LocalScene;
                auto& world = st->World;
                if (!world.Capture(memory, st->SceneBytes, localScene, st->Harness->FakeOwner, luisa)) return false;
                if (!world.UploadBindless(graph)) return false;

                std::pmr::vector<VisibleLayer> solidLayers(&memory);
                std::pmr::vector<VisibleLayer> cutoutLayers(&memory);
                for (const auto& l : world.Layers()) {
                    if (l.Layer->layer == LUCIORA_SOLID) {
                        solidLayers.push_back(l);
                    } else if (l.Layer->layer == LUCIORA_CUTOUT) {
                        cutoutLayers.push_back(l);
                    }
                }
                // Force full bucket mask 0x7F so GPU cull receives the back-facing & off-frustum clusters too.
                for (auto& l : solidLayers) l.Mask = 0x7Fu;
                for (auto& l : cutoutLayers) l.Mask = 0x7Fu;

                std::span<shaders::TitanClusterInstanceData> solidClusters;
                std::span<shaders::TitanClusterInstanceData> cutoutClusters;
                if (!world.PackResidentClusters(memory, solidLayers, false, solidClusters)) return false;
                if (!world.PackResidentClusters(memory, cutoutLayers, false, cutoutClusters)) return false;
                if (solidClusters.size() != st->SolidCount || cutoutClusters.size() != st->CutoutCount) return false;

                const uint32_t total = st->SolidCount + st->CutoutCount;
                auto* combinedMem = static_cast<shaders::TitanClusterInstanceData*>(
                    memory.allocate(total * sizeof(shaders::TitanClusterInstanceData), alignof(shaders::TitanClusterInstanceData)));
                std::span<shaders::TitanClusterInstanceData> combined(combinedMem, total);
                for (uint32_t i = 0u; i < st->SolidCount; ++i) {
                    combined[i] = solidClusters[i];
                    combined[i].ClusterIdPlusOne = i + 1u;
                }
                for (uint32_t i = 0u; i < st->CutoutCount; ++i) {
                    combined[st->SolidCount + i] = cutoutClusters[i];
                    combined[st->SolidCount + i].ClusterIdPlusOne = st->SolidCount + i + 1u;
                }

                const auto candidateBuf = graph.CreateDynamicBuffer(
                    {.MaxSize = combined.size_bytes(),
                     .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                     .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                    radray::RDGUploadSource::BorrowedBytes(std::as_bytes(combined)));

                FrameTextureImports imports{graph, slot, luisa.Caps()};
                WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};
                TitanCull cull;

                const auto indexBuf = graph.CreateBuffer({
                    .Size = 6u * sizeof(uint16_t),
                    .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::CopyDestination});
                static constexpr std::array<uint16_t, 6> kQuadIdx{0u, 1u, 2u, 2u, 3u, 0u};
                graph.UploadBuffer(
                    indexBuf, 0u,
                    radray::RDGUploadSource::Generated(
                        sizeof(kQuadIdx), kQuadIdx,
                        +[](const std::array<uint16_t, 6>& val, radray::RDGUploadWriteContext& c) noexcept {
                            std::memcpy(c.Bytes.data(), val.data(), sizeof(val));
                            return true;
                        }));

                auto visSolidProg = luisa.Acquire(shaders::TitanVisBufferSolidShaderDesc());
                if (!visSolidProg) return false;

                auto runVis = [&](uint32_t cullFlags, bool forceFallback,
                                  radray::RDGBufferHandle candBuf, uint32_t sCount, uint32_t cCount,
                                  radray::RDGTextureHandle& outVis, radray::RDGTextureHandle& outDepth, TitanCullOutputs& outCull) -> bool {
                    if (!cull.CullMainFrustum(wg, world, candBuf, sCount, cCount, kWidth, kHeight, cullFlags, outCull, true, forceFallback)) {
                        return false;
                    }
                    using radray::gpu::TextureDimension;
                    using radray::gpu::TextureFormat;
                    using radray::gpu::TextureUse;
                    outVis = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                  .Width = kWidth,
                                                  .Height = kHeight,
                                                  .DepthOrArraySize = 1u,
                                                  .MipLevels = 1u,
                                                  .SampleCount = 1u,
                                                  .Format = TextureFormat::R32_UINT,
                                                  .Usage = TextureUse::RenderTarget | TextureUse::CopySource});
                    outDepth = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                    .Width = kWidth,
                                                    .Height = kHeight,
                                                    .DepthOrArraySize = 1u,
                                                    .MipLevels = 1u,
                                                    .SampleCount = 1u,
                                                    .Format = TextureFormat::D32_FLOAT,
                                                    .Usage = TextureUse::DepthStencilWrite | TextureUse::Resource | TextureUse::CopySource});
                    graph.AddClearColor(outVis, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                    graph.AddClearDepthStencil(outDepth, {0.0f, 0u}, true, false);

                    shaders::TitanVisBufferParams vp{};
                    const auto& v = world.View();
                    std::copy_n(v.projection, 16, vp.Projection);
                    std::copy_n(v.view_rotation, 16, vp.Rotation);
                    std::copy_n(v.camera_block, 3, vp.Camera);
                    std::copy_n(v.camera_fraction, 3, vp.Fraction);

                    struct PassData {
                        WorldRenderer* World{};
                        LuisaRasterProgram<shaders::TitanVisBufferSolidSignature> Prog;
                        LuisaGlobalAllocation Globals;
                        radray::RDGBufferHandle Clusters;
                        radray::RDGBufferHandle Args;
                        radray::RDGBufferHandle Counts;
                        radray::RDGBufferHandle Indices;
                        uint32_t SolidCount{};
                        uint32_t CutoutCount{};
                        bool UseIndirectCount{};
                        shaders::TitanVisBufferParams Params{};
                        radray::gpu::GraphicsPipelineState* Pso{};
                        LuisaPreparedBinding Prepared{};
                        radray::gpu::IndexBufferView IndexView{};
                        radray::gpu::VertexBufferBinding Vbv{};
                        radray::RDGBufferSlice ArgsSlice{};
                        radray::RDGBufferSlice CountsSlice{};
                    };
                    const auto globals = AllocateLuisaGlobalBuffer(graph, *visSolidProg.Object(), 1u);
                    auto pass = graph.AddRasterPass(
                        "Test.CullVis",
                        PassData{&world, visSolidProg, globals, outCull.SurvivingClusters, outCull.IndirectArgs,
                                 outCull.IndirectCounts, indexBuf, sCount, cCount, outCull.UseIndirectCount, vp},
                        +[](radray::RDGRasterPassBuilder& builder, PassData& d) {
                            using radray::gpu::BufferSyncState;
                            builder.ReadBuffer(d.Clusters, BufferSyncState::Vertex());
                            builder.ReadBuffer(d.Indices, BufferSyncState::Index());
                            if (d.UseIndirectCount) {
                                builder.ReadIndexedIndirectCount(d.Args, d.Counts);
                            } else {
                                builder.ReadBuffer(d.Args, BufferSyncState::Indirect());
                            }
                            if (d.Globals.IsValid()) builder.ReadBuffer(d.Globals.Buffer, BufferSyncState::ShaderRead());
                            if (d.World->BindlessSlotTable().IsValid()) builder.ReadBuffer(d.World->BindlessSlotTable(), BufferSyncState::ShaderRead());
                            if (d.World->BindlessBufferMeta().IsValid()) builder.ReadBuffer(d.World->BindlessBufferMeta(), BufferSyncState::ShaderRead());
                            for (const auto& h : d.World->TerrainPageHandles()) {
                                builder.ReadBuffer(h, BufferSyncState::ShaderRead());
                            }
                        },
                        +[](const PassData& d, radray::RDGRasterPassContext& c) noexcept {
                            auto& enc = c.GetEncoder();
                            enc.SetViewport({0.0f, 0.0f, float(kWidth), float(kHeight), 0.0f, 1.0f});
                            enc.SetScissor({0, 0, kWidth, kHeight});
                            enc.BindGraphicsPipelineState(d.Pso);
                            if (!BindPreparedLuisa(enc, d.Prepared)) return false;
                            enc.BindIndexBuffer(d.IndexView);
                            enc.BindVertexBuffers({&d.Vbv, 1u});
                            if (d.UseIndirectCount) {
                                if (d.SolidCount) {
                                    enc.DrawIndexedIndirectCount(d.ArgsSlice.Buffer.Get(), d.ArgsSlice.Offset,
                                                                 d.CountsSlice.Buffer.Get(), d.CountsSlice.Offset, d.SolidCount);
                                }
                                if (d.CutoutCount) {
                                    enc.DrawIndexedIndirectCount(d.ArgsSlice.Buffer.Get(), d.ArgsSlice.Offset + uint64_t{d.SolidCount} * 20ull,
                                                                 d.CountsSlice.Buffer.Get(), d.CountsSlice.Offset + 4u, d.CutoutCount);
                                }
                            } else {
                                if (d.SolidCount) {
                                    enc.DrawIndexedIndirect(d.ArgsSlice.Buffer.Get(), d.ArgsSlice.Offset, d.SolidCount);
                                }
                                if (d.CutoutCount) {
                                    enc.DrawIndexedIndirect(d.ArgsSlice.Buffer.Get(), d.ArgsSlice.Offset + uint64_t{d.SolidCount} * 20ull, d.CutoutCount);
                                }
                            }
                            return enc.IsValid();
                        },
                        +[](PassData& d, radray::RDGPrepareContext& c) noexcept {
                            LuisaGraphicsKey key{};
                            key.Primitive.FaceClockwise = radray::gpu::FrontFace::CW;
                            key.Primitive.Cull = radray::gpu::CullMode::Back;
                            key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::R32_UINT));
                            key.DepthStencil = radray::gpu::DepthStencilState{
                                .Format = radray::gpu::TextureFormat::D32_FLOAT,
                                .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                            key.DepthStencil->DepthTestEnable = true;
                            key.DepthStencil->DepthWriteEnable = true;
                            ManagedTerrain::MakeClusterVertexInput(key.VertexLayouts, key.VertexAttributes, ManagedTerrain::ClusterVertexInputMode::VisBuffer);
                            d.Pso = d.Prog.Graphics(key);
                            if (!d.Pso) return false;
                            auto* heapSet = d.World->PrepareBindlessHeap(c, d.Prog.Object()->BindlessBufferLayout());
                            if (!heapSet) return false;
                            const LuisaBindlessInput pages{
                                .SlotTable = d.World->BindlessSlotTable(),
                                .BufferMetadata = d.World->BindlessBufferMeta(),
                                .SlotCount = d.World->TerrainPageCount(),
                                .BufferHeapSet = heapSet};
                            if (!PrepareLuisaBinding(c, BindLuisaArgs(d.Prog, d.Params, pages), d.Globals, 0u, d.Prepared)) return false;
                            const auto idxSlice = c.ResolveBuffer(d.Indices);
                            d.IndexView.Target = idxSlice.Buffer.Get();
                            d.IndexView.Offset = static_cast<uint32_t>(idxSlice.Offset);
                            d.IndexView.Stride = sizeof(uint16_t);
                            const auto clSlice = c.ResolveBuffer(d.Clusters);
                            d.Vbv = {0u, FrameVertexView(clSlice)};
                            d.ArgsSlice = c.ResolveBuffer(d.Args);
                            if (d.UseIndirectCount) d.CountsSlice = c.ResolveBuffer(d.Counts);
                            return true;
                        });
                    pass.SetRenderArea({0, 0, kWidth, kHeight});
                    pass.WriteColor(0u, outVis, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
                    pass.SetDepthStencil(outDepth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                         radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                                         radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0.0f, 0u});
                    return true;
                };

                radray::RDGTextureHandle visCulled{}, depthCulled{}, visRef{}, depthRef{}, visFallback{}, depthFallback{}, visCutoutOnly{}, depthCutoutOnly{};
                TitanCullOutputs outCulled{}, outRef{}, outFallback{}, outCutoutOnly{};
                if (!runVis(shaders::kTitanCullAllMain, false, candidateBuf, st->SolidCount, st->CutoutCount, visCulled, depthCulled, outCulled)) return false;
                if (!runVis(0u, false, candidateBuf, st->SolidCount, st->CutoutCount, visRef, depthRef, outRef)) return false;
                if (!runVis(shaders::kTitanCullAllMain, true, candidateBuf, st->SolidCount, st->CutoutCount, visFallback, depthFallback, outFallback)) return false;

                // Cutout-only path (solidCount == 0, cutoutCount == 2).
                auto* cutoutOnlyMem = static_cast<shaders::TitanClusterInstanceData*>(
                    memory.allocate(st->CutoutCount * sizeof(shaders::TitanClusterInstanceData), alignof(shaders::TitanClusterInstanceData)));
                std::span<shaders::TitanClusterInstanceData> cutoutOnly(cutoutOnlyMem, st->CutoutCount);
                for (uint32_t i = 0u; i < st->CutoutCount; ++i) {
                    cutoutOnly[i] = cutoutClusters[i];
                    cutoutOnly[i].ClusterIdPlusOne = i + 1u;
                }
                const auto cutoutOnlyBuf = graph.CreateDynamicBuffer(
                    {.MaxSize = cutoutOnly.size_bytes(),
                     .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                     .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                    radray::RDGUploadSource::BorrowedBytes(std::as_bytes(cutoutOnly)));
                if (!runVis(shaders::kTitanCullAllMain, false, cutoutOnlyBuf, 0u, st->CutoutCount, visCutoutOnly, depthCutoutOnly, outCutoutOnly)) return false;

                st->UsedIndirectCount = outCulled.UseIndirectCount;
                st->FallbackUsedIndirectCount = outFallback.UseIndirectCount;

                auto copyBuf = [&](radray::RDGBufferHandle src, radray::gpu::Buffer* dstBuf, uint64_t bytes) {
                    const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                    struct Cpy {
                        radray::RDGBufferHandle Src, Dst;
                        uint64_t Bytes;
                    };
                    auto p = graph.AddCopyPass(
                        "Test.CopyBuf", Cpy{src, dst, bytes},
                        +[](const Cpy& d, radray::RDGCopyPassContext& c) noexcept {
                            const auto s = c.ResolveBuffer(d.Src);
                            const auto t = c.ResolveBuffer(d.Dst);
                            auto& cmd = c.GetCommandBuffer();
                            cmd.CopyBufferToBuffer(t.Buffer.Get(), t.Offset, s.Buffer.Get(), s.Offset, d.Bytes);
                            return cmd.IsValid();
                        });
                    p.ReadBuffer(src).WriteBuffer(dst);
                    graph.MarkOutput(dst);
                };
                auto copyImg = [&](radray::RDGTextureHandle src, radray::gpu::Buffer* dstBuf, bool depth) {
                    const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                    struct Cpy {
                        radray::RDGTextureHandle Tex;
                        radray::RDGBufferHandle Buf;
                        bool Depth;
                        radray::gpu::Texture* Image{};
                    };
                    auto p = graph.AddCopyPass(
                        "Test.CopyImg", Cpy{src, dst, depth},
                        +[](const Cpy& d, radray::RDGCopyPassContext& c) noexcept {
                            const auto t = c.ResolveBuffer(d.Buf);
                            auto& cmd = c.GetCommandBuffer();
                            const auto aspect = d.Depth ? radray::gpu::TextureAspect::Depth : radray::gpu::TextureAspect::Color;
                            cmd.CopyTextureToBuffer(t.Buffer.Get(), t.Offset, d.Image, {0u, 1u, 0u, 1u, aspect});
                            return cmd.IsValid();
                        },
                        +[](Cpy& d, radray::RDGPrepareContext& c) noexcept {
                            d.Image = &c.Resolve(d.Tex);
                            return true;
                        });
                    p.ReadTexture(src, {0u, 1u, 0u, 1u}).WriteBuffer(dst);
                    graph.MarkOutput(dst);
                };

                copyBuf(outCulled.IndirectCounts, st->RbCounts, 16u);
                copyBuf(outCulled.IndirectArgs, st->RbIndirect, uint64_t{total} * 20u);
                copyBuf(outCulled.SurvivingClusters, st->RbClusters, uint64_t{total} * sizeof(shaders::TitanClusterInstanceData));
                copyBuf(outCutoutOnly.IndirectCounts, st->RbCutoutOnlyCounts, 16u);
                copyImg(visCulled, st->RbVisCulled, false);
                copyImg(visRef, st->RbVisRef, false);
                copyImg(visFallback, st->RbVisFallback, false);
                copyImg(depthCulled, st->RbDepthCulled, true);
                copyImg(depthRef, st->RbDepthRef, true);
                return true;
            };

            h->Scheduler->BeginFrame();
            h->Pipeline->Active = &cullParams;
            const auto cullRun = h->Scheduler->RunFrame();
            h->Scheduler->WaitIdle();
            h->Pipeline->Active = nullptr;
            CHECK(cullRun != radray::FrameRunResult::DeviceLost && cullParams.Ok);

            // Validate OutCounts: solid keeps sec1 + sec5 + sec6 + sec7 (4 of 7); cutout keeps sec8 (1 of 2).
            std::array<uint32_t, 4> counts{};
            CHECK(rbCounts->InvalidateMappedRange({0u, countsBytes}));
            std::memcpy(counts.data(), rbCounts->GetMappedData().Get(), sizeof(counts));
            CHECK(counts[0] == 4u && counts[0] < kSolidCandidates);
            CHECK(counts[1] == 1u && counts[1] < kCutoutCandidates);
            CHECK(counts[2] == 0u);
            CHECK(!cullHook.FallbackUsedIndirectCount);

            std::array<uint32_t, 4> cutoutOnlyCounts{};
            CHECK(rbCutoutOnlyCounts->InvalidateMappedRange({0u, countsBytes}));
            std::memcpy(cutoutOnlyCounts.data(), rbCutoutOnlyCounts->GetMappedData().Get(), sizeof(cutoutOnlyCounts));
            CHECK(cutoutOnlyCounts[0] == 0u && cutoutOnlyCounts[1] == 1u && cutoutOnlyCounts[2] == 0u);

            // Validate OutClusters preserved original ClusterIdPlusOne and OutIndirectWords matches dstSlot.
            std::vector<shaders::TitanClusterInstanceData> outClusters(kTotalCandidates);
            std::vector<uint32_t> outIndirect(kTotalCandidates * 5u);
            CHECK(rbClusters->InvalidateMappedRange({0u, clustersBytes}));
            std::memcpy(outClusters.data(), rbClusters->GetMappedData().Get(), clustersBytes);
            CHECK(rbIndirect->InvalidateMappedRange({0u, indirectBytes}));
            std::memcpy(outIndirect.data(), rbIndirect->GetMappedData().Get(), indirectBytes);
            bool sawSec1 = false, sawSec5 = false, sawSec6 = false, sawSec7 = false;
            for (uint32_t s = 0u; s < counts[0]; ++s) {
                const uint32_t id = outClusters[s].ClusterIdPlusOne;
                if (id == 1u) sawSec1 = true;
                if (id == 5u) sawSec5 = true;
                if (id == 6u) sawSec6 = true;
                if (id == 7u) sawSec7 = true;
                CHECK(outIndirect[s * 5u + 0u] == 6u);
                CHECK(outIndirect[s * 5u + 1u] == 1u);
                CHECK(outIndirect[s * 5u + 2u] == 0u);
                CHECK(outIndirect[s * 5u + 3u] == 0u);
                CHECK(outIndirect[s * 5u + 4u] == s);
            }
            CHECK(sawSec1 && sawSec5 && sawSec6 && sawSec7);
            CHECK(outClusters[kSolidCandidates].ClusterIdPlusOne == 8u);
            CHECK(outIndirect[kSolidCandidates * 5u + 0u] == 6u);
            CHECK(outIndirect[kSolidCandidates * 5u + 1u] == 1u);
            CHECK(outIndirect[kSolidCandidates * 5u + 4u] == kSolidCandidates);

            // Assert exact 0-pixel-difference parity between culled, fallback, and unculled VisBuffer & MainDepth.
            auto readImgU32 = [&](radray::gpu::Buffer* buf, std::vector<uint32_t>& img) -> bool {
                img.assign(size_t(kWidth) * kHeight, 0u);
                if (!buf->InvalidateMappedRange({0u, imgReadbackBytes})) return false;
                const auto* src = static_cast<const uint8_t*>(buf->GetMappedData().Get());
                for (uint32_t y = 0u; y < kHeight; ++y) {
                    std::memcpy(img.data() + size_t(y) * kWidth, src + size_t(y) * h->ReadbackPitch, size_t(kWidth) * 4u);
                }
                return true;
            };
            std::vector<uint32_t> visCulledImg, visRefImg, visFallbackImg, depthCulledImg, depthRefImg;
            CHECK(readImgU32(rbVisCulled.get(), visCulledImg));
            CHECK(readImgU32(rbVisRef.get(), visRefImg));
            CHECK(readImgU32(rbVisFallback.get(), visFallbackImg));
            CHECK(readImgU32(rbDepthCulled.get(), depthCulledImg));
            CHECK(readImgU32(rbDepthRef.get(), depthRefImg));
            CHECK(visCulledImg == visRefImg);
            CHECK(visFallbackImg == visRefImg);
            CHECK(depthCulledImg == depthRefImg);
            CHECK(visCulledImg[16u * kWidth + 16u] == (1u << 6u));
            CHECK(visCulledImg[10u * kWidth + 10u] == (5u << 6u));
            CHECK(visCulledImg[16u * kWidth + 40u] == (8u << 6u));

            // Part B: Odd-resolution (127 x 71) and degenerate (100 x 1, 1 x 1) conservative Reverse-Z min Hi-Z pyramid verification.
            auto runHiZTest = [&](uint32_t testW, uint32_t testH, bool fullCoverage) -> bool {
                const uint32_t mipLevels = TitanCull::ComputeHiZMipLevels(testW, testH);
                if (mipLevels == 0u) return false;

                const auto& caps = h->Pipeline->Luisa().Caps();
                const uint64_t pitchAlign = std::lcm(uint64_t(4u), std::max<uint64_t>(4u, caps.TextureDataPitchAlignment));
                const uint64_t placeAlign = std::max<uint64_t>(4u, caps.TextureDataPlacementAlignment);

                struct MipLayout {
                    uint32_t W{}, H{}, Pitch{};
                    uint64_t Offset{};
                };
                std::vector<MipLayout> layouts(mipLevels);
                uint64_t cursor = 0u;
                uint32_t mw = testW, mh = testH;
                for (uint32_t m = 0u; m < mipLevels; ++m) {
                    cursor = (cursor + placeAlign - 1u) / placeAlign * placeAlign;
                    const uint32_t rowBytes = mw * 4u;
                    const uint32_t pitch = static_cast<uint32_t>((rowBytes + pitchAlign - 1u) / pitchAlign * pitchAlign);
                    layouts[m] = {mw, mh, pitch, cursor};
                    cursor += uint64_t(pitch) * mh;
                    mw = std::max(1u, mw >> 1u);
                    mh = std::max(1u, mh >> 1u);
                }

                auto rbHiZ = makeRb(cursor);
                if (!rbHiZ) return false;

                struct HiZHookState {
                    TestHarness* Harness{};
                    uint32_t W{}, H{};
                    bool FullCoverage{};
                    std::span<const MipLayout> Layouts;
                    radray::gpu::Buffer* RbHiZ{};
                } hzHook{h.get(), testW, testH, fullCoverage, layouts, rbHiZ.get()};

                TestFramePipeline::RunParams hzParams{};
                hzParams.HookData = &hzHook;
                hzParams.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                    auto* st = static_cast<HiZHookState*>(ud);
                    auto& luisa = st->Harness->Pipeline->Luisa();
                    using radray::gpu::TextureDimension;
                    using radray::gpu::TextureFormat;
                    using radray::gpu::TextureUse;

                    const auto depthTex = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                               .Width = st->W,
                                                               .Height = st->H,
                                                               .DepthOrArraySize = 1u,
                                                               .MipLevels = 1u,
                                                               .SampleCount = 1u,
                                                               .Format = TextureFormat::D32_FLOAT,
                                                               .Usage = TextureUse::DepthStencilWrite | TextureUse::Resource | TextureUse::CopyDestination});
                    graph.AddClearDepthStencil(depthTex, {0.0f, 0u}, true, false);

                    auto clearDepthRect = [&](radray::Rect rect, float depthVal) {
                        auto p = graph.AddRasterPass(
                            "Test.DepthRect", 0,
                            +[](radray::RDGRasterPassBuilder&, int&) {},
                            +[](const int&, radray::RDGRasterPassContext&) noexcept { return true; });
                        p.SetRenderArea(rect);
                        p.SetDepthStencil(depthTex, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                          radray::gpu::LoadAction::Clear, radray::gpu::StoreAction::Store,
                                          radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard,
                                          {depthVal, 0u});
                    };

                    if (st->W == 1u && st->H == 1u) {
                        clearDepthRect({0, 0, 1u, 1u}, 0.25f);
                    } else if (st->FullCoverage) {
                        // Farthest depth (0.005f) covers the entire canvas, including odd edge column & row.
                        clearDepthRect({0, 0, st->W, st->H}, 0.005f);
                        const uint32_t innerW = st->W > 1u ? st->W - 1u : st->W;
                        const uint32_t innerH = st->H > 1u ? st->H - 1u : st->H;
                        clearDepthRect({0, 0, innerW, innerH}, 0.05f);
                        if (st->W >= 64u && st->H >= 36u) {
                            clearDepthRect({0, 0, 64u, 36u}, 0.10f);
                        }
                    } else {
                        clearDepthRect({0, 0, st->W - 1u, st->H - 1u}, 0.05f);
                        clearDepthRect({0, 0, 64u, 36u}, 0.10f);
                    }

                    FrameTextureImports imports{graph, slot, luisa.Caps()};
                    WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};
                    TitanCull cull;
                    radray::RDGTextureHandle hiZ{};
                    if (!cull.BuildHiZ(wg, depthTex, st->W, st->H, hiZ, true)) return false;

                    const auto dst = graph.ImportBuffer(st->RbHiZ, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                    for (uint32_t m = 0u; m < st->Layouts.size(); ++m) {
                        struct MipCopy {
                            radray::RDGTextureHandle Tex;
                            radray::RDGBufferHandle Buf;
                            uint32_t Mip;
                            uint64_t Offset;
                            radray::gpu::Texture* Image{};
                        };
                        auto cp = graph.AddCopyPass(
                            "Test.HiZCopy",
                            MipCopy{hiZ, dst, m, st->Layouts[m].Offset},
                            +[](const MipCopy& d, radray::RDGCopyPassContext& c) noexcept {
                                const auto t = c.ResolveBuffer(d.Buf);
                                auto& cmd = c.GetCommandBuffer();
                                cmd.CopyTextureToBuffer(t.Buffer.Get(), t.Offset + d.Offset, d.Image,
                                                        {0u, 1u, d.Mip, 1u, radray::gpu::TextureAspect::Color});
                                return cmd.IsValid();
                            },
                            +[](MipCopy& d, radray::RDGPrepareContext& c) noexcept {
                                d.Image = &c.Resolve(d.Tex);
                                return true;
                            });
                        cp.ReadTexture(hiZ, {0u, 1u, m, 1u}).WriteBuffer(dst);
                    }
                    graph.MarkOutput(dst);
                    return true;
                };

                h->Scheduler->BeginFrame();
                h->Pipeline->Active = &hzParams;
                const auto runHz = h->Scheduler->RunFrame();
                h->Scheduler->WaitIdle();
                h->Pipeline->Active = nullptr;
                CHECK(runHz != radray::FrameRunResult::DeviceLost && hzParams.Ok);

                std::vector<std::vector<float>> mips(mipLevels);
                CHECK(rbHiZ->InvalidateMappedRange({0u, cursor}));
                const auto* base = static_cast<const uint8_t*>(rbHiZ->GetMappedData().Get());
                for (uint32_t m = 0u; m < mipLevels; ++m) {
                    const auto& l = layouts[m];
                    mips[m].resize(size_t(l.W) * l.H);
                    for (uint32_t y = 0u; y < l.H; ++y) {
                        std::memcpy(mips[m].data() + size_t(y) * l.W, base + l.Offset + size_t(y) * l.Pitch, size_t(l.W) * 4u);
                    }
                }

                // Verify corner and interior texels in mip 0.
                const float expectedEdge = (testW == 1u && testH == 1u) ? 0.25f : (fullCoverage ? 0.005f : 0.0f);
                CHECK(mips[0][size_t(testH - 1u) * testW + (testW - 1u)] == expectedEdge);
                if (testW >= 64u && testH >= 36u) {
                    CHECK(mips[0][0] == 0.10f);
                    CHECK(mips[0][size_t(testH - 2u) * testW + (testW - 2u)] == 0.05f);
                }

                // Verify every mip level m >= 1 equals the exact conservative odd/even min of mip m - 1.
                for (uint32_t m = 1u; m < mipLevels; ++m) {
                    const uint32_t srcW = layouts[m - 1u].W;
                    const uint32_t srcH = layouts[m - 1u].H;
                    const uint32_t dstW = layouts[m].W;
                    const uint32_t dstH = layouts[m].H;
                    const uint32_t tapW = (srcW > 1u && (srcW & 1u)) ? 3u : 2u;
                    const uint32_t tapH = (srcH > 1u && (srcH & 1u)) ? 3u : 2u;
                    for (uint32_t y = 0u; y < dstH; ++y) {
                        for (uint32_t x = 0u; x < dstW; ++x) {
                            float expectedMin = 1e9f;
                            for (uint32_t dy = 0u; dy < tapH; ++dy) {
                                const uint32_t sy = std::min(y * 2u + dy, srcH - 1u);
                                for (uint32_t dx = 0u; dx < tapW; ++dx) {
                                    const uint32_t sx = std::min(x * 2u + dx, srcW - 1u);
                                    const float child = mips[m - 1u][size_t(sy) * srcW + sx];
                                    expectedMin = std::min(expectedMin, child);
                                    if (mips[m][size_t(y) * dstW + x] > child) return false;
                                }
                            }
                            if (mips[m][size_t(y) * dstW + x] != expectedMin) return false;
                        }
                    }
                }

                CHECK(mips[mipLevels - 1u][0] == expectedEdge);
                return true;
            };

            CHECK(runHiZTest(127u, 71u, true));
            CHECK(runHiZTest(127u, 71u, false));
            CHECK(runHiZTest(100u, 1u, true));
            CHECK(runHiZTest(1u, 1u, true));
        }

        // ---------------------------------------------------------------------
        // Suite 6: [CP-2] Two-Phase Hi-Z double-buffered occlusion culling
        // (Frame 0 no history, Frame 1 steady occlusion, Frame 2 sudden disocclusion
        // with SOLID + CUTOUT Phase 2 redraw, Frame 3 camera-translation reprojection,
        // Frame 4 epoch jump reset, Frame 5 has_temporal_history=0 reset,
        // Frame 6 InvalidateHistory reset, + fallback parity)
        // ---------------------------------------------------------------------
        {
            std::vector<uint8_t> pageBytes;
            luciora_terrain_section_desc secW{}, secB1{}, secB2{}, secS{};
            const QuadSpec qWall = MakeFrontQuad(2.0f, 8.0f, 8.0f, 56.0f, 56.0f);   // z = -2, depth = 0.05
            const QuadSpec qBack1 = MakeFrontQuad(8.0f, 18.0f, 24.0f, 25.0f, 31.0f);  // z = -8, depth = 0.0125 (7x7 px SOLID behind W)
            const QuadSpec qBack2 = MakeFrontQuad(8.0f, 34.0f, 24.0f, 41.0f, 31.0f);  // z = -8, depth = 0.0125 (7x7 px CUTOUT behind W)
            const QuadSpec qSide = MakeFrontQuad(4.0f, 0.0f, 16.0f, 6.0f, 48.0f);     // z = -4, depth = 0.025 (unoccluded)

            CHECK(AppendSectionToHeap(pageBytes, 1u, {0, 0, -2}, LUCIORA_SOLID,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                      {&qWall, 1u}, 1u, secW));
            CHECK(AppendSectionToHeap(pageBytes, 2u, {0, 0, -8}, LUCIORA_SOLID,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                      {&qBack1, 1u}, 1u, secB1));
            CHECK(AppendSectionToHeap(pageBytes, 3u, {0, 0, -8}, LUCIORA_CUTOUT,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                      {&qBack2, 1u}, 1u, secB2));
            CHECK(AppendSectionToHeap(pageBytes, 4u, {0, 0, -4}, LUCIORA_SOLID,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                      {&qSide, 1u}, 1u, secS));

            auto& device = h->DeviceCtx->GetDevice();
            luciora_gpu_buffer pageBuf{};
            pageBuf.Owner = h->FakeOwner;
            pageBuf.Live = true;
            pageBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
            pageBuf.Size = std::max<uint64_t>(256u, (pageBytes.size() + 15u) & ~uint64_t{15u});
            pageBuf.Gpu = radray::GpuBuffer::Create(
                              device,
                              {.Size = pageBuf.Size,
                               .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                              .Release();
            CHECK(pageBuf.Gpu);

            auto makeSceneBytes = [&](uint64_t epoch, bool includeUpdates, std::span<const uint32_t> visIds,
                                      bool withEnv, uint32_t hasTemporalHistory,
                                      std::array<int32_t, 3> camBlock = {0, 0, 0},
                                      std::array<float, 3> camFrac = {0.0f, 0.0f, 0.0f}) {
                luciora_world_view_desc view = MakeBaseView();
                std::copy_n(camBlock.data(), 3u, view.camera_block);
                std::copy_n(camFrac.data(), 3u, view.camera_fraction);
                WorldFrameContext ctx{};
                ctx.Block = &h->AtlasTex;
                ctx.Lightmap = &h->LightTex;
                ctx.MainDepth = &h->DepthTex;
                ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                ctx.AtlasSamplerFormat = 28u;
                ctx.AtlasSampling = {0u, kAtlasMips, 1000.0f, 4u};

                std::vector<radray::byte> corePayload;
                AppendPod(corePayload, view);
                Pad8(corePayload);
                AppendPod(corePayload, ctx);

                struct ResEntry {
                    uint64_t Id;
                    luciora_gpu_buffer* Buf;
                };
                std::vector<radray::byte> resPayload;
                AppendPod(resPayload, ResEntry{1u, &pageBuf});

                const luciora_terrain_section_desc allSecs[]{secW, secB1, secB2, secS};
                const uint32_t updatedBytes = includeUpdates ? static_cast<uint32_t>(sizeof(allSecs)) : 0u;
                const uint32_t visibleBytes = static_cast<uint32_t>(visIds.size() * sizeof(uint32_t));
                const uint32_t zero = 0u;
                std::vector<radray::byte> deltaPayload;
                AppendPod(deltaPayload, updatedBytes);
                AppendPod(deltaPayload, visibleBytes);
                AppendPod(deltaPayload, zero);
                AppendPod(deltaPayload, zero);
                if (includeUpdates) {
                    AppendBytes(deltaPayload, allSecs, updatedBytes);
                }
                AppendBytes(deltaPayload, visIds.data(), visibleBytes);

                std::vector<radray::byte> sceneBody;
                auto appendChunk = [&](uint32_t tag, const std::vector<radray::byte>& payload) {
                    struct ChunkHdr {
                        uint32_t Tag, PayloadBytes;
                    } hdr{tag, static_cast<uint32_t>(payload.size())};
                    AppendPod(sceneBody, hdr);
                    sceneBody.insert(sceneBody.end(), payload.begin(), payload.end());
                    Pad8(sceneBody);
                };
                appendChunk(1u, corePayload);
                appendChunk(2u, resPayload);
                appendChunk(3u, deltaPayload);
                uint32_t chunkCount = 3u;
                if (withEnv) {
                    luciora_environment_desc envDesc{};
                    envDesc.struct_size = sizeof(envDesc);
                    envDesc.has_temporal_history = hasTemporalHistory;
                    std::vector<radray::byte> envPayload;
                    AppendPod(envPayload, envDesc);
                    appendChunk(4u, envPayload);
                    ++chunkCount;
                }

                struct SceneEnvelope {
                    uint32_t Op, TotalSize;
                    uint64_t Epoch;
                    uint32_t Options, ChunkCount;
                    int64_t Now, Fade;
                } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, 0u, chunkCount, 1000, 0};
                std::vector<radray::byte> out;
                AppendPod(out, env);
                out.insert(out.end(), sceneBody.begin(), sceneBody.end());
                return out;
            };

            const uint64_t countsBytes = 16u;
            const uint64_t imgReadbackBytes = uint64_t(h->ReadbackPitch) * kHeight;
            auto makeRb = [&](uint64_t size) {
                return device
                    .CreateBuffer({.Size = size,
                                   .Memory = radray::gpu::MemoryType::HostReadBack,
                                   .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                    .Release();
            };

            auto runSequence = [&](bool forceFallback) -> bool {
                TitanCull seqCull;
                VisibleScene seqScene;
                auto rbP1Counts = makeRb(countsBytes);
                auto rbP2Counts = makeRb(countsBytes);
                auto rbVisOut = makeRb(imgReadbackBytes);
                auto rbVisRef = makeRb(imgReadbackBytes);
                auto rbDepthOut = makeRb(imgReadbackBytes);
                auto rbDepthRef = makeRb(imgReadbackBytes);
                if (!rbP1Counts || !rbP2Counts || !rbVisOut || !rbVisRef || !rbDepthOut || !rbDepthRef) return false;

                struct StepResult {
                    bool HasPhase2{};
                    bool UsedIndirectCount{};
                    std::array<uint32_t, 4> P1Counts{};
                    std::array<uint32_t, 4> P2Counts{};
                    std::vector<uint32_t> VisOut;
                    std::vector<uint32_t> VisRef;
                    std::vector<uint32_t> DepthOut;
                    std::vector<uint32_t> DepthRef;
                };

                auto runStep = [&](const std::vector<radray::byte>& sceneBytes, bool uploadPage, StepResult& res) -> bool {
                    struct StepState {
                        TestHarness* Harness{};
                        TitanCull* Cull{};
                        VisibleScene* Scene{};
                        WorldRenderer World{};
                        std::span<const radray::byte> SceneBytes;
                        std::span<const uint8_t> PageBytes;
                        luciora_gpu_buffer* PageBuf{};
                        bool UploadPage{};
                        bool ForceFallback{};
                        bool HasPhase2{};
                        bool UsedIndirectCount{};
                        radray::gpu::Buffer* RbP1Counts{};
                        radray::gpu::Buffer* RbP2Counts{};
                        radray::gpu::Buffer* RbVisOut{};
                        radray::gpu::Buffer* RbVisRef{};
                        radray::gpu::Buffer* RbDepthOut{};
                        radray::gpu::Buffer* RbDepthRef{};
                    } state{
                        h.get(), &seqCull, &seqScene, {}, sceneBytes, pageBytes, &pageBuf,
                        uploadPage, forceFallback, false, false,
                        rbP1Counts.get(), rbP2Counts.get(),
                        rbVisOut.get(), rbVisRef.get(), rbDepthOut.get(), rbDepthRef.get()};

                    TestFramePipeline::RunParams rp{};
                    rp.HookData = &state;
                    rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                        auto* st = static_cast<StepState*>(ud);
                        auto& memory = slot.GetMemoryResource();
                        auto& luisa = st->Harness->Pipeline->Luisa();

                        if (st->UploadPage) {
                            const auto pageHandle = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                            graph.UploadBuffer(pageHandle, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));
                        }
                        if (!st->World.Capture(memory, st->SceneBytes, *st->Scene, st->Harness->FakeOwner, luisa)) return false;
                        if (!st->World.UploadBindless(graph)) return false;

                        std::pmr::vector<VisibleLayer> solidLayers(&memory);
                        std::pmr::vector<VisibleLayer> cutoutLayers(&memory);
                        for (const auto& l : st->World.Layers()) {
                            if (l.Layer->layer == LUCIORA_SOLID) {
                                solidLayers.push_back(l);
                            } else if (l.Layer->layer == LUCIORA_CUTOUT) {
                                cutoutLayers.push_back(l);
                            }
                        }
                        // Force full bucket mask so GPU cull receives every candidate cluster regardless of camera translation.
                        for (auto& l : solidLayers) l.Mask = 0x7Fu;
                        for (auto& l : cutoutLayers) l.Mask = 0x7Fu;

                        std::span<shaders::TitanClusterInstanceData> solidClusters;
                        std::span<shaders::TitanClusterInstanceData> cutoutClusters;
                        if (!st->World.PackResidentClusters(memory, solidLayers, false, solidClusters)) return false;
                        if (!st->World.PackResidentClusters(memory, cutoutLayers, false, cutoutClusters)) return false;
                        const uint32_t solidCount = static_cast<uint32_t>(solidClusters.size());
                        const uint32_t cutoutCount = static_cast<uint32_t>(cutoutClusters.size());
                        const uint32_t totalCount = solidCount + cutoutCount;
                        if (totalCount == 0u) return false;

                        auto* combinedMem = static_cast<shaders::TitanClusterInstanceData*>(
                            memory.allocate(totalCount * sizeof(shaders::TitanClusterInstanceData), alignof(shaders::TitanClusterInstanceData)));
                        std::span<shaders::TitanClusterInstanceData> combined(combinedMem, totalCount);
                        for (uint32_t i = 0u; i < solidCount; ++i) {
                            combined[i] = solidClusters[i];
                            combined[i].ClusterIdPlusOne = i + 1u;
                        }
                        for (uint32_t i = 0u; i < cutoutCount; ++i) {
                            combined[solidCount + i] = cutoutClusters[i];
                            combined[solidCount + i].ClusterIdPlusOne = solidCount + i + 1u;
                        }

                        const auto candidateBuf = graph.CreateDynamicBuffer(
                            {.MaxSize = combined.size_bytes(),
                             .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                             .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(combined)));

                        const auto indexBuf = graph.CreateBuffer({
                            .Size = 6u * sizeof(uint16_t),
                            .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::CopyDestination});
                        static constexpr std::array<uint16_t, 6> kQuadIdx{0u, 1u, 2u, 2u, 3u, 0u};
                        graph.UploadBuffer(
                            indexBuf, 0u,
                            radray::RDGUploadSource::Generated(
                                sizeof(kQuadIdx), kQuadIdx,
                                +[](const std::array<uint16_t, 6>& val, radray::RDGUploadWriteContext& c) noexcept {
                                    std::memcpy(c.Bytes.data(), val.data(), sizeof(val));
                                    return true;
                                }));

                        auto visSolidProg = luisa.Acquire(shaders::TitanVisBufferSolidShaderDesc());
                        auto visCutoutProg = luisa.Acquire(shaders::TitanVisBufferCutoutShaderDesc(0u));
                        if (!visSolidProg || !visCutoutProg) return false;

                        FrameTextureImports imports{graph, slot, luisa.Caps()};
                        const auto atlasHandle = imports.Import(&st->Harness->AtlasTex);
                        WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};

                        auto drawVis = [&](const char* name, const TitanCullOutputs& cullOut,
                                           radray::RDGTextureHandle vis, radray::RDGTextureHandle depth) {
                            shaders::TitanVisBufferParams vp{};
                            const auto& v = st->World.View();
                            std::copy_n(v.projection, 16, vp.Projection);
                            std::copy_n(v.view_rotation, 16, vp.Rotation);
                            std::copy_n(v.camera_block, 3, vp.Camera);
                            std::copy_n(v.camera_fraction, 3, vp.Fraction);
                            vp.PixelSize[0] = 1.0f / float(kAtlasSize);
                            vp.PixelSize[1] = 1.0f / float(kAtlasSize);
                            vp.Cutoff = 0.5f;

                            struct PassData {
                                WorldRenderer* World{};
                                LuisaRasterProgram<shaders::TitanVisBufferSolidSignature> SolidProg;
                                LuisaRasterProgram<shaders::TitanVisBufferCutoutSignature> CutoutProg;
                                LuisaGlobalAllocation SolidGlobals, CutoutGlobals;
                                radray::RDGBufferHandle Clusters, Args, Counts, Indices;
                                radray::RDGTextureHandle CutoutAtlas;
                                uint32_t SolidCount{}, CutoutCount{};
                                bool UseIndirectCount{};
                                shaders::TitanVisBufferParams Params{};
                                radray::gpu::GraphicsPipelineState* SolidPso{};
                                radray::gpu::GraphicsPipelineState* CutoutPso{};
                                LuisaPreparedBinding SolidPrepared{}, CutoutPrepared{};
                                radray::gpu::IndexBufferView IndexView{};
                                radray::gpu::VertexBufferBinding Vbv{};
                                radray::RDGBufferSlice ArgsSlice{}, CountsSlice{};
                            };
                            const auto solidGlobals = solidCount ? AllocateLuisaGlobalBuffer(graph, *visSolidProg.Object(), 1u) : LuisaGlobalAllocation{};
                            const auto cutoutGlobals = cutoutCount ? AllocateLuisaGlobalBuffer(graph, *visCutoutProg.Object(), 1u) : LuisaGlobalAllocation{};
                            auto pass = graph.AddRasterPass(
                                name,
                                PassData{&st->World, visSolidProg, visCutoutProg, solidGlobals, cutoutGlobals,
                                         cullOut.SurvivingClusters, cullOut.IndirectArgs, cullOut.IndirectCounts, indexBuf,
                                         atlasHandle, solidCount, cutoutCount, cullOut.UseIndirectCount, vp},
                                +[](radray::RDGRasterPassBuilder& builder, PassData& d) {
                                    using radray::gpu::BufferSyncState;
                                    builder.ReadBuffer(d.Clusters, BufferSyncState::Vertex());
                                    builder.ReadBuffer(d.Indices, BufferSyncState::Index());
                                    if (d.UseIndirectCount) {
                                        builder.ReadIndexedIndirectCount(d.Args, d.Counts);
                                    } else {
                                        builder.ReadBuffer(d.Args, BufferSyncState::Indirect());
                                    }
                                    if (d.SolidGlobals.IsValid()) builder.ReadBuffer(d.SolidGlobals.Buffer, BufferSyncState::ShaderRead());
                                    if (d.CutoutCount) {
                                        if (d.CutoutGlobals.IsValid()) builder.ReadBuffer(d.CutoutGlobals.Buffer, BufferSyncState::ShaderRead());
                                        builder.ReadTexture(
                                            d.CutoutAtlas,
                                            radray::gpu::SubresourceRange::AllSub(),
                                            radray::gpu::TextureSyncState::ShaderRead(
                                                radray::gpu::PipelineStage::VertexShader | radray::gpu::PipelineStage::PixelShader));
                                    }
                                    if (d.World->BindlessSlotTable().IsValid()) builder.ReadBuffer(d.World->BindlessSlotTable(), BufferSyncState::ShaderRead());
                                    if (d.World->BindlessBufferMeta().IsValid()) builder.ReadBuffer(d.World->BindlessBufferMeta(), BufferSyncState::ShaderRead());
                                    for (const auto& ph : d.World->TerrainPageHandles()) {
                                        builder.ReadBuffer(ph, BufferSyncState::ShaderRead());
                                    }
                                },
                                +[](const PassData& d, radray::RDGRasterPassContext& c) noexcept {
                                    auto& enc = c.GetEncoder();
                                    enc.SetViewport({0.0f, 0.0f, float(kWidth), float(kHeight), 0.0f, 1.0f});
                                    enc.SetScissor({0, 0, kWidth, kHeight});
                                    enc.BindIndexBuffer(d.IndexView);
                                    if (d.SolidCount) {
                                        enc.BindGraphicsPipelineState(d.SolidPso);
                                        if (!BindPreparedLuisa(enc, d.SolidPrepared)) return false;
                                        enc.BindVertexBuffers({&d.Vbv, 1u});
                                        if (d.UseIndirectCount) {
                                            enc.DrawIndexedIndirectCount(d.ArgsSlice.Buffer.Get(), d.ArgsSlice.Offset,
                                                                         d.CountsSlice.Buffer.Get(), d.CountsSlice.Offset, d.SolidCount);
                                        } else {
                                            enc.DrawIndexedIndirect(d.ArgsSlice.Buffer.Get(), d.ArgsSlice.Offset, d.SolidCount);
                                        }
                                    }
                                    if (d.CutoutCount) {
                                        enc.BindGraphicsPipelineState(d.CutoutPso);
                                        if (!BindPreparedLuisa(enc, d.CutoutPrepared)) return false;
                                        enc.BindVertexBuffers({&d.Vbv, 1u});
                                        const uint64_t cutoutArgOff = d.ArgsSlice.Offset + uint64_t{d.SolidCount} * 20ull;
                                        if (d.UseIndirectCount) {
                                            enc.DrawIndexedIndirectCount(d.ArgsSlice.Buffer.Get(), cutoutArgOff,
                                                                         d.CountsSlice.Buffer.Get(), d.CountsSlice.Offset + 4u, d.CutoutCount);
                                        } else {
                                            enc.DrawIndexedIndirect(d.ArgsSlice.Buffer.Get(), cutoutArgOff, d.CutoutCount);
                                        }
                                    }
                                    return enc.IsValid();
                                },
                                +[](PassData& d, radray::RDGPrepareContext& c) noexcept {
                                    LuisaGraphicsKey key{};
                                    key.Primitive.FaceClockwise = radray::gpu::FrontFace::CW;
                                    key.Primitive.Cull = radray::gpu::CullMode::Back;
                                    key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::R32_UINT));
                                    key.DepthStencil = radray::gpu::DepthStencilState{
                                        .Format = radray::gpu::TextureFormat::D32_FLOAT,
                                        .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                                    key.DepthStencil->DepthTestEnable = true;
                                    key.DepthStencil->DepthWriteEnable = true;
                                    ManagedTerrain::MakeClusterVertexInput(key.VertexLayouts, key.VertexAttributes, ManagedTerrain::ClusterVertexInputMode::VisBuffer);
                                    const auto idxSlice = c.ResolveBuffer(d.Indices);
                                    d.IndexView.Target = idxSlice.Buffer.Get();
                                    d.IndexView.Offset = static_cast<uint32_t>(idxSlice.Offset);
                                    d.IndexView.Stride = sizeof(uint16_t);
                                    d.Vbv = {0u, FrameVertexView(c.ResolveBuffer(d.Clusters))};
                                    d.ArgsSlice = c.ResolveBuffer(d.Args);
                                    if (d.UseIndirectCount) d.CountsSlice = c.ResolveBuffer(d.Counts);
                                    if (d.SolidCount) {
                                        d.SolidPso = d.SolidProg.Graphics(key);
                                        if (!d.SolidPso) return false;
                                        auto* heapSet = d.World->PrepareBindlessHeap(c, d.SolidProg.Object()->BindlessBufferLayout());
                                        if (!heapSet) return false;
                                        const LuisaBindlessInput pages{
                                            .SlotTable = d.World->BindlessSlotTable(),
                                            .BufferMetadata = d.World->BindlessBufferMeta(),
                                            .SlotCount = d.World->TerrainPageCount(),
                                            .BufferHeapSet = heapSet};
                                        if (!PrepareLuisaBinding(c, BindLuisaArgs(d.SolidProg, d.Params, pages), d.SolidGlobals, 0u, d.SolidPrepared)) return false;
                                    }
                                    if (d.CutoutCount) {
                                        d.CutoutPso = d.CutoutProg.Graphics(key);
                                        if (!d.CutoutPso) return false;
                                        auto* heapSet = d.World->PrepareBindlessHeap(c, d.CutoutProg.Object()->BindlessBufferLayout());
                                        if (!heapSet) return false;
                                        const LuisaBindlessInput pages{
                                            .SlotTable = d.World->BindlessSlotTable(),
                                            .BufferMetadata = d.World->BindlessBufferMeta(),
                                            .SlotCount = d.World->TerrainPageCount(),
                                            .BufferHeapSet = heapSet};
                                        const shaders::TitanVisCutoutPixelParams cutoutPx{
                                            {d.Params.PixelSize[0], d.Params.PixelSize[1]}, d.Params.Cutoff, 0u};
                                        const LuisaTextureInput atlasIn{
                                            .Texture = d.CutoutAtlas,
                                            .View = {.Dim = radray::gpu::TextureDimension::Dim2D,
                                                     .Range = {0u, 1u, 0u, 1u, radray::gpu::TextureAspect::Color},
                                                     .Usage = radray::gpu::TextureViewUsage::Resource}};
                                        if (!PrepareLuisaBinding(c, BindLuisaArgs(d.CutoutProg, d.Params, pages, cutoutPx, atlasIn), d.CutoutGlobals, 0u, d.CutoutPrepared)) return false;
                                    }
                                    return true;
                                });
                            pass.SetRenderArea({0, 0, kWidth, kHeight});
                            pass.WriteColor(0u, vis, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
                            pass.SetDepthStencil(depth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                                 radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                                                 radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0.0f, 0u});
                        };

                        using radray::gpu::TextureDimension;
                        using radray::gpu::TextureFormat;
                        using radray::gpu::TextureUse;
                        const auto makeTargets = [&](radray::RDGTextureHandle& vis, radray::RDGTextureHandle& depth) {
                            vis = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                       .Width = kWidth,
                                                       .Height = kHeight,
                                                       .DepthOrArraySize = 1u,
                                                       .MipLevels = 1u,
                                                       .SampleCount = 1u,
                                                       .Format = TextureFormat::R32_UINT,
                                                       .Usage = TextureUse::RenderTarget | TextureUse::CopySource});
                            depth = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                         .Width = kWidth,
                                                         .Height = kHeight,
                                                         .DepthOrArraySize = 1u,
                                                         .MipLevels = 1u,
                                                         .SampleCount = 1u,
                                                         .Format = TextureFormat::D32_FLOAT,
                                                         .Usage = TextureUse::DepthStencilWrite | TextureUse::Resource | TextureUse::CopySource});
                            graph.AddClearColor(vis, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                            graph.AddClearDepthStencil(depth, {0.0f, 0u}, true, false);
                        };

                        // Two-phase run.
                        radray::RDGTextureHandle visOut{}, depthOut{};
                        makeTargets(visOut, depthOut);
                        TitanCullOutputs p1Out{}, p2Out{};
                        if (!st->Cull->CullMainFrustum(wg, st->World, candidateBuf, solidCount, cutoutCount, kWidth, kHeight,
                                                       shaders::kTitanCullAllTwoPhase, p1Out, true, st->ForceFallback)) {
                            return false;
                        }
                        st->HasPhase2 = p1Out.HasPhase2;
                        st->UsedIndirectCount = p1Out.UseIndirectCount;
                        drawVis("Suite6.VisP1", p1Out, visOut, depthOut);

                        radray::RDGBufferHandle p2CountsBuf{};
                        if (p1Out.HasPhase2) {
                            radray::RDGTextureHandle earlyHiZ{};
                            if (!st->Cull->BuildHiZ(wg, depthOut, kWidth, kHeight, earlyHiZ)) return false;
                            if (!st->Cull->CullPhase2(wg, st->World, candidateBuf, p1Out, earlyHiZ, solidCount, cutoutCount,
                                                      kWidth, kHeight, shaders::kTitanCullAllTwoPhase, p2Out, true, st->ForceFallback)) {
                                return false;
                            }
                            drawVis("Suite6.VisP2", p2Out, visOut, depthOut);
                            p2CountsBuf = p2Out.IndirectCounts;
                        }

                        radray::RDGTextureHandle finalHiZ{};
                        if (!st->Cull->BuildFinalHiZ(wg, depthOut, kWidth, kHeight, finalHiZ)) return false;
                        st->Cull->CommitHistory(st->World, kWidth, kHeight);

                        // Unculled reference (Flags = 0).
                        radray::RDGTextureHandle visRef{}, depthRef{};
                        makeTargets(visRef, depthRef);
                        TitanCullOutputs refOut{};
                        if (!st->Cull->CullMainFrustum(wg, st->World, candidateBuf, solidCount, cutoutCount, kWidth, kHeight,
                                                       0u, refOut, false, st->ForceFallback)) {
                            return false;
                        }
                        drawVis("Suite6.VisRef", refOut, visRef, depthRef);

                        auto copyBuf = [&](radray::RDGBufferHandle src, radray::gpu::Buffer* dstBuf, uint64_t bytes) {
                            const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                            struct Cpy {
                                radray::RDGBufferHandle Src, Dst;
                                uint64_t Bytes;
                            };
                            auto p = graph.AddCopyPass(
                                "Suite6.CopyBuf", Cpy{src, dst, bytes},
                                +[](const Cpy& d, radray::RDGCopyPassContext& c) noexcept {
                                    const auto s = c.ResolveBuffer(d.Src);
                                    const auto t = c.ResolveBuffer(d.Dst);
                                    auto& cmd = c.GetCommandBuffer();
                                    cmd.CopyBufferToBuffer(t.Buffer.Get(), t.Offset, s.Buffer.Get(), s.Offset, d.Bytes);
                                    return cmd.IsValid();
                                });
                            p.ReadBuffer(src).WriteBuffer(dst);
                            graph.MarkOutput(dst);
                        };
                        auto copyImg = [&](radray::RDGTextureHandle src, radray::gpu::Buffer* dstBuf, bool depth) {
                            const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                            struct Cpy {
                                radray::RDGTextureHandle Tex;
                                radray::RDGBufferHandle Buf;
                                bool Depth;
                                radray::gpu::Texture* Image{};
                            };
                            auto p = graph.AddCopyPass(
                                "Suite6.CopyImg", Cpy{src, dst, depth},
                                +[](const Cpy& d, radray::RDGCopyPassContext& c) noexcept {
                                    const auto t = c.ResolveBuffer(d.Buf);
                                    auto& cmd = c.GetCommandBuffer();
                                    const auto aspect = d.Depth ? radray::gpu::TextureAspect::Depth : radray::gpu::TextureAspect::Color;
                                    cmd.CopyTextureToBuffer(t.Buffer.Get(), t.Offset, d.Image, {0u, 1u, 0u, 1u, aspect});
                                    return cmd.IsValid();
                                },
                                +[](Cpy& d, radray::RDGPrepareContext& c) noexcept {
                                    d.Image = &c.Resolve(d.Tex);
                                    return true;
                                });
                            p.ReadTexture(src, {0u, 1u, 0u, 1u}).WriteBuffer(dst);
                            graph.MarkOutput(dst);
                        };

                        copyBuf(p1Out.IndirectCounts, st->RbP1Counts, 16u);
                        if (p2CountsBuf.IsValid()) {
                            copyBuf(p2CountsBuf, st->RbP2Counts, 16u);
                        }
                        copyImg(visOut, st->RbVisOut, false);
                        copyImg(visRef, st->RbVisRef, false);
                        copyImg(depthOut, st->RbDepthOut, true);
                        copyImg(depthRef, st->RbDepthRef, true);
                        return true;
                    };

                    h->Scheduler->BeginFrame();
                    h->Pipeline->Active = &rp;
                    const auto run = h->Scheduler->RunFrame();
                    h->Scheduler->WaitIdle();
                    h->Pipeline->Active = nullptr;
                    CHECK(run != radray::FrameRunResult::DeviceLost && rp.Ok);

                    res.HasPhase2 = state.HasPhase2;
                    res.UsedIndirectCount = state.UsedIndirectCount;
                    CHECK(rbP1Counts->InvalidateMappedRange({0u, countsBytes}));
                    std::memcpy(res.P1Counts.data(), rbP1Counts->GetMappedData().Get(), sizeof(res.P1Counts));
                    if (res.HasPhase2) {
                        CHECK(rbP2Counts->InvalidateMappedRange({0u, countsBytes}));
                        std::memcpy(res.P2Counts.data(), rbP2Counts->GetMappedData().Get(), sizeof(res.P2Counts));
                    }
                    auto readImg = [&](radray::gpu::Buffer* buf, std::vector<uint32_t>& dst) {
                        dst.assign(size_t(kWidth) * kHeight, 0u);
                        if (!buf->InvalidateMappedRange({0u, imgReadbackBytes})) return false;
                        const auto* src = static_cast<const uint8_t*>(buf->GetMappedData().Get());
                        for (uint32_t y = 0u; y < kHeight; ++y) {
                            std::memcpy(dst.data() + size_t(y) * kWidth, src + size_t(y) * h->ReadbackPitch, size_t(kWidth) * 4u);
                        }
                        return true;
                    };
                    CHECK(readImg(rbVisOut.get(), res.VisOut));
                    CHECK(readImg(rbVisRef.get(), res.VisRef));
                    CHECK(readImg(rbDepthOut.get(), res.DepthOut));
                    CHECK(readImg(rbDepthRef.get(), res.DepthRef));
                    CHECK(res.VisOut == res.VisRef);
                    CHECK(res.DepthOut == res.DepthRef);
                    return true;
                };

                const uint32_t visAll[]{1u, 2u, 3u, 4u};
                const uint32_t visDisoccluded[]{2u, 3u, 4u};

                // Frame 0: cold start, no history -> P1 draws all 3 solid + 1 cutout, deferred == 0.
                StepResult f0{};
                CHECK(runStep(makeSceneBytes(100u, true, visAll, false, 0u), true, f0));
                CHECK(!f0.HasPhase2);
                CHECK(f0.P1Counts[0] == 3u && f0.P1Counts[1] == 1u && f0.P1Counts[2] == 0u);
                if (forceFallback) CHECK(!f0.UsedIndirectCount);

                // Frame 1: steady-state occlusion -> W & S in P1, B1 (SOLID) & B2 (CUTOUT) deferred and confirmed occluded (P2 == 0).
                StepResult f1{};
                CHECK(runStep(makeSceneBytes(100u, false, visAll, false, 0u), false, f1));
                CHECK(f1.HasPhase2);
                CHECK(f1.P1Counts[0] == 2u && f1.P1Counts[1] == 0u && f1.P1Counts[2] == 2u);
                CHECK(f1.P2Counts[0] == 0u && f1.P2Counts[1] == 0u);

                // Frame 2: sudden disocclusion (remove wall W) -> PrevHiZ defers B1 & B2, CullP2 redraws BOTH SOLID & CUTOUT.
                StepResult f2{};
                CHECK(runStep(makeSceneBytes(100u, false, visDisoccluded, false, 0u), false, f2));
                CHECK(f2.HasPhase2);
                CHECK(f2.P1Counts[0] == 1u && f2.P1Counts[1] == 0u && f2.P1Counts[2] == 2u);
                CHECK(f2.P2Counts[0] == 1u && f2.P2Counts[1] == 1u);
                CHECK(f2.VisOut[28u * kWidth + 20u] == (1u << 6u));  // B1 SOLID (srcIdx 0 -> id 1)
                CHECK(f2.VisOut[28u * kWidth + 36u] == (3u << 6u));  // B2 CUTOUT left opaque half (srcIdx 2 -> id 3)
                CHECK(f2.VisOut[28u * kWidth + 40u] == 0u);          // B2 CUTOUT right transparent half discarded

                // Frame 3a/3b: moving camera reprojection (PrevCameraOffset = -1.25f via both camera_block and camera_fraction).
                // Frame 3a establishes occlusion at origin (0,0,0); Frame 3b translates camera left so B1 peeks out past W's left edge.
                StepResult f3a{};
                CHECK(runStep(makeSceneBytes(100u, false, visAll, false, 0u), false, f3a));
                StepResult f3b{};
                CHECK(runStep(makeSceneBytes(100u, false, visAll, false, 0u, {-1, 0, 0}, {-0.25f, 0.0f, 0.0f}), false, f3b));
                CHECK(f3b.HasPhase2);
                CHECK(f3b.P1Counts[2] >= 1u);
                CHECK(f3b.P2Counts[0] >= 1u);

                // Frame 4: epoch jump -> history immediately invalidated (deferred == 0).
                StepResult f4{};
                CHECK(runStep(makeSceneBytes(200u, true, visAll, false, 0u), false, f4));
                CHECK(!f4.HasPhase2);
                CHECK(f4.P1Counts[0] == 3u && f4.P1Counts[1] == 1u && f4.P1Counts[2] == 0u);

                // Frame 5: same epoch (200) but has_temporal_history = 0 -> history immediately invalidated (deferred == 0).
                StepResult f5{};
                CHECK(runStep(makeSceneBytes(200u, false, visAll, true, 0u), false, f5));
                CHECK(!f5.HasPhase2);
                CHECK(f5.P1Counts[0] == 3u && f5.P1Counts[1] == 1u && f5.P1Counts[2] == 0u);

                // Frame 6: simulate 0B fallback / failed SetupGraph via InvalidateHistory() -> next frame skips PrevHiZ.
                seqCull.InvalidateHistory();
                StepResult f6{};
                CHECK(runStep(makeSceneBytes(200u, false, visAll, false, 0u), false, f6));
                CHECK(!f6.HasPhase2);
                CHECK(f6.P1Counts[0] == 3u && f6.P1Counts[1] == 1u && f6.P1Counts[2] == 0u);
                return true;
            };

            CHECK(runSequence(false));
            CHECK(runSequence(true));
        }
    }

    std::printf("world_depth_test: %s PASSED (bindless=%d)\n", backendName, hasBindless ? 1 : 0);
    return true;
}

}  // namespace

int TestWorldDepthAndScissor() {
#ifdef LUCIORA_PLATFORM_WINDOWS
    if (!RunBackendTests(radray::gpu::GpuBackend::D3D12, "D3D12")) return 1;
#endif
    if (!RunBackendTests(radray::gpu::GpuBackend::Vulkan, "Vulkan")) return 1;
    return 0;
}

}  // namespace luciora

int main() {
    return luciora::TestWorldDepthAndScissor();
}
