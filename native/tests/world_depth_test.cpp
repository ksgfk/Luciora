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
#include "pipeline/raster_records.h"
#include "program/luisa_program.h"
#include "tape/command_tape.h"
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
