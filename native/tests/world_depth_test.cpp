#include "world_depth_test.h"

#include <luciora/gpu.h>
#include <luciora/platform.h>

#include "abi/resource_handles.h"
#include "core/terrain_packer.h"
#include "core/visible_scene.h"
#include "geometry/static_geometry_registry.h"
#include "graph/frame_readbacks.h"
#include "graph/frame_upload.h"
#include "graph/resource_uploads.h"
#include "graph/timestamp_queries.h"
#include "pipeline/luisa_pass.h"
#include "pipeline/raster_records.h"
#include "program/immediate_pipeline.h"
#include "program/luisa_program.h"
#include "shader/titan_cull_shaders.h"
#include "shader/titan_lighting_shaders.h"
#include "shader/titan_pipeline_shaders.h"
#include "shader/titan_shadow_shaders.h"
#include "tape/command_tape.h"
#include "world/titan_ao.h"
#include "world/titan_atmosphere.h"
#include "world/titan_cull.h"
#include "world/titan_heightmap.h"
#include "world/titan_vsm.h"
#include "world/titan_world_pipeline.h"
#include "world/world_pipeline.h"
#include "world/world_pipeline_registry.h"
#include "world/world_renderer.h"

#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/gpu_device.h>
#include <radray/runtime/gpu_env.h>
#include <radray/runtime/gpu_resource.h>
#include <radray/runtime/rdg.h>
#include <radray/runtime/render_graph_pipeline.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <span>
#include <string>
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
    StaticGeometryRegistry& StaticGeometryMut() noexcept { return *_staticGeometry; }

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
        radray::vector<PendingBufferUpload> staticUploads;
        _staticGeometry->FlushPending(slot, staticUploads);
        for (auto& upload : staticUploads) {
            auto target = graph.ImportPersistentOwned(upload.Target);
            graph.UploadBuffer(target, upload.Offset, radray::RDGUploadSource::OwnedBytes(std::move(upload.Bytes)));
            graph.MarkOutput(target);
        }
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
        FrameReadout* out,
        std::span<const radray::byte> instanceData = {}) {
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
        batch.instance_uploads = instanceData.empty() ? nullptr : instanceData.data();
        batch.instance_upload_bytes = instanceData.size();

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

    const auto& suiteCaps = h->Pipeline->Luisa().Caps();
    const bool hasBindless = suiteCaps.DescriptorIndexing && suiteCaps.IndirectDraw && suiteCaps.IndirectFirstInstance &&
                             suiteCaps.MaxDrawIndirectCount > 0u;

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

                std::pmr::vector<shaders::TitanClusterInstanceData> outClusters(&memory);
                if (!world.PackResidentClusters(memory, rearLayers, false, outClusters)) return false;
                if (outClusters.size() != 1u) return false;
                if (outClusters[0].PageSlot >= world.TerrainPageCount()) return false;

                // Confirm front Page A and behind-camera Page B got distinct pre-registered slots,
                // and verify PackResidentClusters appends contiguously without clearing prior entries.
                std::pmr::vector<shaders::TitanClusterInstanceData> frontClusters(&memory);
                VisibleLayer frontLayer{&st->FrontSec, &st->FrontSec.layers[0], 0x7Fu, 0u};
                if (!world.PackResidentClusters(memory, {&frontLayer, 1u}, false, frontClusters)) return false;
                if (frontClusters.size() != 1u || frontClusters[0].PageSlot == outClusters[0].PageSlot) return false;
                if (!world.PackResidentClusters(memory, {&frontLayer, 1u}, false, outClusters)) return false;
                if (outClusters.size() != 2u || outClusters[1].PageSlot != frontClusters[0].PageSlot ||
                    outClusters[1].ClusterIdPlusOne != 2u) {
                    return false;
                }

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
                outClusters.clear();
                world.RawScene()->CollectResidentAabb(bMin, bMax, 1u << 0u, LUCIORA_SOLID, rearLayers);
                if (rearLayers.size() != 1u) return false;
                if (!world.PackResidentClusters(memory, rearLayers, false, outClusters) || !outClusters.empty()) {
                    return false;
                }

                // Verify unregistered known resource (id=3) is rejected atomically without mutating existing entries.
                auto unregSec = st->RearSec;
                unregSec.layers[0].heap_resource_id = 3u;
                VisibleLayer unregLayer{&unregSec, &unregSec.layers[0], 0x7Fu, 0u};
                if (world.PackResidentClusters(memory, {&unregLayer, 1u}, false, frontClusters) || frontClusters.size() != 1u) {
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

            // Same-epoch multi-frame liveness & Vanilla L3 O(1) skip verification on WorldRenderer::Capture:
            // (1) Omitting behind-camera resident Page B or binding a non-TEXEL buffer must fail Capture
            //     atomically without mutating the persistent VisibleScene.
            // (2) Vanilla L3 (VANILLA_PACKED + RESIDENT_360_SCENE) must keep TitanResidentClusterHeaps empty
            //     and pre-register 0 Titan pages in Capture.
            luciora_gpu_buffer indexOnlyBuf{};
            indexOnlyBuf.Owner = h->FakeOwner;
            indexOnlyBuf.Live = true;
            indexOnlyBuf.Usage = LUCIORA_GPU_BUFFER_INDEX | LUCIORA_GPU_BUFFER_COPY_DST;
            indexOnlyBuf.Size = 65536u;
            indexOnlyBuf.Gpu = radray::GpuBuffer::Create(
                                   h->DeviceCtx->GetDevice(),
                                   {.Size = indexOnlyBuf.Size,
                                    .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::CopyDestination})
                                   .Release();
            CHECK(indexOnlyBuf.Gpu);

            auto buildSceneTlv = [&](uint64_t epoch,
                                     std::span<const ResEntry> resEntries,
                                     std::span<const luciora_terrain_section_desc> upserts,
                                     std::span<const uint32_t> visIds,
                                     std::span<const uint32_t> remIds = {}) {
                std::vector<radray::byte> resChunk;
                for (const auto& r : resEntries) AppendPod(resChunk, r);

                std::vector<radray::byte> deltaChunk;
                const uint32_t upBytes = static_cast<uint32_t>(upserts.size_bytes());
                const uint32_t visB = static_cast<uint32_t>(visIds.size_bytes());
                const uint32_t remB = static_cast<uint32_t>(remIds.size_bytes());
                const uint32_t rsv = 0u;
                AppendPod(deltaChunk, upBytes);
                AppendPod(deltaChunk, visB);
                AppendPod(deltaChunk, remB);
                AppendPod(deltaChunk, rsv);
                if (upBytes) AppendBytes(deltaChunk, upserts.data(), upBytes);
                if (visB) AppendBytes(deltaChunk, visIds.data(), visB);
                if (remB) AppendBytes(deltaChunk, remIds.data(), remB);

                std::vector<radray::byte> body;
                auto addTlv = [&](uint32_t tag, const std::vector<radray::byte>& payload) {
                    struct Hdr {
                        uint32_t Tag, Bytes;
                    } hdr{tag, static_cast<uint32_t>(payload.size())};
                    AppendPod(body, hdr);
                    body.insert(body.end(), payload.begin(), payload.end());
                    Pad8(body);
                };
                addTlv(1u, corePayload);
                addTlv(2u, resChunk);
                addTlv(3u, deltaChunk);

                SceneEnvelope envelope{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + body.size()), epoch, 0u, 3u, 1000, 0};
                std::vector<radray::byte> outBytes;
                AppendPod(outBytes, envelope);
                outBytes.insert(outBytes.end(), body.begin(), body.end());
                return outBytes;
            };

            auto frontMoved = frontSec;
            frontMoved.origin[0] = 4;
            auto candidateSec3 = frontSec;
            candidateSec3.section_id = 3u;
            candidateSec3.origin[0] = 32;

            std::vector<uint8_t> vanillaHeap;
            luciora_terrain_section_desc vFront{};
            luciora_terrain_section_desc vRear{};
            const QuadSpec vRearQuad = MakeRearQuad(2.0f, 0.0f, 0.0f, 16.0f, 16.0f);
            CHECK(AppendSectionToHeap(vanillaHeap, 1u, {0, 0, -2}, LUCIORA_SOLID,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW, false,
                                      {&frontQuad, 1u}, 1u, vFront));
            CHECK(AppendSectionToHeap(vanillaHeap, 2u, {0, 0, 4}, LUCIORA_SOLID,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW, false,
                                      {&vRearQuad, 1u}, 2u, vRear));

            const ResEntry bothValid[]{ResEntry{1u, &h->HeapBuf}, ResEntry{2u, &rearHeapBuf}};
            const ResEntry missingRear[]{ResEntry{1u, &h->HeapBuf}};
            const ResEntry badUsageRear[]{ResEntry{1u, &h->HeapBuf}, ResEntry{2u, &indexOnlyBuf}};
            const luciora_terrain_section_desc vanillaPair[]{vFront, vRear};

            const auto f1Bytes = buildSceneTlv(78u, bothValid, updates, visible);
            const auto f2Bytes = buildSceneTlv(78u, bothValid, {&frontMoved, 1u}, visible);
            const auto f3MissingBytes = buildSceneTlv(78u, missingRear, {&candidateSec3, 1u}, visible);
            const auto f3BadUsageBytes = buildSceneTlv(78u, badUsageRear, {&candidateSec3, 1u}, visible);
            const auto f3ValidBytes = buildSceneTlv(78u, bothValid, {}, visible);
            const auto f4VanillaBytes = buildSceneTlv(79u, bothValid, vanillaPair, visible);

            struct LivenessHookState {
                TestHarness* Harness{};
                std::span<const radray::byte> F1;
                std::span<const radray::byte> F2;
                std::span<const radray::byte> F3Missing;
                std::span<const radray::byte> F3BadUsage;
                std::span<const radray::byte> F3Valid;
                std::span<const radray::byte> F4Vanilla;
            } liveHook{h.get(), f1Bytes, f2Bytes, f3MissingBytes, f3BadUsageBytes, f3ValidBytes, f4VanillaBytes};

            TestFramePipeline::RunParams liveParams{};
            liveParams.HookData = &liveHook;
            liveParams.SetupHook = +[](void* ud, radray::RDGBuilder&, radray::FrameSlot& slot) -> bool {
                const auto* st = static_cast<const LivenessHookState*>(ud);
                auto& memory = slot.GetMemoryResource();
                auto& luisa = st->Harness->Pipeline->Luisa();
                VisibleScene persistentScene;
                WorldRenderer world;

                // Frame 1: initial epoch 78 with front visible (Page 1) and rear non-visible (Page 2).
                if (!world.Capture(memory, st->F1, persistentScene, st->Harness->FakeOwner, luisa)) return false;
                if (world.TerrainPageCount() != 2u) return false;

                // Frame 2: same-epoch update of front section establishes DirtyGeneration == 1 and origin[0] == 4.
                if (!world.Capture(memory, st->F2, persistentScene, st->Harness->FakeOwner, luisa)) return false;
                if (persistentScene.Epoch() != 78u || persistentScene.EpochChanged() ||
                    persistentScene.DirtyGeneration() != 1u || persistentScene.DirtySections().size() != 2u) {
                    return false;
                }

                auto verifySceneIntact = [&]() -> bool {
                    if (persistentScene.Epoch() != 78u || persistentScene.EpochChanged()) return false;
                    if (persistentScene.DirtyGeneration() != 1u || persistentScene.DirtySections().size() != 2u) return false;
                    if (persistentScene.Layers().size() != 1u || persistentScene.Layers()[0].Section->origin[0] != 4) return false;
                    const luciora_resource_id expectedHeaps[]{1u, 2u};
                    if (!std::ranges::equal(persistentScene.TitanResidentClusterHeaps(), expectedHeaps)) return false;
                    std::pmr::vector<VisibleLayer> checkSec3(&memory);
                    const int32_t cMin[]{30, -1, -4};
                    const int32_t cMax[]{40, 4, 2};
                    persistentScene.CollectResidentAabb(cMin, cMax, 0x7Fu, LUCIORA_SOLID, checkSec3);
                    if (!checkSec3.empty()) return false;
                    std::pmr::vector<VisibleLayer> checkRear(&memory);
                    const int32_t bMin[]{-1, -1, 3};
                    const int32_t bMax[]{10, 4, 14};
                    persistentScene.CollectResidentAabb(bMin, bMax, 0x7Fu, LUCIORA_SOLID, checkRear);
                    return checkRear.size() == 1u && checkRear[0].Section->section_id == 2u;
                };

                // Frame 3a: behind-camera Page 2 omitted from ResourceTable -> must fail atomically.
                if (world.Capture(memory, st->F3Missing, persistentScene, st->Harness->FakeOwner, luisa)) return false;
                if (world.RawScene() != nullptr || !world.Layers().empty()) return false;
                if (!verifySceneIntact()) return false;

                // Frame 3b: behind-camera Page 2 bound without LUCIORA_GPU_BUFFER_TEXEL -> must fail atomically.
                if (world.Capture(memory, st->F3BadUsage, persistentScene, st->Harness->FakeOwner, luisa)) return false;
                if (world.RawScene() != nullptr || !world.Layers().empty()) return false;
                if (!verifySceneIntact()) return false;

                // Frame 3c: valid ResourceTable succeeds and pre-registers both pages.
                if (!world.Capture(memory, st->F3Valid, persistentScene, st->Harness->FakeOwner, luisa)) return false;
                if (world.TerrainPageCount() != 2u || !persistentScene.DirtySections().empty()) return false;

                // Frame 4: Vanilla L3 (VANILLA_PACKED + RESIDENT_360_SCENE) leaves TitanResidentClusterHeaps empty
                // and pre-registers 0 Titan pages during Capture.
                if (!world.Capture(memory, st->F4Vanilla, persistentScene, st->Harness->FakeOwner, luisa)) return false;
                if (!persistentScene.TitanResidentClusterHeaps().empty() || world.TerrainPageCount() != 0u) return false;
                return true;
            };

            h->Scheduler->BeginFrame();
            h->Pipeline->Active = &liveParams;
            const auto runLive = h->Scheduler->RunFrame();
            h->Scheduler->WaitIdle();
            h->Pipeline->Active = nullptr;
            CHECK(runLive != radray::FrameRunResult::DeviceLost && liveParams.Ok);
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
            auto rbFrustumOnlyCounts = makeRb(countsBytes);
            auto rbIndirect = makeRb(indirectBytes);
            auto rbClusters = makeRb(clustersBytes);
            auto rbVisCulled = makeRb(imgReadbackBytes);
            auto rbVisRef = makeRb(imgReadbackBytes);
            auto rbVisFallback = makeRb(imgReadbackBytes);
            auto rbDepthCulled = makeRb(imgReadbackBytes);
            auto rbDepthRef = makeRb(imgReadbackBytes);
            auto rbDepthFallback = makeRb(imgReadbackBytes);
            auto rbCutoutOnlyCounts = makeRb(countsBytes);
            auto rbVisCutoutOnly = makeRb(imgReadbackBytes);
            auto rbDepthCutoutOnly = makeRb(imgReadbackBytes);
            CHECK(rbCounts && rbFrustumOnlyCounts && rbIndirect && rbClusters &&
                  rbVisCulled && rbVisRef && rbVisFallback &&
                  rbDepthCulled && rbDepthRef && rbDepthFallback &&
                  rbCutoutOnlyCounts && rbVisCutoutOnly && rbDepthCutoutOnly);

            struct CullHookState {
                TestHarness* Harness{};
                std::span<const radray::byte> SceneBytes;
                std::span<const uint8_t> PageBytes;
                luciora_gpu_buffer* PageBuf{};
                radray::gpu::Buffer* RbCounts{};
                radray::gpu::Buffer* RbFrustumOnlyCounts{};
                radray::gpu::Buffer* RbIndirect{};
                radray::gpu::Buffer* RbClusters{};
                radray::gpu::Buffer* RbVisCulled{};
                radray::gpu::Buffer* RbVisRef{};
                radray::gpu::Buffer* RbVisFallback{};
                radray::gpu::Buffer* RbDepthCulled{};
                radray::gpu::Buffer* RbDepthRef{};
                radray::gpu::Buffer* RbDepthFallback{};
                radray::gpu::Buffer* RbCutoutOnlyCounts{};
                radray::gpu::Buffer* RbVisCutoutOnly{};
                radray::gpu::Buffer* RbDepthCutoutOnly{};
                uint32_t SolidCount{};
                uint32_t CutoutCount{};
                bool UsedIndirectCount{};
                bool FallbackUsedIndirectCount{};
                VisibleScene LocalScene{};
                WorldRenderer World{};
            } cullHook{
                h.get(), sceneBytes, pageBytes, &pageBuf,
                rbCounts.get(), rbFrustumOnlyCounts.get(), rbIndirect.get(), rbClusters.get(),
                rbVisCulled.get(), rbVisRef.get(), rbVisFallback.get(),
                rbDepthCulled.get(), rbDepthRef.get(), rbDepthFallback.get(),
                rbCutoutOnlyCounts.get(), rbVisCutoutOnly.get(), rbDepthCutoutOnly.get(),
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

                std::pmr::vector<shaders::TitanClusterInstanceData> solidClusters(&memory);
                std::pmr::vector<shaders::TitanClusterInstanceData> cutoutClusters(&memory);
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

                const auto indexBuf = graph.CreateBuffer({.Size = 6u * sizeof(uint16_t),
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
                auto visCutoutProg = luisa.Acquire(shaders::TitanVisBufferCutoutShaderDesc(2u));
                if (!visSolidProg || !visCutoutProg) return false;
                const auto cutoutAtlasHandle = imports.ImportSample(st->Harness->AtlasTex);

                auto drawClusterPartitions = [&](const char* passName,
                                                 radray::RDGBufferHandle clustersBuf,
                                                 radray::RDGBufferHandle argsBuf,
                                                 radray::RDGBufferHandle countsBuf,
                                                 bool useIndirectCount,
                                                 uint32_t sCount,
                                                 uint32_t cCount,
                                                 radray::RDGTextureHandle& outVis,
                                                 radray::RDGTextureHandle& outDepth) -> bool {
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
                    vp.PixelSize[0] = 1.0f / float(kAtlasSize);
                    vp.PixelSize[1] = 1.0f / float(kAtlasSize);
                    vp.Cutoff = 0.5f;

                    struct PassData {
                        WorldRenderer* World{};
                        LuisaRasterProgram<shaders::TitanVisBufferSolidSignature> SolidProg;
                        LuisaRasterProgram<shaders::TitanVisBufferCutoutSignature> CutoutProg;
                        LuisaGlobalAllocation SolidGlobals;
                        LuisaGlobalAllocation CutoutGlobals;
                        radray::RDGTextureHandle CutoutAtlas;
                        radray::RDGBufferHandle Clusters;
                        radray::RDGBufferHandle Args;
                        radray::RDGBufferHandle Counts;
                        radray::RDGBufferHandle Indices;
                        uint32_t SolidCount{};
                        uint32_t CutoutCount{};
                        bool UseIndirectCount{};
                        shaders::TitanVisBufferParams Params{};
                        radray::gpu::GraphicsPipelineState* SolidPso{};
                        radray::gpu::GraphicsPipelineState* CutoutPso{};
                        LuisaPreparedBinding SolidPrepared{};
                        LuisaPreparedBinding CutoutPrepared{};
                        radray::gpu::IndexBufferView IndexView{};
                        radray::gpu::VertexBufferBinding Vbv{};
                        radray::RDGBufferSlice ArgsSlice{};
                        radray::RDGBufferSlice CountsSlice{};
                    };
                    const auto solidGlobals = sCount ? AllocateLuisaGlobalBuffer(graph, *visSolidProg.Object(), 1u) : LuisaGlobalAllocation{};
                    const auto cutoutGlobals = cCount ? AllocateLuisaGlobalBuffer(graph, *visCutoutProg.Object(), 1u) : LuisaGlobalAllocation{};
                    auto pass = graph.AddRasterPass(
                        passName,
                        PassData{&world, visSolidProg, visCutoutProg, solidGlobals, cutoutGlobals, cutoutAtlasHandle,
                                 clustersBuf, argsBuf, countsBuf, indexBuf, sCount, cCount, useIndirectCount, vp},
                        +[](radray::RDGRasterPassBuilder& builder, PassData& d) {
                            using radray::gpu::BufferSyncState;
                            builder.ReadBuffer(d.Clusters, BufferSyncState::Vertex());
                            builder.ReadBuffer(d.Indices, BufferSyncState::Index());
                            if (d.UseIndirectCount) {
                                builder.ReadIndexedIndirectCount(d.Args, d.Counts);
                            } else {
                                builder.ReadBuffer(d.Args, BufferSyncState::Indirect());
                            }
                            if (d.SolidCount && d.SolidGlobals.IsValid()) builder.ReadBuffer(d.SolidGlobals.Buffer, BufferSyncState::ShaderRead());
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
                            for (const auto& h : d.World->TerrainPageHandles()) {
                                builder.ReadBuffer(h, BufferSyncState::ShaderRead());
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
                                             .Range = {0u, 1u, 0u, kAtlasMips, radray::gpu::TextureAspect::Color},
                                             .Usage = radray::gpu::TextureViewUsage::Resource}};
                                if (!PrepareLuisaBinding(c, BindLuisaArgs(d.CutoutProg, d.Params, pages, cutoutPx, atlasIn), d.CutoutGlobals, 0u, d.CutoutPrepared)) {
                                    return false;
                                }
                            }
                            return true;
                        });
                    pass.SetRenderArea({0, 0, kWidth, kHeight});
                    pass.WriteColor(0u, outVis, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
                    pass.SetDepthStencil(outDepth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                         radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                                         radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0.0f, 0u});
                    return true;
                };

                auto runVis = [&](uint32_t cullFlags, bool forceFallback,
                                  radray::RDGBufferHandle candBuf, uint32_t sCount, uint32_t cCount,
                                  radray::RDGTextureHandle& outVis, radray::RDGTextureHandle& outDepth, TitanCullOutputs& outCull) -> bool {
                    if (!cull.CullMainFrustum(wg, world, candBuf, sCount, cCount, kWidth, kHeight, cullFlags, outCull, true, forceFallback)) {
                        return false;
                    }
                    return drawClusterPartitions(
                        "Test.CullVis", outCull.SurvivingClusters, outCull.IndirectArgs, outCull.IndirectCounts,
                        outCull.UseIndirectCount, sCount, cCount, outVis, outDepth);
                };

                // Build an independent direct reference draw directly over candidateBuf in original CPU candidate order
                // without passing through TitanCull.
                auto* directArgsMem = static_cast<TerrainArgument*>(
                    memory.allocate(total * sizeof(TerrainArgument), alignof(TerrainArgument)));
                std::span<TerrainArgument> directArgs(directArgsMem, total);
                for (uint32_t i = 0u; i < total; ++i) {
                    directArgs[i] = {6u, 1u, 0u, 0, i};
                }
                const auto directArgsBuf = graph.CreateDynamicBuffer(
                    {.MaxSize = directArgs.size_bytes(), .Usage = radray::gpu::BufferUse::Indirect},
                    radray::RDGUploadSource::BorrowedBytes(std::as_bytes(directArgs)));

                radray::RDGTextureHandle visCulled{}, depthCulled{}, visRef{}, depthRef{}, visFallback{}, depthFallback{}, visCutoutOnly{}, depthCutoutOnly{};
                TitanCullOutputs outCulled{}, outFallback{}, outCutoutOnly{}, outFrustumOnly{};
                if (!runVis(shaders::kTitanCullAllMain, false, candidateBuf, st->SolidCount, st->CutoutCount, visCulled, depthCulled, outCulled)) return false;
                if (!drawClusterPartitions("Test.DirectRefVis", candidateBuf, directArgsBuf, {}, false, st->SolidCount, st->CutoutCount, visRef, depthRef)) return false;
                if (!runVis(shaders::kTitanCullAllMain, true, candidateBuf, st->SolidCount, st->CutoutCount, visFallback, depthFallback, outFallback)) return false;
                // Independent kTitanCullFrustum-only check (subpixel & backface disabled).
                if (!cull.CullMainFrustum(wg, world, candidateBuf, st->SolidCount, st->CutoutCount, kWidth, kHeight, shaders::kTitanCullFrustum, outFrustumOnly, true, false)) {
                    return false;
                }

                // Cutout-only path (solidCount == 0, cutoutCount == 2) with real TitanVisBufferCutoutShaderDesc.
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
                copyBuf(outFrustumOnly.IndirectCounts, st->RbFrustumOnlyCounts, 16u);
                copyBuf(outCulled.IndirectArgs, st->RbIndirect, uint64_t{total} * 20u);
                copyBuf(outCulled.SurvivingClusters, st->RbClusters, uint64_t{total} * sizeof(shaders::TitanClusterInstanceData));
                copyBuf(outCutoutOnly.IndirectCounts, st->RbCutoutOnlyCounts, 16u);
                copyImg(visCulled, st->RbVisCulled, false);
                copyImg(visRef, st->RbVisRef, false);
                copyImg(visFallback, st->RbVisFallback, false);
                copyImg(depthCulled, st->RbDepthCulled, true);
                copyImg(depthRef, st->RbDepthRef, true);
                copyImg(depthFallback, st->RbDepthFallback, true);
                copyImg(visCutoutOnly, st->RbVisCutoutOnly, false);
                copyImg(depthCutoutOnly, st->RbDepthCutoutOnly, true);
                return true;
            };

            h->Scheduler->BeginFrame();
            h->Pipeline->Active = &cullParams;
            const auto cullRun = h->Scheduler->RunFrame();
            h->Scheduler->WaitIdle();
            h->Pipeline->Active = nullptr;
            CHECK(cullRun != radray::FrameRunResult::DeviceLost && cullParams.Ok);

            // Validate OutCounts, positive UsedIndirectCount capability parity, and independent frustum-only counts.
            const bool expectIndirectCount = suiteCaps.IndirectDrawCount &&
                                             kSolidCandidates <= suiteCaps.MaxDrawIndirectCount &&
                                             kCutoutCandidates <= suiteCaps.MaxDrawIndirectCount;
            std::array<uint32_t, 4> counts{};
            CHECK(rbCounts->InvalidateMappedRange({0u, countsBytes}));
            std::memcpy(counts.data(), rbCounts->GetMappedData().Get(), sizeof(counts));
            CHECK(counts[0] == 4u && counts[0] < kSolidCandidates);
            CHECK(counts[1] == 1u && counts[1] < kCutoutCandidates);
            CHECK(counts[2] == 0u);
            CHECK(cullHook.UsedIndirectCount == expectIndirectCount);
            CHECK(!cullHook.FallbackUsedIndirectCount);

            std::array<uint32_t, 4> frustumOnlyCounts{};
            CHECK(rbFrustumOnlyCounts->InvalidateMappedRange({0u, countsBytes}));
            std::memcpy(frustumOnlyCounts.data(), rbFrustumOnlyCounts->GetMappedData().Get(), sizeof(frustumOnlyCounts));
            // With only kTitanCullFrustum enabled, off-frustum sec2 & sec9 are culled while on-screen backface/subpixel survive (6 of 7 solid, 1 of 2 cutout).
            CHECK(frustumOnlyCounts[0] == 6u && frustumOnlyCounts[1] == 1u && frustumOnlyCounts[2] == 0u);

            std::array<uint32_t, 4> cutoutOnlyCounts{};
            CHECK(rbCutoutOnlyCounts->InvalidateMappedRange({0u, countsBytes}));
            std::memcpy(cutoutOnlyCounts.data(), rbCutoutOnlyCounts->GetMappedData().Get(), sizeof(cutoutOnlyCounts));
            CHECK(cutoutOnlyCounts[0] == 0u && cutoutOnlyCounts[1] == 1u && cutoutOnlyCounts[2] == 0u);

            // Validate OutClusters preserved strict monotonic candidate order and OutIndirectWords matches dstSlot.
            std::vector<shaders::TitanClusterInstanceData> outClusters(kTotalCandidates);
            std::vector<uint32_t> outIndirect(kTotalCandidates * 5u);
            CHECK(rbClusters->InvalidateMappedRange({0u, clustersBytes}));
            std::memcpy(outClusters.data(), rbClusters->GetMappedData().Get(), clustersBytes);
            CHECK(rbIndirect->InvalidateMappedRange({0u, indirectBytes}));
            std::memcpy(outIndirect.data(), rbIndirect->GetMappedData().Get(), indirectBytes);
            constexpr std::array<uint32_t, 4> kExpectedSolidIds{1u, 5u, 6u, 7u};
            for (uint32_t s = 0u; s < counts[0]; ++s) {
                CHECK(outClusters[s].ClusterIdPlusOne == kExpectedSolidIds[s]);
                CHECK(outIndirect[s * 5u + 0u] == 6u);
                CHECK(outIndirect[s * 5u + 1u] == 1u);
                CHECK(outIndirect[s * 5u + 2u] == 0u);
                CHECK(outIndirect[s * 5u + 3u] == 0u);
                CHECK(outIndirect[s * 5u + 4u] == s);
            }
            CHECK(outClusters[kSolidCandidates].ClusterIdPlusOne == 8u);
            CHECK(outIndirect[kSolidCandidates * 5u + 0u] == 6u);
            CHECK(outIndirect[kSolidCandidates * 5u + 1u] == 1u);
            CHECK(outIndirect[kSolidCandidates * 5u + 4u] == kSolidCandidates);

            // Assert exact 0-pixel-difference parity between culled, fallback, and direct unculled VisBuffer & MainDepth.
            auto readImgU32 = [&](radray::gpu::Buffer* buf, std::vector<uint32_t>& img) -> bool {
                img.assign(size_t(kWidth) * kHeight, 0u);
                if (!buf->InvalidateMappedRange({0u, imgReadbackBytes})) return false;
                const auto* src = static_cast<const uint8_t*>(buf->GetMappedData().Get());
                for (uint32_t y = 0u; y < kHeight; ++y) {
                    std::memcpy(img.data() + size_t(y) * kWidth, src + size_t(y) * h->ReadbackPitch, size_t(kWidth) * 4u);
                }
                return true;
            };
            std::vector<uint32_t> visCulledImg, visRefImg, visFallbackImg, depthCulledImg, depthRefImg, depthFallbackImg;
            std::vector<uint32_t> visCutoutOnlyImg, depthCutoutOnlyImg;
            CHECK(readImgU32(rbVisCulled.get(), visCulledImg));
            CHECK(readImgU32(rbVisRef.get(), visRefImg));
            CHECK(readImgU32(rbVisFallback.get(), visFallbackImg));
            CHECK(readImgU32(rbDepthCulled.get(), depthCulledImg));
            CHECK(readImgU32(rbDepthRef.get(), depthRefImg));
            CHECK(readImgU32(rbDepthFallback.get(), depthFallbackImg));
            CHECK(readImgU32(rbVisCutoutOnly.get(), visCutoutOnlyImg));
            CHECK(readImgU32(rbDepthCutoutOnly.get(), depthCutoutOnlyImg));
            CHECK(visCulledImg == visRefImg);
            CHECK(visFallbackImg == visRefImg);
            CHECK(depthCulledImg == depthRefImg);
            CHECK(depthFallbackImg == depthRefImg);
            CHECK(visCulledImg[16u * kWidth + 16u] == (1u << 6u));
            CHECK(visCulledImg[10u * kWidth + 10u] == (5u << 6u));
            // Left opaque half of qVisCutout (x=36) writes cluster ID; right transparent half (x=44) is discarded by real CUTOUT PSO.
            CHECK(visCulledImg[16u * kWidth + 36u] == (8u << 6u));
            CHECK(visCulledImg[16u * kWidth + 44u] == 0u);
            CHECK(visCutoutOnlyImg[16u * kWidth + 36u] == (1u << 6u) && depthCutoutOnlyImg[16u * kWidth + 36u] != 0u);
            CHECK(visCutoutOnlyImg[16u * kWidth + 44u] == 0u && depthCutoutOnlyImg[16u * kWidth + 44u] == 0u);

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

            // Part C: Regression coverage for [ISSUE-1] view-bobbing projection translation on +Y backface cull,
            // [ISSUE-2] cross-workgroup (>256 groups) equal-depth stable compaction, [ISSUE-3] wireframe subpixel
            // preservation, [ISSUE-4] IndirectFirstInstance capability gate, and [ISSUE-5] >65,535-group 2D dispatch.
            {
                // [ISSUE-4] Verify pipeline descriptor requires IndirectFirstInstance and TitanCull rejects missing caps.
                const auto* titanDesc = FindWorldPipeline("luciora:titan");
                const auto* vanillaDesc = FindWorldPipeline("luciora:vanilla");
                CHECK(titanDesc && titanDesc->RequiresBindless && titanDesc->RequiresIndirectFirstInstance);
                CHECK(vanillaDesc && !vanillaDesc->RequiresIndirectFirstInstance);

                DeviceCaps noFirstInstCaps = suiteCaps;
                noFirstInstCaps.IndirectFirstInstance = false;
                auto luisaNoFirstInst = LuisaShaderRuntime::Create(*h->DeviceCtx, noFirstInstCaps, "");
                CHECK(luisaNoFirstInst);

                DeviceCaps noIndirectCaps = suiteCaps;
                noIndirectCaps.IndirectDraw = false;
                auto luisaNoIndirect = LuisaShaderRuntime::Create(*h->DeviceCtx, noIndirectCaps, "");
                CHECK(luisaNoIndirect);

                // [ISSUE-1] View-bobbing projection with Y translation ty = -0.40 (effective optical center E.y = +0.40):
                // +Y horizontal floor at y = +0.10 (bMin.y > 0 relative to raw camera.pos, but < E.y = +0.40) is front-facing
                // and MUST NOT be backface-culled; +Y ceiling at y = +0.60 (> E.y = +0.40) is back-facing and MUST be culled.
                std::vector<uint8_t> bobPageBytes;
                // Place a 16B synthetic back-facing ClusterTable word at texel 0 (bucket 5, local coords -8.0 at origin 0)
                // so zero-initialized TitanClusterInstanceData entries in the 65,536-group dispatch test are validly culled.
                {
                    bobPageBytes.resize(16u, 0u);
                    const uint32_t backMeta = (0u & 0xFFFFFu) | (0u << 20u) | (5u << 26u);
                    WriteU32(bobPageBytes, 12u, backMeta);
                }
                auto makeHorizPlusYQuad = [](float y, float x0, float x1, float zFar, float zNear) {
                    QuadSpec q{};
                    q.Pos[0] = {x0, y, zFar};
                    q.Pos[1] = {x0, y, zNear};
                    q.Pos[2] = {x1, y, zNear};
                    q.Pos[3] = {x1, y, zFar};
                    q.Uv[0] = {0.0f, 1.0f};
                    q.Uv[1] = {0.0f, 0.0f};
                    q.Uv[2] = {0.25f, 0.0f};
                    q.Uv[3] = {0.25f, 1.0f};
                    return q;
                };
                const QuadSpec qBobFront = makeHorizPlusYQuad(0.125f, -0.75f, 0.75f, -3.0f, -1.25f);
                const QuadSpec qBobBack = makeHorizPlusYQuad(0.625f, -0.75f, 0.75f, -3.0f, -1.25f);
                const QuadSpec qCoplanar = MakeFrontQuad(2.0f, 24.0f, 24.0f, 40.0f, 40.0f);
                const QuadSpec qThinWire = MakeFrontQuad(2.0f, 10.15f, 8.0f, 10.35f, 24.0f);

                luciora_terrain_section_desc secBobFront{}, secBobBack{}, secCoplanar{}, secBackDummy{}, secThinWire{};
                CHECK(AppendSectionToHeap(bobPageBytes, 1u, {0, 0, -2}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          {&qBobFront, 1u}, 1u, secBobFront));
                CHECK(AppendSectionToHeap(bobPageBytes, 2u, {0, 0, -2}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          {&qBobBack, 1u}, 1u, secBobBack));
                CHECK(AppendSectionToHeap(bobPageBytes, 3u, {0, 0, -2}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          {&qCoplanar, 1u}, 1u, secCoplanar));
                CHECK(AppendSectionToHeap(bobPageBytes, 4u, {0, 0, -2}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          {&qBackface, 1u}, 1u, secBackDummy));
                CHECK(AppendSectionToHeap(bobPageBytes, 5u, {0, 0, -2}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          {&qThinWire, 1u}, 1u, secThinWire));
                CHECK(secBobFront.layers[0].buckets[2].quad_count == 1u);
                CHECK(secBobBack.layers[0].buckets[2].quad_count == 1u);

                luciora_gpu_buffer bobBuf{};
                bobBuf.Owner = h->FakeOwner;
                bobBuf.Live = true;
                bobBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
                bobBuf.Size = std::max<uint64_t>(256u, (bobPageBytes.size() + 15u) & ~uint64_t{15u});
                bobBuf.Gpu = radray::GpuBuffer::Create(
                                 device,
                                 {.Size = bobBuf.Size,
                                  .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                                 .Release();
                CHECK(bobBuf.Gpu);

                auto buildCustomSceneBytes = [&](uint64_t epoch,
                                                 const luciora_world_view_desc& customView,
                                                 uint32_t options,
                                                 std::span<const luciora_terrain_section_desc> upserts,
                                                 std::span<const uint32_t> visList) {
                    std::vector<radray::byte> cp;
                    AppendPod(cp, customView);
                    Pad8(cp);
                    AppendPod(cp, ctx);

                    std::vector<radray::byte> rp;
                    AppendPod(rp, ResEntry{1u, &bobBuf});

                    std::vector<radray::byte> dp;
                    const uint32_t upB = static_cast<uint32_t>(upserts.size_bytes());
                    const uint32_t visB = static_cast<uint32_t>(visList.size_bytes());
                    const uint32_t z = 0u;
                    AppendPod(dp, upB);
                    AppendPod(dp, visB);
                    AppendPod(dp, z);
                    AppendPod(dp, z);
                    if (upB) AppendBytes(dp, upserts.data(), upB);
                    if (visB) AppendBytes(dp, visList.data(), visB);

                    std::vector<radray::byte> body;
                    auto putTlv = [&](uint32_t tag, const std::vector<radray::byte>& pl) {
                        struct Hdr {
                            uint32_t Tag, Bytes;
                        } hdr{tag, static_cast<uint32_t>(pl.size())};
                        AppendPod(body, hdr);
                        body.insert(body.end(), pl.begin(), pl.end());
                        Pad8(body);
                    };
                    putTlv(1u, cp);
                    putTlv(2u, rp);
                    putTlv(3u, dp);

                    SceneEnvelope se{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + body.size()), epoch, options, 3u, 1000, 0};
                    std::vector<radray::byte> out;
                    AppendPod(out, se);
                    out.insert(out.end(), body.begin(), body.end());
                    return out;
                };

                luciora_world_view_desc bobView = MakeBaseView();
                // P_bob = P_base * T(0, -0.40, 0) -> column 3 row 1 (projection[13]) = projection[5] * (-0.40f).
                bobView.projection[13] = -0.40f;
                const luciora_terrain_section_desc bobSecs[]{secBobFront, secBobBack, secCoplanar, secBackDummy, secThinWire};
                const uint32_t bobVisIds[]{1u, 2u};
                const uint32_t orderVisIds[]{3u, 4u};
                const uint32_t wireVisIds[]{5u};
                const auto bobSceneBytes = buildCustomSceneBytes(90u, bobView, 0u, bobSecs, bobVisIds);
                const auto orderSceneBytes = buildCustomSceneBytes(91u, MakeBaseView(), 0u, bobSecs, orderVisIds);
                const auto wireSceneBytes = buildCustomSceneBytes(92u, MakeBaseView(), 1024u, bobSecs, wireVisIds);

                constexpr uint32_t kMultiGroupCandidates = 256u * 64u + 10u;  // 16,394 candidates -> 257 groups (2-level scan!)
                const bool supportsWireframe =
                    device.GetBackend() == radray::gpu::GpuBackend::D3D12 ||
                    h->Pipeline->Luisa().SupportsWireframe();
                constexpr uint32_t kLimit65535Count = 65535u * 64u;
                constexpr uint32_t kOver65535Count = 65535u * 64u + 1u;
                const uint64_t over65535Bytes = uint64_t{kOver65535Count} * sizeof(shaders::TitanClusterInstanceData);
                const bool canTestOver65535 =
                    (suiteCaps.MaxBufferSize == 0u || suiteCaps.MaxBufferSize >= over65535Bytes) &&
                    (device.GetBackend() == radray::gpu::GpuBackend::D3D12 ||
                     suiteCaps.MaxStorageBufferRange == 0u || suiteCaps.MaxStorageBufferRange >= over65535Bytes);

                radray::IntrusivePtr<radray::GpuBuffer> bigCandGpu;
                if (canTestOver65535) {
                    bigCandGpu = radray::GpuBuffer::Create(
                                     device,
                                     {.Size = over65535Bytes,
                                      .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource |
                                               radray::gpu::BufferUse::CopyDestination})
                                     .Release();
                    CHECK(bigCandGpu);
                }

                auto rbBobCounts = makeRb(16u);
                auto rbBobVisCulled = makeRb(imgReadbackBytes);
                auto rbBobVisRef = makeRb(imgReadbackBytes);
                auto rbBobProdCounts = makeRb(16u);
                auto rbBobProdVis = makeRb(imgReadbackBytes);
                auto rbOrderCounts = makeRb(16u);
                auto rbOrderClusters = makeRb(4u * sizeof(shaders::TitanClusterInstanceData));
                auto rbOrderVisCulled = makeRb(imgReadbackBytes);
                auto rbOrderVisRef = makeRb(imgReadbackBytes);
                auto rbWireCounts = makeRb(16u);
                auto rbWireVisCulled = makeRb(imgReadbackBytes);
                auto rbWireVisRef = makeRb(imgReadbackBytes);
                auto rbBigCountsA = makeRb(16u);
                auto rbBigCountsB = makeRb(16u);
                auto rbBigClustersB = makeRb(3u * sizeof(shaders::TitanClusterInstanceData));
                CHECK(rbBobCounts && rbBobVisCulled && rbBobVisRef &&
                      rbBobProdCounts && rbBobProdVis &&
                      rbOrderCounts && rbOrderClusters && rbOrderVisCulled && rbOrderVisRef &&
                      rbWireCounts && rbWireVisCulled && rbWireVisRef &&
                      rbBigCountsA && rbBigCountsB && rbBigClustersB);

                struct RegHookState {
                    TestHarness* Harness{};
                    LuisaShaderRuntime* LuisaNoFirstInst{};
                    LuisaShaderRuntime* LuisaNoIndirect{};
                    std::span<const uint8_t> PageBytes;
                    luciora_gpu_buffer* PageBuf{};
                    std::span<const radray::byte> BobScene;
                    std::span<const radray::byte> OrderScene;
                    std::span<const radray::byte> WireScene;
                    uint32_t MultiGroupCount{};
                    bool SupportsWireframe{};
                    bool CanTestOver65535{};
                    radray::IntrusivePtr<radray::GpuBuffer> BigCandGpu;
                    radray::gpu::Buffer* RbBobCounts{};
                    radray::gpu::Buffer* RbBobVisCulled{};
                    radray::gpu::Buffer* RbBobVisRef{};
                    radray::gpu::Buffer* RbBobProdCounts{};
                    radray::gpu::Buffer* RbBobProdVis{};
                    radray::gpu::Buffer* RbOrderCounts{};
                    radray::gpu::Buffer* RbOrderClusters{};
                    radray::gpu::Buffer* RbOrderVisCulled{};
                    radray::gpu::Buffer* RbOrderVisRef{};
                    radray::gpu::Buffer* RbWireCounts{};
                    radray::gpu::Buffer* RbWireVisCulled{};
                    radray::gpu::Buffer* RbWireVisRef{};
                    radray::gpu::Buffer* RbBigCountsA{};
                    radray::gpu::Buffer* RbBigCountsB{};
                    radray::gpu::Buffer* RbBigClustersB{};
                } regHook{
                    h.get(), luisaNoFirstInst.get(), luisaNoIndirect.get(),
                    bobPageBytes, &bobBuf, bobSceneBytes, orderSceneBytes, wireSceneBytes,
                    kMultiGroupCandidates, supportsWireframe, canTestOver65535, bigCandGpu,
                    rbBobCounts.get(), rbBobVisCulled.get(), rbBobVisRef.get(),
                    rbBobProdCounts.get(), rbBobProdVis.get(),
                    rbOrderCounts.get(), rbOrderClusters.get(), rbOrderVisCulled.get(), rbOrderVisRef.get(),
                    rbWireCounts.get(), rbWireVisCulled.get(), rbWireVisRef.get(),
                    rbBigCountsA.get(), rbBigCountsB.get(), rbBigClustersB.get()};

                TestFramePipeline::RunParams regParams{};
                regParams.HookData = &regHook;
                regParams.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                    auto* st = static_cast<RegHookState*>(ud);
                    auto& memory = slot.GetMemoryResource();
                    auto& luisa = st->Harness->Pipeline->Luisa();

                    const auto pageHandle = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                    graph.UploadBuffer(pageHandle, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));

                    const auto indexBuf = graph.CreateBuffer({.Size = 6u * sizeof(uint16_t),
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

                    auto copyBuf = [&](radray::RDGBufferHandle src, radray::gpu::Buffer* dstBuf, uint64_t bytes) {
                        const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                        struct Cpy {
                            radray::RDGBufferHandle Src, Dst;
                            uint64_t Bytes;
                        };
                        auto p = graph.AddCopyPass(
                            "Test.RegCopyBuf", Cpy{src, dst, bytes},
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
                    auto copyImg = [&](radray::RDGTextureHandle src, radray::gpu::Buffer* dstBuf) {
                        const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                        struct Cpy {
                            radray::RDGTextureHandle Tex;
                            radray::RDGBufferHandle Buf;
                            radray::gpu::Texture* Image{};
                        };
                        auto p = graph.AddCopyPass(
                            "Test.RegCopyImg", Cpy{src, dst},
                            +[](const Cpy& d, radray::RDGCopyPassContext& c) noexcept {
                                const auto t = c.ResolveBuffer(d.Buf);
                                auto& cmd = c.GetCommandBuffer();
                                cmd.CopyTextureToBuffer(t.Buffer.Get(), t.Offset, d.Image, {0u, 1u, 0u, 1u, radray::gpu::TextureAspect::Color});
                                return cmd.IsValid();
                            },
                            +[](Cpy& d, radray::RDGPrepareContext& c) noexcept {
                                d.Image = &c.Resolve(d.Tex);
                                return true;
                            });
                        p.ReadTexture(src, {0u, 1u, 0u, 1u}).WriteBuffer(dst);
                        graph.MarkOutput(dst);
                    };

                    auto drawSolidVis = [&](const char* passName,
                                            WorldRenderer& wr,
                                            radray::RDGBufferHandle clBuf,
                                            radray::RDGBufferHandle argBuf,
                                            radray::RDGBufferHandle cntBuf,
                                            bool useCnt,
                                            uint32_t maxDraws,
                                            bool wireframe,
                                            radray::RDGTextureHandle& outVis) -> bool {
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
                        const auto outDepth = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                                   .Width = kWidth,
                                                                   .Height = kHeight,
                                                                   .DepthOrArraySize = 1u,
                                                                   .MipLevels = 1u,
                                                                   .SampleCount = 1u,
                                                                   .Format = TextureFormat::D32_FLOAT,
                                                                   .Usage = TextureUse::DepthStencilWrite});
                        graph.AddClearColor(outVis, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                        graph.AddClearDepthStencil(outDepth, {0.0f, 0u}, true, false);

                        shaders::TitanVisBufferParams vp{};
                        const auto& v = wr.View();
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
                            uint32_t MaxDraws{};
                            bool UseIndirectCount{};
                            bool Wireframe{};
                            bool NarrowLines{};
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
                            passName,
                            PassData{&wr, visSolidProg, globals, clBuf, argBuf, cntBuf, indexBuf, maxDraws, useCnt, wireframe, luisa.Caps().NarrowQuadrilateralLines, vp},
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
                                    enc.DrawIndexedIndirectCount(d.ArgsSlice.Buffer.Get(), d.ArgsSlice.Offset,
                                                                 d.CountsSlice.Buffer.Get(), d.CountsSlice.Offset, d.MaxDraws);
                                } else {
                                    enc.DrawIndexedIndirect(d.ArgsSlice.Buffer.Get(), d.ArgsSlice.Offset, d.MaxDraws);
                                }
                                return enc.IsValid();
                            },
                            +[](PassData& d, radray::RDGPrepareContext& c) noexcept {
                                LuisaGraphicsKey key{};
                                key.Primitive.FaceClockwise = radray::gpu::FrontFace::CW;
                                key.Primitive.Cull = radray::gpu::CullMode::Back;
                                SetPolygonMode(key.Primitive, d.NarrowLines, d.Wireframe);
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
                                d.Vbv = {0u, FrameVertexView(c.ResolveBuffer(d.Clusters))};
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

                    // 1. [ISSUE-1] View-bobbing backface test (both GPU-isolated and unmodified production candidate path)
                    // + [ISSUE-4] missing IndirectFirstInstance / IndirectDraw gate.
                    auto& bobScene = *slot.Emplace<VisibleScene>();
                    auto& bobWorld = *slot.Emplace<WorldRenderer>();
                    if (!bobWorld.Capture(memory, st->BobScene, bobScene, st->Harness->FakeOwner, luisa)) return false;
                    // Verify VisibleScene::Apply preserved +Y bucket 2 on secBobFront (y=0.125 <= eye.y=0.40)
                    // and excluded +Y bucket 2 on secBobBack (y=0.625 > eye.y=0.40) without any manual Mask override.
                    if (bobWorld.Layers().size() != 2u) return false;
                    if ((bobWorld.Layers()[0].Mask & (1u << 2u)) == 0u) return false;
                    if ((bobWorld.Layers()[1].Mask & (1u << 2u)) != 0u) return false;

                    // Production main-view ManagedTerrain candidate generation (WorldRenderer::Terrain -> ManagedTerrain::Create)
                    // without overriding VisibleLayer::Mask.
                    WorldDraw bobMark{};
                    bobMark.Opcode = 27u;
                    bobMark.Size = sizeof(WorldDraw);
                    bobMark.Domain = LUCIORA_WORLD_LIT;
                    bobMark.Layer = 1u;  // LUCIORA_SOLID + 1
                    bobMark.Atlas = 0u;
                    bobMark.Light = 1u;
                    bobMark.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                    bobMark.Semantic = static_cast<uint32_t>(SemanticKind::ManagedTerrain);
                    bobMark.Sky = UINT32_MAX;
                    bobMark.Clouds = UINT32_MAX;
                    bobMark.CloudsDepth = UINT32_MAX;
                    bobMark.Water = UINT32_MAX;
                    bobMark.Overlay = UINT32_MAX;
                    std::vector<radray::byte> bobDrawWire;
                    {
                        wire::Draw wd{};
                        wd.Opcode = 14u;
                        wd.Size = sizeof(wire::Draw) + 2u * sizeof(wire::Binding);
                        wd.Kind = 3u;
                        wd.Count = 1u;
                        wd.Instances = 1u;
                        wd.Scissor = {0, 0, kWidth, kHeight};
                        wd.Bindings = 2u;
                        AppendPod(bobDrawWire, wd);
                        wire::Binding bA{};
                        bA.Resource = reinterpret_cast<uint64_t>(&st->Harness->AtlasTex);
                        bA.Kind = 5u;
                        bA.Format = 28u;
                        bA.Slot = 0u;
                        bA.Sampling = {0u, kAtlasMips, 1000.0f, 4u};
                        AppendPod(bobDrawWire, bA);
                        wire::Binding bL{};
                        bL.Resource = reinterpret_cast<uint64_t>(&st->Harness->LightTex);
                        bL.Kind = 5u;
                        bL.Format = 12u;
                        bL.Slot = 1u;
                        bL.Sampling = {0u, 1u, 0.0f, 1u};
                        AppendPod(bobDrawWire, bL);
                    }
                    static constexpr std::array<radray::gpu::TextureFormat, 1> kLdrFmt{radray::gpu::TextureFormat::RGBA8_UNORM};
                    const RasterPassTargets bobTargets{kLdrFmt, kWidth, kHeight, nullptr};
                    ManagedTerrain* bobManaged = nullptr;
                    if (!bobWorld.Terrain(memory, bobMark, bobDrawWire, st->Harness->FakeOwner, bobTargets, {0, 0, kWidth, kHeight}, bobManaged) ||
                        !bobManaged || bobManaged->TitanClusters().size() != 1u) {
                        return false;
                    }
                    if (!bobWorld.UploadBindless(graph)) return false;

                    const auto prodSpan = bobManaged->TitanClusters();
                    const auto bobProdCandBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = prodSpan.size_bytes(),
                         .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                         .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                        radray::RDGUploadSource::SnapshotBytes(std::as_bytes(prodSpan)));

                    // GPU-isolated unit test: force 0x7Fu so both secBobFront and secBobBack enter CullMainFrustum.
                    std::pmr::vector<VisibleLayer> bobLayers(&memory);
                    for (auto l : bobWorld.Layers()) {
                        l.Mask = 0x7Fu;
                        bobLayers.push_back(l);
                    }
                    std::pmr::vector<shaders::TitanClusterInstanceData> bobClusters(&memory);
                    if (!bobWorld.PackResidentClusters(memory, bobLayers, false, bobClusters) || bobClusters.size() != 2u) return false;
                    bobClusters[0].ClusterIdPlusOne = 1u;
                    bobClusters[1].ClusterIdPlusOne = 2u;
                    const auto bobCandBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = bobClusters.size() * sizeof(shaders::TitanClusterInstanceData),
                         .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                         .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                        radray::RDGUploadSource::SnapshotBytes(std::as_bytes(std::span{bobClusters})));

                    // [ISSUE-4] TitanCull must reject devices lacking IndirectFirstInstance or IndirectDraw.
                    {
                        FrameTextureImports noFiImports{graph, slot, st->LuisaNoFirstInst->Caps()};
                        WorldGraph wgNoFi{graph, noFiImports, *st->LuisaNoFirstInst, {}, {}, {}, {}, nullptr};
                        TitanCull rejectCull;
                        TitanCullOutputs rejectOut{};
                        if (rejectCull.CullMainFrustum(wgNoFi, bobWorld, bobCandBuf, 2u, 0u, kWidth, kHeight, shaders::kTitanCullAllMain, rejectOut)) {
                            return false;
                        }
                        TitanCullOutputs fakeP1{};
                        fakeP1.HasPhase2 = true;
                        if (rejectCull.CullPhase2(wgNoFi, bobWorld, bobCandBuf, fakeP1, {}, 2u, 0u, kWidth, kHeight, shaders::kTitanCullAllTwoPhase, rejectOut)) {
                            return false;
                        }
                        FrameTextureImports noIndImports{graph, slot, st->LuisaNoIndirect->Caps()};
                        WorldGraph wgNoInd{graph, noIndImports, *st->LuisaNoIndirect, {}, {}, {}, {}, nullptr};
                        if (rejectCull.CullMainFrustum(wgNoInd, bobWorld, bobCandBuf, 2u, 0u, kWidth, kHeight, shaders::kTitanCullAllMain, rejectOut)) {
                            return false;
                        }
                    }

                    FrameTextureImports imports{graph, slot, luisa.Caps()};
                    WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};
                    TitanCull cull;
                    TitanCullOutputs bobOut{};
                    if (!cull.CullMainFrustum(wg, bobWorld, bobCandBuf, 2u, 0u, kWidth, kHeight, shaders::kTitanCullAllMain, bobOut, true, false)) {
                        return false;
                    }
                    static constexpr std::array<TerrainArgument, 2> kTwoArgs{{{6u, 1u, 0u, 0, 0u}, {6u, 1u, 0u, 0, 1u}}};
                    const auto twoArgsBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = sizeof(kTwoArgs), .Usage = radray::gpu::BufferUse::Indirect},
                        radray::RDGUploadSource::Generated(
                            sizeof(kTwoArgs), kTwoArgs,
                            +[](const std::array<TerrainArgument, 2>& a, radray::RDGUploadWriteContext& c) noexcept {
                                std::memcpy(c.Bytes.data(), a.data(), sizeof(a));
                                return true;
                            }));
                    radray::RDGTextureHandle bobVisCulled{}, bobVisRef{}, bobProdVis{};
                    if (!drawSolidVis("Test.BobCulled", bobWorld, bobOut.SurvivingClusters, bobOut.IndirectArgs, bobOut.IndirectCounts, bobOut.UseIndirectCount, 2u, false, bobVisCulled)) return false;
                    if (!drawSolidVis("Test.BobRef", bobWorld, bobCandBuf, twoArgsBuf, {}, false, 2u, false, bobVisRef)) return false;
                    TitanCullOutputs bobProdOut{};
                    if (!cull.CullMainFrustum(wg, bobWorld, bobProdCandBuf, 1u, 0u, kWidth, kHeight, shaders::kTitanCullAllMain, bobProdOut, true, false)) {
                        return false;
                    }
                    if (!drawSolidVis("Test.BobProdCulled", bobWorld, bobProdOut.SurvivingClusters, bobProdOut.IndirectArgs, bobProdOut.IndirectCounts, bobProdOut.UseIndirectCount, 1u, false, bobProdVis)) return false;
                    copyBuf(bobOut.IndirectCounts, st->RbBobCounts, 16u);
                    copyImg(bobVisCulled, st->RbBobVisCulled);
                    copyImg(bobVisRef, st->RbBobVisRef);
                    copyBuf(bobProdOut.IndirectCounts, st->RbBobProdCounts, 16u);
                    copyImg(bobProdVis, st->RbBobProdVis);

                    // 2. [ISSUE-2] Cross-workgroup (>256 groups -> 2-level scan) equal-depth coplanar order preservation.
                    auto& orderScene = *slot.Emplace<VisibleScene>();
                    auto& orderWorld = *slot.Emplace<WorldRenderer>();
                    if (!orderWorld.Capture(memory, st->OrderScene, orderScene, st->Harness->FakeOwner, luisa)) return false;
                    if (!orderWorld.UploadBindless(graph)) return false;
                    std::pmr::vector<VisibleLayer> orderLayers(&memory);
                    for (auto l : orderWorld.Layers()) {
                        l.Mask = 0x7Fu;
                        orderLayers.push_back(l);
                    }
                    std::pmr::vector<shaders::TitanClusterInstanceData> protoClusters(&memory);
                    if (!orderWorld.PackResidentClusters(memory, orderLayers, false, protoClusters) || protoClusters.size() != 2u) return false;
                    const auto frontProto = protoClusters[0];
                    const auto backProto = protoClusters[1];

                    std::pmr::vector<shaders::TitanClusterInstanceData> manyCand(st->MultiGroupCount, backProto, &memory);
                    std::pmr::vector<TerrainArgument> manyDirectArgs(st->MultiGroupCount, &memory);
                    for (uint32_t i = 0u; i < st->MultiGroupCount; ++i) {
                        manyCand[i].ClusterIdPlusOne = i + 1u;
                        manyDirectArgs[i] = {6u, 1u, 0u, 0, i};
                    }
                    constexpr std::array<uint32_t, 4> kSurvivorSlots{0u, 65u, 4097u, 16385u};
                    for (uint32_t idx : kSurvivorSlots) {
                        manyCand[idx] = frontProto;
                        manyCand[idx].ClusterIdPlusOne = idx + 1u;
                    }
                    const auto manyCandBuf = graph.CreateBuffer({.Size = uint64_t{st->MultiGroupCount} * sizeof(shaders::TitanClusterInstanceData),
                                                                 .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination});
                    UploadClusterBufferChunked(graph, memory, manyCandBuf, std::move(manyCand));

                    const auto manyArgsBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = manyDirectArgs.size() * sizeof(TerrainArgument), .Usage = radray::gpu::BufferUse::Indirect},
                        radray::RDGUploadSource::SnapshotBytes(std::as_bytes(std::span{manyDirectArgs})));

                    TitanCullOutputs orderOut{};
                    if (!cull.CullMainFrustum(wg, orderWorld, manyCandBuf, st->MultiGroupCount, 0u, kWidth, kHeight, shaders::kTitanCullAllMain, orderOut, true, false)) {
                        return false;
                    }
                    radray::RDGTextureHandle orderVisCulled{}, orderVisRef{};
                    if (!drawSolidVis("Test.OrderCulled", orderWorld, orderOut.SurvivingClusters, orderOut.IndirectArgs, orderOut.IndirectCounts, orderOut.UseIndirectCount, st->MultiGroupCount, false, orderVisCulled)) return false;
                    if (!drawSolidVis("Test.OrderRef", orderWorld, manyCandBuf, manyArgsBuf, {}, false, st->MultiGroupCount, false, orderVisRef)) return false;
                    copyBuf(orderOut.IndirectCounts, st->RbOrderCounts, 16u);
                    copyBuf(orderOut.SurvivingClusters, st->RbOrderClusters, 4u * sizeof(shaders::TitanClusterInstanceData));
                    copyImg(orderVisCulled, st->RbOrderVisCulled);
                    copyImg(orderVisRef, st->RbOrderVisRef);

                    // 3. [ISSUE-3] Wireframe mode disables subpixel culling so 1px wireframe edges remain intact.
                    if (st->SupportsWireframe) {
                        auto& wireScene = *slot.Emplace<VisibleScene>();
                        auto& wireWorld = *slot.Emplace<WorldRenderer>();
                        if (!wireWorld.Capture(memory, st->WireScene, wireScene, st->Harness->FakeOwner, luisa)) return false;
                        if (!wireWorld.WireframeEnabled() || !wireWorld.UploadBindless(graph)) return false;
                        std::pmr::vector<VisibleLayer> wireLayers(&memory);
                        for (auto l : wireWorld.Layers()) {
                            l.Mask = 0x7Fu;
                            wireLayers.push_back(l);
                        }
                        std::pmr::vector<shaders::TitanClusterInstanceData> wireClusters(&memory);
                        if (!wireWorld.PackResidentClusters(memory, wireLayers, false, wireClusters) || wireClusters.size() != 1u) return false;
                        wireClusters[0].ClusterIdPlusOne = 1u;
                        const auto wireCandBuf = graph.CreateDynamicBuffer(
                            {.MaxSize = sizeof(shaders::TitanClusterInstanceData),
                             .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                             .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                            radray::RDGUploadSource::SnapshotBytes(std::as_bytes(std::span{wireClusters})));
                        TitanCullOutputs wireOut{};
                        if (!cull.CullMainFrustum(wg, wireWorld, wireCandBuf, 1u, 0u, kWidth, kHeight, shaders::kTitanCullAllTwoPhase, wireOut, true, false)) {
                            return false;
                        }
                        radray::RDGTextureHandle wireVisCulled{}, wireVisRef{};
                        if (!drawSolidVis("Test.WireCulled", wireWorld, wireOut.SurvivingClusters, wireOut.IndirectArgs, wireOut.IndirectCounts, wireOut.UseIndirectCount, 1u, true, wireVisCulled)) return false;
                        if (!drawSolidVis("Test.WireRef", wireWorld, wireCandBuf, twoArgsBuf, {}, false, 1u, true, wireVisRef)) return false;
                        copyBuf(wireOut.IndirectCounts, st->RbWireCounts, 16u);
                        copyImg(wireVisCulled, st->RbWireVisCulled);
                        copyImg(wireVisRef, st->RbWireVisRef);
                    }

                    // 4. [ISSUE-5] Exact 65,535 * 64 (4,194,240) and 65,535 * 64 + 1 (4,194,241 -> 65,536 workgroups) 2D dispatch.
                    if (st->CanTestOver65535 && st->BigCandGpu) {
                        const auto bigHandle = graph.ImportPersistentOwned(st->BigCandGpu);
                        const uint64_t bigBytes = uint64_t{kOver65535Count} * sizeof(shaders::TitanClusterInstanceData);
                        constexpr uint64_t kZeroChunk = 2u << 20;
                        for (uint64_t off = 0u; off < bigBytes; off += kZeroChunk) {
                            const uint64_t sz = std::min(kZeroChunk, bigBytes - off);
                            graph.UploadBuffer(
                                bigHandle, off,
                                radray::RDGUploadSource::Generated(
                                    sz, uint8_t{0},
                                    +[](const uint8_t&, radray::RDGUploadWriteContext& c) noexcept {
                                        std::memset(c.Bytes.data(), 0, c.Bytes.size());
                                        return true;
                                    }));
                        }
                        const auto placeSurvivor = [&](uint32_t slotIdx) {
                            auto cl = frontProto;
                            cl.ClusterIdPlusOne = slotIdx + 1u;
                            graph.UploadBuffer(
                                bigHandle,
                                uint64_t{slotIdx} * sizeof(cl),
                                radray::RDGUploadSource::Generated(
                                    sizeof(cl), cl,
                                    +[](const shaders::TitanClusterInstanceData& v, radray::RDGUploadWriteContext& c) noexcept {
                                        std::memcpy(c.Bytes.data(), &v, sizeof(v));
                                        return true;
                                    }));
                        };
                        placeSurvivor(0u);
                        placeSurvivor(kLimit65535Count - 1u);
                        placeSurvivor(kLimit65535Count);  // Index 4,194,240 (workgroup 65,536)!

                        TitanCullOutputs bigOutA{}, bigOutB{};
                        if (!cull.CullMainFrustum(wg, orderWorld, bigHandle, kLimit65535Count, 0u, kWidth, kHeight, shaders::kTitanCullAllMain, bigOutA, true, false)) {
                            return false;
                        }
                        if (!cull.CullMainFrustum(wg, orderWorld, bigHandle, kOver65535Count, 0u, kWidth, kHeight, shaders::kTitanCullAllMain, bigOutB, true, false)) {
                            return false;
                        }
                        copyBuf(bigOutA.IndirectCounts, st->RbBigCountsA, 16u);
                        copyBuf(bigOutB.IndirectCounts, st->RbBigCountsB, 16u);
                        copyBuf(bigOutB.SurvivingClusters, st->RbBigClustersB, 3u * sizeof(shaders::TitanClusterInstanceData));
                    }
                    return true;
                };

                h->Scheduler->BeginFrame();
                h->Pipeline->Active = &regParams;
                const auto regRun = h->Scheduler->RunFrame();
                h->Scheduler->WaitIdle();
                h->Pipeline->Active = nullptr;
                CHECK(regRun != radray::FrameRunResult::DeviceLost && regParams.Ok);

                // Verify [ISSUE-1] view-bobbing results (GPU-isolated and full production candidate path).
                std::array<uint32_t, 4> bobCounts{}, bobProdCounts{};
                CHECK(rbBobCounts->InvalidateMappedRange({0u, 16u}));
                std::memcpy(bobCounts.data(), rbBobCounts->GetMappedData().Get(), 16u);
                CHECK(bobCounts[0] == 1u && bobCounts[1] == 0u);
                CHECK(rbBobProdCounts->InvalidateMappedRange({0u, 16u}));
                std::memcpy(bobProdCounts.data(), rbBobProdCounts->GetMappedData().Get(), 16u);
                CHECK(bobProdCounts[0] == 1u && bobProdCounts[1] == 0u);
                std::vector<uint32_t> bobVisCulledImg, bobVisRefImg, bobProdVisImg;
                CHECK(readImgU32(rbBobVisCulled.get(), bobVisCulledImg));
                CHECK(readImgU32(rbBobVisRef.get(), bobVisRefImg));
                CHECK(readImgU32(rbBobProdVis.get(), bobProdVisImg));
                CHECK(bobVisCulledImg == bobVisRefImg);
                CHECK(bobProdVisImg == bobVisRefImg);
                CHECK(std::ranges::any_of(bobProdVisImg, [](uint32_t v) { return (v >> 6u) == 1u; }));

                // Verify [ISSUE-2] cross-workgroup 2-level scan equal-depth order preservation.
                std::array<uint32_t, 4> orderCounts{};
                CHECK(rbOrderCounts->InvalidateMappedRange({0u, 16u}));
                std::memcpy(orderCounts.data(), rbOrderCounts->GetMappedData().Get(), 16u);
                CHECK(orderCounts[0] == 4u && orderCounts[1] == 0u);
                std::array<shaders::TitanClusterInstanceData, 4> orderSurvivors{};
                CHECK(rbOrderClusters->InvalidateMappedRange({0u, sizeof(orderSurvivors)}));
                std::memcpy(orderSurvivors.data(), rbOrderClusters->GetMappedData().Get(), sizeof(orderSurvivors));
                CHECK(orderSurvivors[0].ClusterIdPlusOne == 1u);
                CHECK(orderSurvivors[1].ClusterIdPlusOne == 66u);
                CHECK(orderSurvivors[2].ClusterIdPlusOne == 4098u);
                CHECK(orderSurvivors[3].ClusterIdPlusOne == 16386u);
                std::vector<uint32_t> orderVisCulledImg, orderVisRefImg;
                CHECK(readImgU32(rbOrderVisCulled.get(), orderVisCulledImg));
                CHECK(readImgU32(rbOrderVisRef.get(), orderVisRefImg));
                CHECK(orderVisCulledImg == orderVisRefImg);
                CHECK(orderVisCulledImg[32u * kWidth + 32u] == (16386u << 6u));

                // Verify [ISSUE-3] wireframe subpixel preservation.
                if (supportsWireframe) {
                    std::array<uint32_t, 4> wireCounts{};
                    CHECK(rbWireCounts->InvalidateMappedRange({0u, 16u}));
                    std::memcpy(wireCounts.data(), rbWireCounts->GetMappedData().Get(), 16u);
                    CHECK(wireCounts[0] == 1u);
                    std::vector<uint32_t> wireVisCulledImg, wireVisRefImg;
                    CHECK(readImgU32(rbWireVisCulled.get(), wireVisCulledImg));
                    CHECK(readImgU32(rbWireVisRef.get(), wireVisRefImg));
                    CHECK(wireVisCulledImg == wireVisRefImg);
                    CHECK(std::ranges::any_of(wireVisCulledImg, [](uint32_t v) { return (v >> 6u) == 1u; }));
                }

                // Verify [ISSUE-5] 65,535 * 64 and 65,535 * 64 + 1 (65,536 workgroups) 2D dispatch & ordered compaction.
                if (canTestOver65535) {
                    std::array<uint32_t, 4> bigCountsA{}, bigCountsB{};
                    CHECK(rbBigCountsA->InvalidateMappedRange({0u, 16u}));
                    std::memcpy(bigCountsA.data(), rbBigCountsA->GetMappedData().Get(), 16u);
                    CHECK(bigCountsA[0] == 2u && bigCountsA[1] == 0u);

                    CHECK(rbBigCountsB->InvalidateMappedRange({0u, 16u}));
                    std::memcpy(bigCountsB.data(), rbBigCountsB->GetMappedData().Get(), 16u);
                    CHECK(bigCountsB[0] == 3u && bigCountsB[1] == 0u);

                    std::array<shaders::TitanClusterInstanceData, 3> bigSurvivors{};
                    CHECK(rbBigClustersB->InvalidateMappedRange({0u, sizeof(bigSurvivors)}));
                    std::memcpy(bigSurvivors.data(), rbBigClustersB->GetMappedData().Get(), sizeof(bigSurvivors));
                    CHECK(bigSurvivors[0].ClusterIdPlusOne == 1u);
                    CHECK(bigSurvivors[1].ClusterIdPlusOne == kLimit65535Count);
                    CHECK(bigSurvivors[2].ClusterIdPlusOne == kOver65535Count);
                }
            }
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
            luciora_terrain_section_desc secW{}, secB1{}, secB2{}, secS{}, secCoplanarP1{};
            const QuadSpec qWall = MakeFrontQuad(2.0f, 8.0f, 8.0f, 56.0f, 56.0f);         // z = -2, depth = 0.05
            const QuadSpec qBack1 = MakeFrontQuad(8.0f, 18.0f, 24.0f, 25.0f, 31.0f);      // z = -8, depth = 0.0125 (7x7 px SOLID behind W)
            const QuadSpec qBack2 = MakeFrontQuad(8.0f, 34.0f, 24.0f, 41.0f, 31.0f);      // z = -8, depth = 0.0125 (7x7 px CUTOUT behind W)
            const QuadSpec qSide = MakeFrontQuad(4.0f, 0.0f, 16.0f, 6.0f, 48.0f);         // z = -4, depth = 0.025 (unoccluded)
            const QuadSpec qCoplanarP1 = MakeFrontQuad(8.0f, 20.0f, 2.0f, 42.0f, 48.0f);  // z = -8, depth = 0.0125 (extends above W into y=[2..7] so P1 keeps it)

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
            CHECK(AppendSectionToHeap(pageBytes, 5u, {0, 0, -8}, LUCIORA_SOLID,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                      {&qCoplanarP1, 1u}, 1u, secCoplanarP1));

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
                // Exercise finite max_lod > 2^32 (Float.MAX_VALUE from Java sampler backend).
                ctx.AtlasSampling = {0u, kAtlasMips, std::numeric_limits<float>::max(), 4u};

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

                const luciora_terrain_section_desc allSecs[]{secW, secB1, secB2, secS, secCoplanarP1};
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
                        h.get(), &seqCull, &seqScene, {}, sceneBytes, pageBytes, &pageBuf, uploadPage, forceFallback, false, false, rbP1Counts.get(), rbP2Counts.get(), rbVisOut.get(), rbVisRef.get(), rbDepthOut.get(), rbDepthRef.get()};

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

                        std::pmr::vector<shaders::TitanClusterInstanceData> solidClusters(&memory);
                        std::pmr::vector<shaders::TitanClusterInstanceData> cutoutClusters(&memory);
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

                        const auto indexBuf = graph.CreateBuffer({.Size = 6u * sizeof(uint16_t),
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
                                                       .Usage = TextureUse::RenderTarget | TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource});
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

                        // Two-phase run (matching TitanWorldPipeline: separate P1/P2 VisBuffer targets + MergePhase2VisBuffer).
                        radray::RDGTextureHandle visOut{}, depthOut{};
                        makeTargets(visOut, depthOut);
                        TitanCullOutputs p1Out{}, p2Out{};
                        if (!st->Cull->CullMainFrustum(wg, st->World, candidateBuf, solidCount, cutoutCount, kWidth, kHeight,
                                                       shaders::kTitanCullAllTwoPhase, p1Out, true, st->ForceFallback)) {
                            return false;
                        }
                        st->HasPhase2 = p1Out.HasPhase2;
                        st->UsedIndirectCount = p1Out.UseIndirectCount;

                        radray::RDGBufferHandle p2CountsBuf{};
                        if (!p1Out.HasPhase2) {
                            drawVis("Suite6.VisP1", p1Out, visOut, depthOut);
                        } else {
                            const auto visP1 = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                                    .Width = kWidth,
                                                                    .Height = kHeight,
                                                                    .DepthOrArraySize = 1u,
                                                                    .MipLevels = 1u,
                                                                    .SampleCount = 1u,
                                                                    .Format = TextureFormat::R32_UINT,
                                                                    .Usage = TextureUse::RenderTarget | TextureUse::Resource});
                            const auto visP2 = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                                    .Width = kWidth,
                                                                    .Height = kHeight,
                                                                    .DepthOrArraySize = 1u,
                                                                    .MipLevels = 1u,
                                                                    .SampleCount = 1u,
                                                                    .Format = TextureFormat::R32_UINT,
                                                                    .Usage = TextureUse::RenderTarget | TextureUse::Resource});
                            graph.AddClearColor(visP1, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                            graph.AddClearColor(visP2, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                            drawVis("Suite6.VisP1", p1Out, visP1, depthOut);

                            radray::RDGTextureHandle earlyHiZ{};
                            if (!st->Cull->BuildHiZ(wg, depthOut, kWidth, kHeight, earlyHiZ)) return false;
                            if (!st->Cull->CullPhase2(wg, st->World, candidateBuf, p1Out, earlyHiZ, solidCount, cutoutCount,
                                                      kWidth, kHeight, shaders::kTitanCullAllTwoPhase, p2Out, true, st->ForceFallback)) {
                                return false;
                            }
                            drawVis("Suite6.VisP2", p2Out, visP2, depthOut);
                            if (!st->Cull->MergePhase2VisBuffer(wg, visP1, visP2, earlyHiZ, depthOut, visOut, kWidth, kHeight)) {
                                return false;
                            }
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
                const bool expectS6IndirectCount = suiteCaps.IndirectDrawCount &&
                                                   3u <= suiteCaps.MaxDrawIndirectCount &&
                                                   1u <= suiteCaps.MaxDrawIndirectCount;
                StepResult f0{};
                CHECK(runStep(makeSceneBytes(100u, true, visAll, false, 0u), true, f0));
                CHECK(!f0.HasPhase2);
                CHECK(f0.P1Counts[0] == 3u && f0.P1Counts[1] == 1u && f0.P1Counts[2] == 0u);
                if (forceFallback) {
                    CHECK(!f0.UsedIndirectCount);
                } else {
                    CHECK(f0.UsedIndirectCount == expectS6IndirectCount);
                }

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

                // Frame 3a/3b: moving camera reprojection (PrevCameraOffset = -4.25f via floor-encoded block + nonnegative fraction).
                // Frame 3a at +2.375 places W over x=[0,18) and occludes B1 at [8.5,15.5] (mip 3 tx=1) while leaving B2 outside W;
                // Frame 3b moves camera to -1.875 so only B1 is deferred by reprojected PrevHiZ and disoccluded at x=[25.5,32.5] in P2.
                StepResult f3a{};
                CHECK(runStep(makeSceneBytes(100u, false, visAll, false, 0u, {2, 0, 0}, {0.375f, 0.0f, 0.0f}), false, f3a));
                StepResult f3b{};
                CHECK(runStep(makeSceneBytes(100u, false, visAll, false, 0u, {-2, 0, 0}, {0.125f, 0.0f, 0.0f}), false, f3b));
                CHECK(f3b.HasPhase2);
                CHECK(f3b.P1Counts[0] == 2u && f3b.P1Counts[1] == 1u && f3b.P1Counts[2] == 1u);
                CHECK(f3b.P2Counts[0] == 1u && f3b.P2Counts[1] == 0u);
                CHECK(f3b.VisOut[28u * kWidth + 29u] == (2u << 6u));  // Disoccluded B1 SOLID redrawn in P2 (srcIdx 1 -> id 2)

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

                // Frame 7a/7b: [ISSUE-2] Cross-phase equal-depth coplanar tie-breaking across SOLID & CUTOUT.
                // Candidate order on Frame 7b: B1 (id=1, SOLID, deferred to P2) -> CoplanarP1 (id=2, SOLID, drawn in P1)
                // -> B2 (id=3, CUTOUT, deferred to P2), all coplanar at z = -8 (Reverse-Z depth = 0.0125).
                const uint32_t visCoplanarOcc[]{1u, 2u, 3u, 5u};
                const uint32_t visCoplanarDisocc[]{2u, 3u, 5u};
                StepResult f7a{};
                CHECK(runStep(makeSceneBytes(300u, true, visCoplanarOcc, false, 0u), false, f7a));
                StepResult f7b{};
                CHECK(runStep(makeSceneBytes(300u, false, visCoplanarDisocc, false, 0u), false, f7b));
                CHECK(f7b.HasPhase2);
                CHECK(f7b.P1Counts[0] == 1u && f7b.P1Counts[1] == 0u && f7b.P1Counts[2] == 2u);
                CHECK(f7b.P2Counts[0] == 1u && f7b.P2Counts[1] == 1u);
                CHECK(f7b.VisOut[28u * kWidth + 19u] == (1u << 6u));  // B1 alone in P2
                CHECK(f7b.VisOut[28u * kWidth + 22u] == (2u << 6u));  // Equal-depth P2 (id=1) < P1 (id=2) -> P1 wins!
                CHECK(f7b.VisOut[28u * kWidth + 36u] == (3u << 6u));  // Equal-depth P2 CUTOUT (id=3) > P1 (id=2) -> P2 wins!
                CHECK(f7b.VisOut[28u * kWidth + 40u] == (2u << 6u));  // P2 CUTOUT discarded right half -> P1 preserved!
                return true;
            };

            CHECK(runSequence(false));
            CHECK(runSequence(true));
        }

        // ---------------------------------------------------------------------
        // Suite 7: [CP-3] 360-degree Virtual Shadow Map (VSM)
        // Frame 0: behind-camera tower casts shadow onto front ground (D3D12/Vulkan Y parity)
        // Frame 1: steady state 100% static cache hit (dirtyCount == 0, identical visibility)
        // Frame 2: 16^3 dirty-section incremental removal invalidates only affected pages
        // Frame 3 -> Frame 4: dynamic rigid entity moves across ground with dirtyCount == 0
        // ---------------------------------------------------------------------
        {
            std::vector<uint8_t> pageBytes;
            luciora_terrain_section_desc secGroundW{}, secGroundE{}, secTower{};
            const QuadSpec qGroundW{
                .Pos = {{{-16.0f, 0.0f, -2.0f}, {0.0f, 0.0f, -2.0f}, {0.0f, 0.0f, -16.0f}, {-16.0f, 0.0f, -16.0f}}},
                .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                .R = 200u,
                .G = 200u,
                .B = 200u,
                .Alpha = 255u};
            const QuadSpec qGroundE{
                .Pos = {{{0.0f, 0.0f, -2.0f}, {16.0f, 0.0f, -2.0f}, {16.0f, 0.0f, -16.0f}, {0.0f, 0.0f, -16.0f}}},
                .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                .R = 200u,
                .G = 200u,
                .B = 200u,
                .Alpha = 255u};
            // Behind camera at z = +4 (never in visible list), spanning x in [-1, 1], y in [0, 10].
            const QuadSpec qTower{
                .Pos = {{{-1.0f, 0.0f, 4.0f}, {-1.0f, 10.0f, 4.0f}, {1.0f, 10.0f, 4.0f}, {1.0f, 0.0f, 4.0f}}},
                .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                .R = 160u,
                .G = 120u,
                .B = 90u,
                .Alpha = 255u};

            CHECK(AppendSectionToHeap(pageBytes, 1u, {-16, 0, -16}, LUCIORA_SOLID,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                      {&qGroundW, 1u}, 1u, secGroundW));
            CHECK(AppendSectionToHeap(pageBytes, 2u, {0, 0, -16}, LUCIORA_SOLID,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                      {&qGroundE, 1u}, 1u, secGroundE));
            // Quads 0..62 share qTower's -Z normal bucket so all 64 quads pack into a single 384-index
            // cluster, but sit far west at x in [-7.5, -7.0] so ONLY the 64th quad (towerQuads[63]) can
            // occlude probes 0 and 1.
            const QuadSpec qTowerDummy{
                .Pos = {{{-7.5f, 0.0f, 4.0f}, {-7.5f, 0.5f, 4.0f}, {-7.0f, 0.5f, 4.0f}, {-7.0f, 0.0f, 4.0f}}},
                .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                .R = 160u,
                .G = 120u,
                .B = 90u,
                .Alpha = 255u};
            std::array<QuadSpec, 64u> towerQuads{};
            towerQuads.fill(qTowerDummy);
            towerQuads[63u] = qTower;
            CHECK(AppendSectionToHeap(pageBytes, 3u, {-8, 0, 4}, LUCIORA_SOLID,
                                      LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                      towerQuads, 1u, secTower));
            {
                uint32_t nonEmptyBuckets = 0u;
                uint32_t packedQuadsInBucket = 0u;
                for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) {
                    if (secTower.layers[0].buckets[b].quad_count > 0u) {
                        ++nonEmptyBuckets;
                        packedQuadsInBucket = secTower.layers[0].buckets[b].quad_count;
                    }
                }
                CHECK(nonEmptyBuckets == 1u && packedQuadsInBucket == 64u);
            }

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

            // Rigid unit horizontal quad (x in [-1, 1], y = 0, z in [-1, 1]) in StaticGeometryRegistry 24B layout.
            struct RigidVert {
                float Pos[3];
                float Uv[2];
                int8_t Norm[4];
            };
            static_assert(sizeof(RigidVert) == StaticGeometryRegistry::kModelVertexStride);
            const std::array<RigidVert, 4> rigidVerts{{
                {{-1.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, {0, 127, 0, 0}},
                {{-1.0f, 0.0f, -1.0f}, {0.0f, 0.0f}, {0, 127, 0, 0}},
                {{1.0f, 0.0f, -1.0f}, {1.0f, 0.0f}, {0, 127, 0, 0}},
                {{1.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, {0, 127, 0, 0}},
            }};
            auto rigidMeshBuf = radray::GpuBuffer::Create(
                                    device,
                                    {.Size = sizeof(rigidVerts),
                                     .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::CopyDestination})
                                    .Release();
            CHECK(rigidMeshBuf);

            // Probes in anchor-relative coords (anchor = {0, 0, 0}, eye = (0, 1.5, 0), sun = normalize(0, 0.7, 0.7)).
            // Tower shadow spans x in [-1, 1], z in [-6, 4].
            // Rigid Pose A at (-4, 2, -5) casts shadow over x in [-5, -3], z in [-8, -6].
            // Rigid Pose B at (+4, 2, -5) casts shadow over x in [+3, +5], z in [-8, -6].
            const std::array<shaders::TitanVsmProbePoint, 10> probes{{
                {0.0f, 0.0f, -4.0f, 0.0f},    // 0: tower shadow
                {0.0f, 0.0f, -5.0f, 0.0f},    // 1: tower shadow
                {0.0f, 0.0f, -9.0f, 0.0f},    // 2: beyond tower shadow tip (lit)
                {3.0f, 0.0f, -5.0f, 0.0f},    // 3: east of tower (lit)
                {-3.0f, 0.0f, -5.0f, 0.0f},   // 4: west of tower (lit)
                {10.0f, 0.0f, -12.0f, 0.0f},  // 5: far east lit ground (outside tower dirty box)
                {-4.0f, 0.0f, -7.0f, 0.0f},   // 6: rigid Pose A shadow
                {4.0f, 0.0f, -7.0f, 0.0f},    // 7: rigid Pose B shadow
                {-4.5f, 0.0f, -7.0f, 0.0f},   // 8: rigid Pose A interior
                {4.5f, 0.0f, -7.0f, 0.0f},    // 9: rigid Pose B interior
            }};
            constexpr uint32_t kProbeCount = static_cast<uint32_t>(probes.size());
            constexpr uint64_t kStatsBytes = 16u;
            constexpr uint64_t kProbeBytes = uint64_t{kProbeCount} * sizeof(float);

            auto makeRb = [&](uint64_t size) {
                return device
                    .CreateBuffer({.Size = size,
                                   .Memory = radray::gpu::MemoryType::HostReadBack,
                                   .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                    .Release();
            };
            auto rbStats = makeRb(kStatsBytes);
            auto rbProbes = makeRb(kProbeBytes);
            CHECK(rbStats && rbProbes);

            auto makeVsmSceneBytes = [&](uint64_t epoch,
                                         std::span<const luciora_terrain_section_desc> updates,
                                         std::span<const uint32_t> removed,
                                         std::span<const uint32_t> visible) {
                luciora_world_view_desc view = MakeBaseView();
                view.camera_block[0] = 0;
                view.camera_block[1] = 0;
                view.camera_block[2] = 0;
                view.camera_fraction[0] = 0.0f;
                view.camera_fraction[1] = 1.5f;
                view.camera_fraction[2] = 0.0f;

                WorldFrameContext ctx{};
                ctx.Block = &h->AtlasTex;
                ctx.Lightmap = &h->LightTex;
                ctx.MainDepth = &h->DepthTex;
                ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                ctx.AtlasSamplerFormat = 28u;
                // Exercise finite max_lod > 2^32 (Float.MAX_VALUE from Java sampler backend).
                ctx.AtlasSampling = {0u, kAtlasMips, std::numeric_limits<float>::max(), 4u};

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

                const uint32_t updatedBytes = static_cast<uint32_t>(updates.size() * sizeof(luciora_terrain_section_desc));
                const uint32_t visibleBytes = static_cast<uint32_t>(visible.size() * sizeof(uint32_t));
                const uint32_t removedBytes = static_cast<uint32_t>(removed.size() * sizeof(uint32_t));
                const uint32_t zero = 0u;
                std::vector<radray::byte> deltaPayload;
                AppendPod(deltaPayload, updatedBytes);
                AppendPod(deltaPayload, visibleBytes);
                AppendPod(deltaPayload, removedBytes);
                AppendPod(deltaPayload, zero);
                if (updatedBytes) AppendBytes(deltaPayload, updates.data(), updatedBytes);
                if (visibleBytes) AppendBytes(deltaPayload, visible.data(), visibleBytes);
                if (removedBytes) AppendBytes(deltaPayload, removed.data(), removedBytes);

                luciora_environment_desc envDesc{};
                envDesc.struct_size = sizeof(envDesc);
                envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                const float invSqrt2 = 0.70710678f;
                envDesc.sun_direction[0] = 0.0f;
                envDesc.sun_direction[1] = invSqrt2;
                envDesc.sun_direction[2] = invSqrt2;
                envDesc.has_temporal_history = 1u;
                std::vector<radray::byte> envPayload;
                AppendPod(envPayload, envDesc);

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
                appendChunk(4u, envPayload);

                struct SceneEnvelope {
                    uint32_t Op, TotalSize;
                    uint64_t Epoch;
                    uint32_t Options, ChunkCount;
                    int64_t Now, Fade;
                } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, 0u, 4u, 1000, 0};
                std::vector<radray::byte> out;
                AppendPod(out, env);
                out.insert(out.end(), sceneBody.begin(), sceneBody.end());
                return out;
            };

            auto makeRigidDesc = [](float worldX, float worldY, float worldZ) {
                // Camera eye is at (0, 1.5, 0).
                const float cx = worldX;
                const float cy = worldY - 1.5f;
                const float cz = worldZ;
                luciora_rigid_instance_desc inst{};
                inst.mesh_id = 1u;
                inst.color_argb = 0xFFFFFFFFu;
                inst.world_rel_matrix[0] = 1.0f;
                inst.world_rel_matrix[5] = 1.0f;
                inst.world_rel_matrix[10] = 1.0f;
                inst.world_rel_matrix[12] = cx;
                inst.world_rel_matrix[13] = cy;
                inst.world_rel_matrix[14] = cz;
                inst.world_rel_matrix[15] = 1.0f;
                std::copy_n(inst.world_rel_matrix, 16u, inst.prev_world_rel_matrix);
                inst.aabb_min[0] = cx - 1.0f;
                inst.aabb_min[1] = cy - 0.1f;
                inst.aabb_min[2] = cz - 1.0f;
                inst.aabb_max[0] = cx + 1.0f;
                inst.aabb_max[1] = cy + 0.1f;
                inst.aabb_max[2] = cz + 1.0f;
                inst.uv_rect[0] = 0.0f;
                inst.uv_rect[1] = 1.0f;
                inst.uv_rect[2] = 0.0f;
                inst.uv_rect[3] = 1.0f;
                return inst;
            };

            TitanVsm vsm;
            VisibleScene vsmScene;
            radray::IntrusivePtr<radray::GpuBuffer> vsmIdxResident;
            uint64_t vsmIdxUploaded = 0u;

            struct VsmStepResult {
                bool Active{};
                std::array<uint32_t, 4> Stats{};
                std::array<float, kProbeCount> Vis{};
            };

            auto runVsmStep = [&](const std::vector<radray::byte>& sceneBytes,
                                  bool uploadAssets,
                                  const luciora_rigid_instance_desc* rigidInst,
                                  VsmStepResult& res) -> bool {
                struct StepState {
                    TestHarness* Harness{};
                    TitanVsm* Vsm{};
                    VisibleScene* Scene{};
                    WorldRenderer World{};
                    radray::IntrusivePtr<radray::GpuBuffer>* IdxResident{};
                    uint64_t* IdxUploaded{};
                    std::span<const radray::byte> SceneBytes;
                    std::span<const uint8_t> PageBytes;
                    std::span<const RigidVert> RigidVerts;
                    luciora_gpu_buffer* PageBuf{};
                    radray::GpuBuffer* RigidMeshBuf{};
                    const luciora_rigid_instance_desc* RigidInst{};
                    std::span<const shaders::TitanVsmProbePoint> Probes;
                    bool UploadAssets{};
                    bool Active{};
                    radray::gpu::Buffer* RbStats{};
                    radray::gpu::Buffer* RbProbes{};
                } state{
                    h.get(), &vsm, &vsmScene, {}, &vsmIdxResident, &vsmIdxUploaded, sceneBytes, pageBytes, rigidVerts, &pageBuf, rigidMeshBuf.Get(), rigidInst, probes, uploadAssets, false, rbStats.get(), rbProbes.get()};

                TestFramePipeline::RunParams rp{};
                rp.HookData = &state;
                rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                    auto* st = static_cast<StepState*>(ud);
                    auto& memory = slot.GetMemoryResource();
                    auto& luisa = st->Harness->Pipeline->Luisa();
                    auto& dev = st->Harness->DeviceCtx->GetDevice();

                    if (st->UploadAssets) {
                        const auto pageHandle = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                        graph.UploadBuffer(pageHandle, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));
                        graph.MarkOutput(pageHandle);
                        const auto rigidHandle = graph.ImportPersistentOwned(radray::IntrusivePtr<radray::GpuBuffer>(st->RigidMeshBuf));
                        graph.UploadBuffer(rigidHandle, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->RigidVerts)));
                        graph.MarkOutput(rigidHandle);
                    }

                    auto& world = st->World;
                    if (!world.Capture(memory, st->SceneBytes, *st->Scene, st->Harness->FakeOwner, luisa)) return false;
                    // Intentionally request only 1 quad (6 indices) for the main view while the behind-camera
                    // tower packs a full 64-quad (384-index) cluster to verify VSM never overreads Scene->Indices().
                    world.RequireQuads(1u);
                    if (!world.ImportIndices(graph, dev, *st->IdxResident, *st->IdxUploaded)) return false;
                    if (!world.UploadBindless(graph)) return false;

                    // Fill MainDepth with the front-facing ground sections (sec 1 and sec 2).
                    std::pmr::vector<VisibleLayer> groundLayers(&memory);
                    for (const auto& l : world.Layers()) {
                        groundLayers.push_back(l);
                    }
                    std::pmr::vector<shaders::TitanClusterInstanceData> groundClusters(&memory);
                    if (!world.PackResidentClusters(memory, groundLayers, false, groundClusters)) return false;
                    if (groundClusters.empty()) return false;
                    auto groundArray = FrameArray<shaders::TitanClusterInstanceData>(memory, groundClusters.size());
                    std::copy(groundClusters.begin(), groundClusters.end(), groundArray.begin());

                    const auto groundBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = groundArray.size_bytes(),
                         .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                         .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                        radray::RDGUploadSource::BorrowedBytes(std::as_bytes(groundArray)));

                    using radray::gpu::TextureDimension;
                    using radray::gpu::TextureFormat;
                    using radray::gpu::TextureUse;
                    const auto mainDepth = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                                .Width = kWidth,
                                                                .Height = kHeight,
                                                                .DepthOrArraySize = 1u,
                                                                .MipLevels = 1u,
                                                                .SampleCount = 1u,
                                                                .Format = TextureFormat::D32_FLOAT,
                                                                .Usage = TextureUse::DepthStencilWrite | TextureUse::Resource});
                    graph.AddClearDepthStencil(mainDepth, {0.0f, 0u}, true, false);

                    auto depthProg = luisa.Acquire(shaders::TitanDepthShaderDesc());
                    auto probeProg = luisa.Acquire(shaders::TitanVsmProbeShaderDesc());
                    if (!depthProg || !probeProg) return false;

                    {
                        shaders::TitanVisBufferParams vp{};
                        const auto& v = world.View();
                        std::copy_n(v.projection, 16u, vp.Projection);
                        std::copy_n(v.view_rotation, 16u, vp.Rotation);
                        std::copy_n(v.camera_block, 3u, vp.Camera);
                        std::copy_n(v.camera_fraction, 3u, vp.Fraction);

                        struct DepthPassData {
                            WorldRenderer* World{};
                            LuisaRasterProgram<shaders::TitanDepthSignature> Prog;
                            LuisaGlobalAllocation Globals;
                            radray::RDGBufferHandle Clusters;
                            radray::RDGBufferHandle Indices;
                            uint32_t Count{};
                            shaders::TitanVisBufferParams Params{};
                            radray::gpu::GraphicsPipelineState* Pso{};
                            LuisaPreparedBinding Prepared{};
                            radray::gpu::IndexBufferView IndexView{};
                            radray::gpu::VertexBufferBinding Vbv{};
                        };
                        const auto globals = AllocateLuisaGlobalBuffer(graph, *depthProg.Object(), 1u);
                        auto pass = graph.AddRasterPass(
                            "Suite7.GroundDepth",
                            DepthPassData{&world, depthProg, globals, groundBuf, world.Indices(),
                                          static_cast<uint32_t>(groundClusters.size()), vp},
                            +[](radray::RDGRasterPassBuilder& builder, DepthPassData& d) {
                                using radray::gpu::BufferSyncState;
                                builder.ReadBuffer(d.Clusters, BufferSyncState::Vertex());
                                builder.ReadBuffer(d.Indices, BufferSyncState::Index());
                                if (d.Globals.IsValid()) builder.ReadBuffer(d.Globals.Buffer, BufferSyncState::ShaderRead());
                                if (d.World->BindlessSlotTable().IsValid()) builder.ReadBuffer(d.World->BindlessSlotTable(), BufferSyncState::ShaderRead());
                                if (d.World->BindlessBufferMeta().IsValid()) builder.ReadBuffer(d.World->BindlessBufferMeta(), BufferSyncState::ShaderRead());
                                for (const auto& ph : d.World->TerrainPageHandles()) {
                                    builder.ReadBuffer(ph, BufferSyncState::ShaderRead());
                                }
                            },
                            +[](const DepthPassData& d, radray::RDGRasterPassContext& c) noexcept {
                                auto& enc = c.GetEncoder();
                                enc.SetViewport({0.0f, 0.0f, float(kWidth), float(kHeight), 0.0f, 1.0f});
                                enc.SetScissor({0, 0, kWidth, kHeight});
                                enc.BindGraphicsPipelineState(d.Pso);
                                if (!BindPreparedLuisa(enc, d.Prepared)) return false;
                                enc.BindIndexBuffer(d.IndexView);
                                enc.BindVertexBuffers({&d.Vbv, 1u});
                                enc.DrawIndexed(6u, d.Count, 0u, 0, 0u);
                                return enc.IsValid();
                            },
                            +[](DepthPassData& d, radray::RDGPrepareContext& c) noexcept {
                                LuisaGraphicsKey key{};
                                key.Primitive.Cull = radray::gpu::CullMode::None;
                                key.DepthStencil = radray::gpu::DepthStencilState{
                                    .Format = TextureFormat::D32_FLOAT,
                                    .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                                key.DepthStencil->DepthTestEnable = true;
                                key.DepthStencil->DepthWriteEnable = true;
                                ManagedTerrain::MakeClusterVertexInput(
                                    key.VertexLayouts, key.VertexAttributes, ManagedTerrain::ClusterVertexInputMode::Depth);
                                d.Pso = d.Prog.Graphics(key);
                                if (!d.Pso) return false;
                                auto* heapSet = d.World->PrepareBindlessHeap(c, d.Prog.Object()->BindlessBufferLayout());
                                if (!heapSet) return false;
                                const LuisaBindlessInput pages{
                                    .SlotTable = d.World->BindlessSlotTable(),
                                    .BufferMetadata = d.World->BindlessBufferMeta(),
                                    .SlotCount = d.World->TerrainPageCount(),
                                    .BufferHeapSet = heapSet};
                                if (!PrepareLuisaBinding(c, BindLuisaArgs(d.Prog, d.Params, pages), d.Globals, 0u, d.Prepared)) {
                                    return false;
                                }
                                d.IndexView = FrameIndexView(c.ResolveBuffer(d.Indices));
                                d.Vbv = {0u, FrameVertexView(c.ResolveBuffer(d.Clusters))};
                                return true;
                            });
                        pass.SetRenderArea({0, 0, kWidth, kHeight});
                        pass.SetDepthStencil(mainDepth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                             radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                                             radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0.0f, 0u});
                    }

                    radray::RDGBufferHandle instancesBuf{};
                    std::vector<TitanVsmRigidInput> rigidInputs;
                    if (st->RigidInst) {
                        const luciora_rigid_instance_desc instCopy = *st->RigidInst;
                        instancesBuf = graph.CreateDynamicBuffer(
                            {.MaxSize = sizeof(instCopy),
                             .Usage = radray::gpu::BufferUse::Resource,
                             .Alignment = 16u},
                            radray::RDGUploadSource::Generated(
                                sizeof(instCopy), instCopy,
                                +[](const luciora_rigid_instance_desc& val, radray::RDGUploadWriteContext& ctx) noexcept {
                                    if (ctx.Bytes.size() != sizeof(val)) return false;
                                    std::memcpy(ctx.Bytes.data(), &val, sizeof(val));
                                    return true;
                                }));
                        rigidInputs.push_back({.Mesh = st->RigidMeshBuf,
                                               .MeshOffset = 0u,
                                               .MeshBytes = st->RigidVerts.size_bytes(),
                                               .InstanceOffset = 0u,
                                               .InstanceBytes = sizeof(instCopy),
                                               .IndexCount = 6u,
                                               .InstanceCount = 1u,
                                               .Albedo = &st->Harness->AtlasTex,
                                               .AlbedoSampling = {0u, 1u, 0.0f, 1u},
                                               .Cutout = false,
                                               .LinearFilter = false,
                                               .AlphaCutoff = 0.0f});
                    }

                    FrameTextureImports imports{graph, slot, luisa.Caps()};
                    WorldGraph wg{graph, imports, luisa, instancesBuf, {}, {}, {}, nullptr};
                    CompiledWorldFrame frame{};
                    frame.Scene = &world;

                    TitanVsmOutputs vsmOut{};
                    if (!st->Vsm->BuildForRigids(
                            wg, frame, rigidInputs, mainDepth, kWidth, kHeight,
                            TitanVsmSettings{.CascadeCount = 4u, .AllowReadback = true},
                            vsmOut)) {
                        return false;
                    }
                    st->Active = vsmOut.Active;
                    if (!vsmOut.Active) return false;
                    st->Vsm->CommitState();

                    // Run GPU probe shader over the ground query points using the real VSM PageTable + atlases.
                    const auto probePointsBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = st->Probes.size_bytes(),
                         .Usage = radray::gpu::BufferUse::Resource,
                         .Alignment = sizeof(shaders::TitanVsmProbePoint)},
                        radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->Probes)));
                    const auto probeOutBuf = graph.CreateBuffer({.Size = st->Probes.size() * sizeof(float),
                                                                 .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::UnorderedAccess | radray::gpu::BufferUse::CopySource});
                    const radray::RDGTextureViewDescriptor depthSrv{
                        .Dim = TextureDimension::Dim2D,
                        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = radray::gpu::TextureAspect::Depth},
                        .Usage = radray::gpu::TextureViewUsage::Resource};
                    const shaders::TitanVsmProbeParams pp{static_cast<uint32_t>(st->Probes.size()), 0.0004f, {0u, 0u}};
                    if (!AddLuisaComputePass(
                            graph,
                            "Suite7.VsmProbe",
                            BindLuisaArgs(
                                probeProg,
                                vsmOut.Params,
                                pp,
                                LuisaBufferInput{.Buffer = probePointsBuf},
                                LuisaBufferInput{.Buffer = vsmOut.PageTable},
                                LuisaTextureInput{.Texture = vsmOut.StaticAtlas, .View = depthSrv},
                                LuisaTextureInput{.Texture = vsmOut.DynamicAtlas, .View = depthSrv},
                                LuisaBufferInput{.Buffer = probeOutBuf}),
                            static_cast<uint32_t>(st->Probes.size()), 1u, 1u)) {
                        return false;
                    }

                    auto copyBuf = [&](radray::RDGBufferHandle src, radray::gpu::Buffer* dstBuf, uint64_t bytes) {
                        const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                        struct Cpy {
                            radray::RDGBufferHandle Src, Dst;
                            uint64_t Bytes;
                        };
                        auto p = graph.AddCopyPass(
                            "Suite7.CopyBuf", Cpy{src, dst, bytes},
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
                    copyBuf(vsmOut.StatsBuffer, st->RbStats, kStatsBytes);
                    copyBuf(probeOutBuf, st->RbProbes, kProbeBytes);
                    return true;
                };

                h->Scheduler->BeginFrame();
                h->Pipeline->Active = &rp;
                const auto run = h->Scheduler->RunFrame();
                h->Scheduler->WaitIdle();
                h->Pipeline->Active = nullptr;
                CHECK(run != radray::FrameRunResult::DeviceLost && rp.Ok && state.Active);
                res.Active = state.Active;
                CHECK(rbStats->InvalidateMappedRange({0u, kStatsBytes}));
                std::memcpy(res.Stats.data(), rbStats->GetMappedData().Get(), sizeof(res.Stats));
                CHECK(rbProbes->InvalidateMappedRange({0u, kProbeBytes}));
                std::memcpy(res.Vis.data(), rbProbes->GetMappedData().Get(), sizeof(res.Vis));
                return true;
            };

            const luciora_terrain_section_desc allSecs[]{secGroundW, secGroundE, secTower};
            const uint32_t visGround[]{1u, 2u};
            const uint32_t removeTower[]{3u};

            // Frame 0: behind-camera tower casts shadow onto front ground.
            VsmStepResult f0{};
            CHECK(runVsmStep(makeVsmSceneBytes(300u, allSecs, {}, visGround), true, nullptr, f0));
            CHECK(f0.Stats[0] > 0u);
            CHECK(f0.Stats[1] == 0u);
            CHECK(f0.Stats[2] == f0.Stats[0]);
            CHECK(f0.Stats[3] == 0u);
            CHECK(f0.Vis[0] == 0.0f && f0.Vis[1] == 0.0f);
            CHECK(f0.Vis[2] == 1.0f && f0.Vis[3] == 1.0f && f0.Vis[4] == 1.0f && f0.Vis[5] == 1.0f);
            CHECK(f0.Vis[6] == 1.0f && f0.Vis[7] == 1.0f);

            // Frame 1: steady state 100% cache hit.
            VsmStepResult f1{};
            CHECK(runVsmStep(makeVsmSceneBytes(300u, {}, {}, visGround), false, nullptr, f1));
            CHECK(f1.Stats[0] == f0.Stats[0]);
            CHECK(f1.Stats[1] == f1.Stats[0]);
            CHECK(f1.Stats[2] == 0u);
            CHECK(f1.Stats[3] == 0u);
            CHECK(f1.Vis == f0.Vis);

            // Frame 2: remove behind-camera tower section -> incremental dirty page redraw clears shadow.
            VsmStepResult f2{};
            CHECK(runVsmStep(makeVsmSceneBytes(300u, {}, removeTower, visGround), false, nullptr, f2));
            CHECK(f2.Stats[0] > 0u);
            CHECK(f2.Stats[2] > 0u && f2.Stats[2] < f2.Stats[0]);
            CHECK(f2.Vis[0] == 1.0f && f2.Vis[1] == 1.0f);
            CHECK(f2.Vis[2] == 1.0f && f2.Vis[3] == 1.0f && f2.Vis[4] == 1.0f && f2.Vis[5] == 1.0f);

            // Frame 3: rigid entity Pose A at (-4, 2, -5) casts dynamic shadow at (-4, 0, -7) with zero static redraw.
            const auto poseA = makeRigidDesc(-4.0f, 2.0f, -5.0f);
            VsmStepResult f3{};
            CHECK(runVsmStep(makeVsmSceneBytes(300u, {}, {}, visGround), false, &poseA, f3));
            CHECK(f3.Stats[2] == 0u);
            CHECK(f3.Stats[3] > 0u);
            CHECK(f3.Vis[6] == 0.0f && f3.Vis[7] == 1.0f && f3.Vis[8] == 0.0f && f3.Vis[9] == 1.0f);
            CHECK(f3.Vis[0] == 1.0f && f3.Vis[1] == 1.0f && f3.Vis[2] == 1.0f && f3.Vis[5] == 1.0f);

            // Frame 4: translate rigid entity to Pose B at (+4, 2, -5) -> shadow moves cleanly, zero static redraw.
            const auto poseB = makeRigidDesc(4.0f, 2.0f, -5.0f);
            VsmStepResult f4{};
            CHECK(runVsmStep(makeVsmSceneBytes(300u, {}, {}, visGround), false, &poseB, f4));
            CHECK(f4.Stats[2] == 0u);
            CHECK(f4.Stats[3] > 0u);
            CHECK(f4.Vis[6] == 1.0f && f4.Vis[7] == 0.0f && f4.Vis[8] == 1.0f && f4.Vis[9] == 0.0f);
            CHECK(f4.Vis[0] == 1.0f && f4.Vis[1] == 1.0f && f4.Vis[2] == 1.0f && f4.Vis[5] == 1.0f);

            std::printf("world_depth_test: %s Suite7 VSM stats F0=(%u,%u,%u,%u) F1=(%u,%u,%u,%u) F2=(%u,%u,%u,%u) F3=(%u,%u,%u,%u) F4=(%u,%u,%u,%u)\n",
                        backendName,
                        f0.Stats[0], f0.Stats[1], f0.Stats[2], f0.Stats[3],
                        f1.Stats[0], f1.Stats[1], f1.Stats[2], f1.Stats[3],
                        f2.Stats[0], f2.Stats[1], f2.Stats[2], f2.Stats[3],
                        f3.Stats[0], f3.Stats[1], f3.Stats[2], f3.Stats[3],
                        f4.Stats[0], f4.Stats[1], f4.Stats[2], f4.Stats[3]);

            // Suite 7b: Static CUTOUT terrain + dynamic CUTOUT rigid over 2 steady frames
            // (verifies alpha discard parity and persistent Import stability on frame 2).
            {
                constexpr uint32_t kCutDim = 16u;
                std::vector<uint8_t> cutoutPixels(size_t{kCutDim} * kCutDim * 4u, 255u);
                for (uint32_t y = 0u; y < kCutDim; ++y) {
                    for (uint32_t x = kCutDim / 2u; x < kCutDim; ++x) {
                        cutoutPixels[(size_t{y} * kCutDim + x) * 4u + 3u] = 0u;
                    }
                }
                luciora_gpu_texture cutoutTex{};
                cutoutTex.Owner = h->FakeOwner;
                cutoutTex.Live = true;
                cutoutTex.Flags = 0u;
                cutoutTex.Desc = {
                    .Dim = radray::gpu::TextureDimension::Dim2D,
                    .Width = kCutDim,
                    .Height = kCutDim,
                    .ArrayLayers = 1u,
                    .MipLevels = 1u,
                    .Format = radray::gpu::TextureFormat::RGBA8_UNORM,
                    .Usage = radray::gpu::TextureUse::Resource | radray::gpu::TextureUse::CopyDestination};
                cutoutTex.Texture = radray::GpuTexture::Create(device, cutoutTex.Desc).Release();
                CHECK(cutoutTex.Texture);

                std::vector<uint8_t> cutPageBytes;
                luciora_terrain_section_desc cGroundW{}, cGroundE{}, cTowerCutout{};
                CHECK(AppendSectionToHeap(cutPageBytes, 1u, {-16, 0, -16}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          {&qGroundW, 1u}, 1u, cGroundW));
                CHECK(AppendSectionToHeap(cutPageBytes, 2u, {0, 0, -16}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          {&qGroundE, 1u}, 1u, cGroundE));
                CHECK(AppendSectionToHeap(cutPageBytes, 3u, {-8, 0, 4}, LUCIORA_CUTOUT,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          {&qTower, 1u}, 1u, cTowerCutout));
                luciora_gpu_buffer cutPageBuf{};
                cutPageBuf.Owner = h->FakeOwner;
                cutPageBuf.Live = true;
                cutPageBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
                cutPageBuf.Size = std::max<uint64_t>(256u, (cutPageBytes.size() + 15u) & ~uint64_t{15u});
                cutPageBuf.Gpu = radray::GpuBuffer::Create(
                                     device,
                                     {.Size = cutPageBuf.Size,
                                      .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                                     .Release();
                CHECK(cutPageBuf.Gpu);

                const std::array<shaders::TitanVsmProbePoint, 4> cutProbes{{
                    {-0.5f, 0.0f, -4.0f, 0.0f},  // 0: static cutout left (opaque -> shadowed)
                    {0.5f, 0.0f, -4.0f, 0.0f},   // 1: static cutout right (alpha=0 -> lit)
                    {-4.5f, 0.0f, -7.0f, 0.0f},  // 2: dynamic cutout left (opaque -> shadowed)
                    {-3.5f, 0.0f, -7.0f, 0.0f},  // 3: dynamic cutout right (alpha=0 -> lit)
                }};
                auto rbCutProbes = makeRb(cutProbes.size() * sizeof(float));
                CHECK(rbCutProbes);

                auto makeCutSceneBytes = [&](uint64_t epoch,
                                             std::span<const luciora_terrain_section_desc> updates,
                                             std::span<const uint32_t> visible) {
                    luciora_world_view_desc view = MakeBaseView();
                    view.camera_block[0] = 0;
                    view.camera_block[1] = 0;
                    view.camera_block[2] = 0;
                    view.camera_fraction[0] = 0.0f;
                    view.camera_fraction[1] = 1.5f;
                    view.camera_fraction[2] = 0.0f;

                    WorldFrameContext ctx{};
                    ctx.Block = &cutoutTex;
                    ctx.Lightmap = &h->LightTex;
                    ctx.MainDepth = &h->DepthTex;
                    ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                    ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                    ctx.AtlasSamplerFormat = 0u;
                    ctx.AtlasSampling = {0u, 1u, std::numeric_limits<float>::max(), 1u};

                    std::vector<radray::byte> corePayload;
                    AppendPod(corePayload, view);
                    Pad8(corePayload);
                    AppendPod(corePayload, ctx);

                    struct ResEntry {
                        uint64_t Id;
                        luciora_gpu_buffer* Buf;
                    };
                    std::vector<radray::byte> resPayload;
                    AppendPod(resPayload, ResEntry{1u, &cutPageBuf});

                    const uint32_t updatedBytes = static_cast<uint32_t>(updates.size() * sizeof(luciora_terrain_section_desc));
                    const uint32_t visibleBytes = static_cast<uint32_t>(visible.size() * sizeof(uint32_t));
                    const uint32_t zero = 0u;
                    std::vector<radray::byte> deltaPayload;
                    AppendPod(deltaPayload, updatedBytes);
                    AppendPod(deltaPayload, visibleBytes);
                    AppendPod(deltaPayload, zero);
                    AppendPod(deltaPayload, zero);
                    if (updatedBytes) AppendBytes(deltaPayload, updates.data(), updatedBytes);
                    if (visibleBytes) AppendBytes(deltaPayload, visible.data(), visibleBytes);

                    luciora_environment_desc envDesc{};
                    envDesc.struct_size = sizeof(envDesc);
                    envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                    const float invSqrt2 = 0.70710678f;
                    envDesc.sun_direction[0] = 0.0f;
                    envDesc.sun_direction[1] = invSqrt2;
                    envDesc.sun_direction[2] = invSqrt2;
                    envDesc.has_temporal_history = 1u;
                    std::vector<radray::byte> envPayload;
                    AppendPod(envPayload, envDesc);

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
                    appendChunk(4u, envPayload);

                    struct SceneEnvelope {
                        uint32_t Op, TotalSize;
                        uint64_t Epoch;
                        uint32_t Options, ChunkCount;
                        int64_t Now, Fade;
                    } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, 0u, 4u, 1000, 0};
                    std::vector<radray::byte> out;
                    AppendPod(out, env);
                    out.insert(out.end(), sceneBody.begin(), sceneBody.end());
                    return out;
                };

                TitanVsm cutVsm;
                VisibleScene cutScene;
                radray::IntrusivePtr<radray::GpuBuffer> cutIdxResident;
                uint64_t cutIdxUploaded = 0u;
                const auto cutPose = makeRigidDesc(-4.0f, 2.0f, -5.0f);
                const luciora_terrain_section_desc cutSecs[]{cGroundW, cGroundE, cTowerCutout};

                auto runCutStep = [&](const std::vector<radray::byte>& sceneBytes,
                                      bool uploadGeometry,
                                      std::span<const uint8_t> uploadCutoutBytes,
                                      std::array<uint32_t, 4>& outStats,
                                      std::array<float, 4>& outVis) -> bool {
                    struct CutState {
                        TestHarness* Harness{};
                        TitanVsm* Vsm{};
                        VisibleScene* Scene{};
                        WorldRenderer World{};
                        radray::IntrusivePtr<radray::GpuBuffer>* IdxResident{};
                        uint64_t* IdxUploaded{};
                        std::span<const radray::byte> SceneBytes;
                        std::span<const uint8_t> PageBytes;
                        std::span<const uint8_t> CutoutPixels;
                        luciora_gpu_buffer* PageBuf{};
                        luciora_gpu_texture* CutoutTex{};
                        radray::GpuBuffer* RigidMeshBuf{};
                        uint64_t RigidMeshBytes{};
                        luciora_rigid_instance_desc RigidInst{};
                        std::span<const shaders::TitanVsmProbePoint> Probes;
                        bool UploadGeometry{};
                        bool Active{};
                        radray::gpu::Buffer* RbStats{};
                        radray::gpu::Buffer* RbProbes{};
                    } cst{
                        h.get(), &cutVsm, &cutScene, {}, &cutIdxResident, &cutIdxUploaded, sceneBytes, cutPageBytes, uploadCutoutBytes, &cutPageBuf, &cutoutTex, rigidMeshBuf.Get(), sizeof(rigidVerts), cutPose, cutProbes, uploadGeometry, false, rbStats.get(), rbCutProbes.get()};

                    TestFramePipeline::RunParams rp{};
                    rp.HookData = &cst;
                    rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                        auto* st = static_cast<CutState*>(ud);
                        auto& memory = slot.GetMemoryResource();
                        auto& luisa = st->Harness->Pipeline->Luisa();
                        auto& dev = st->Harness->DeviceCtx->GetDevice();

                        FrameTextureImports imports{graph, slot, luisa.Caps()};
                        if (st->UploadGeometry) {
                            const auto pageHandle = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                            graph.UploadBuffer(pageHandle, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));
                            graph.MarkOutput(pageHandle);
                        }
                        if (!st->CutoutPixels.empty()) {
                            // Match production upload path: mark texture initialized/mutated in FrameTextureImports
                            // so subsequent Import(tex) calls never overwrite uploaded texels and bump write version.
                            const auto texHandle = imports.Import(st->CutoutTex, true);
                            graph.UploadTexture(texHandle, {0u, 0u, 0u, 0u, kCutDim, kCutDim},
                                                radray::RDGTextureUploadSource::BorrowedBytes(std::as_bytes(st->CutoutPixels)));
                            graph.MarkOutput(texHandle);
                        }

                        auto& world = st->World;
                        if (!world.Capture(memory, st->SceneBytes, *st->Scene, st->Harness->FakeOwner, luisa)) return false;
                        world.RequireQuads(64u);
                        if (!world.ImportIndices(graph, dev, *st->IdxResident, *st->IdxUploaded)) return false;
                        if (!world.UploadBindless(graph)) return false;

                        std::pmr::vector<VisibleLayer> groundLayers(&memory);
                        for (const auto& l : world.Layers()) groundLayers.push_back(l);
                        std::pmr::vector<shaders::TitanClusterInstanceData> groundClusters(&memory);
                        if (!world.PackResidentClusters(memory, groundLayers, false, groundClusters) || groundClusters.empty()) {
                            return false;
                        }
                        auto groundArray = FrameArray<shaders::TitanClusterInstanceData>(memory, groundClusters.size());
                        std::copy(groundClusters.begin(), groundClusters.end(), groundArray.begin());
                        const auto groundBuf = graph.CreateDynamicBuffer(
                            {.MaxSize = groundArray.size_bytes(),
                             .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                             .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(groundArray)));

                        using radray::gpu::TextureDimension;
                        using radray::gpu::TextureFormat;
                        using radray::gpu::TextureUse;
                        const auto mainDepth = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                                    .Width = kWidth,
                                                                    .Height = kHeight,
                                                                    .DepthOrArraySize = 1u,
                                                                    .MipLevels = 1u,
                                                                    .SampleCount = 1u,
                                                                    .Format = TextureFormat::D32_FLOAT,
                                                                    .Usage = TextureUse::DepthStencilWrite | TextureUse::Resource});
                        graph.AddClearDepthStencil(mainDepth, {0.0f, 0u}, true, false);

                        auto depthProg = luisa.Acquire(shaders::TitanDepthShaderDesc());
                        auto probeProg = luisa.Acquire(shaders::TitanVsmProbeShaderDesc());
                        if (!depthProg || !probeProg) return false;
                        {
                            shaders::TitanVisBufferParams vp{};
                            const auto& v = world.View();
                            std::copy_n(v.projection, 16u, vp.Projection);
                            std::copy_n(v.view_rotation, 16u, vp.Rotation);
                            std::copy_n(v.camera_block, 3u, vp.Camera);
                            std::copy_n(v.camera_fraction, 3u, vp.Fraction);
                            struct DepthPassData {
                                WorldRenderer* World{};
                                LuisaRasterProgram<shaders::TitanDepthSignature> Prog;
                                LuisaGlobalAllocation Globals;
                                radray::RDGBufferHandle Clusters;
                                radray::RDGBufferHandle Indices;
                                uint32_t Count{};
                                shaders::TitanVisBufferParams Params{};
                                radray::gpu::GraphicsPipelineState* Pso{};
                                LuisaPreparedBinding Prepared{};
                                radray::gpu::IndexBufferView IndexView{};
                                radray::gpu::VertexBufferBinding Vbv{};
                            };
                            const auto globals = AllocateLuisaGlobalBuffer(graph, *depthProg.Object(), 1u);
                            auto pass = graph.AddRasterPass(
                                "Suite7b.GroundDepth",
                                DepthPassData{&world, depthProg, globals, groundBuf, world.Indices(),
                                              static_cast<uint32_t>(groundClusters.size()), vp},
                                +[](radray::RDGRasterPassBuilder& builder, DepthPassData& d) {
                                    using radray::gpu::BufferSyncState;
                                    builder.ReadBuffer(d.Clusters, BufferSyncState::Vertex());
                                    builder.ReadBuffer(d.Indices, BufferSyncState::Index());
                                    if (d.Globals.IsValid()) builder.ReadBuffer(d.Globals.Buffer, BufferSyncState::ShaderRead());
                                    if (d.World->BindlessSlotTable().IsValid()) builder.ReadBuffer(d.World->BindlessSlotTable(), BufferSyncState::ShaderRead());
                                    if (d.World->BindlessBufferMeta().IsValid()) builder.ReadBuffer(d.World->BindlessBufferMeta(), BufferSyncState::ShaderRead());
                                    for (const auto& ph : d.World->TerrainPageHandles()) builder.ReadBuffer(ph, BufferSyncState::ShaderRead());
                                },
                                +[](const DepthPassData& d, radray::RDGRasterPassContext& c) noexcept {
                                    auto& enc = c.GetEncoder();
                                    enc.SetViewport({0.0f, 0.0f, float(kWidth), float(kHeight), 0.0f, 1.0f});
                                    enc.SetScissor({0, 0, kWidth, kHeight});
                                    enc.BindGraphicsPipelineState(d.Pso);
                                    if (!BindPreparedLuisa(enc, d.Prepared)) return false;
                                    enc.BindIndexBuffer(d.IndexView);
                                    enc.BindVertexBuffers({&d.Vbv, 1u});
                                    enc.DrawIndexed(6u, d.Count, 0u, 0, 0u);
                                    return enc.IsValid();
                                },
                                +[](DepthPassData& d, radray::RDGPrepareContext& c) noexcept {
                                    LuisaGraphicsKey key{};
                                    key.Primitive.Cull = radray::gpu::CullMode::None;
                                    key.DepthStencil = radray::gpu::DepthStencilState{
                                        .Format = TextureFormat::D32_FLOAT,
                                        .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                                    key.DepthStencil->DepthTestEnable = true;
                                    key.DepthStencil->DepthWriteEnable = true;
                                    ManagedTerrain::MakeClusterVertexInput(
                                        key.VertexLayouts, key.VertexAttributes, ManagedTerrain::ClusterVertexInputMode::Depth);
                                    d.Pso = d.Prog.Graphics(key);
                                    if (!d.Pso) return false;
                                    auto* heapSet = d.World->PrepareBindlessHeap(c, d.Prog.Object()->BindlessBufferLayout());
                                    if (!heapSet) return false;
                                    const LuisaBindlessInput pages{
                                        .SlotTable = d.World->BindlessSlotTable(),
                                        .BufferMetadata = d.World->BindlessBufferMeta(),
                                        .SlotCount = d.World->TerrainPageCount(),
                                        .BufferHeapSet = heapSet};
                                    if (!PrepareLuisaBinding(c, BindLuisaArgs(d.Prog, d.Params, pages), d.Globals, 0u, d.Prepared)) {
                                        return false;
                                    }
                                    d.IndexView = FrameIndexView(c.ResolveBuffer(d.Indices));
                                    d.Vbv = {0u, FrameVertexView(c.ResolveBuffer(d.Clusters))};
                                    return true;
                                });
                            pass.SetRenderArea({0, 0, kWidth, kHeight});
                            pass.SetDepthStencil(mainDepth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                                 radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                                                 radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0.0f, 0u});
                        }

                        const luciora_rigid_instance_desc instCopy = st->RigidInst;
                        const auto instancesBuf = graph.CreateDynamicBuffer(
                            {.MaxSize = sizeof(instCopy),
                             .Usage = radray::gpu::BufferUse::Resource,
                             .Alignment = 16u},
                            radray::RDGUploadSource::Generated(
                                sizeof(instCopy), instCopy,
                                +[](const luciora_rigid_instance_desc& val, radray::RDGUploadWriteContext& ctx) noexcept {
                                    if (ctx.Bytes.size() != sizeof(val)) return false;
                                    std::memcpy(ctx.Bytes.data(), &val, sizeof(val));
                                    return true;
                                }));
                        const std::array<TitanVsmRigidInput, 1> rigidInputs{{{.Mesh = st->RigidMeshBuf,
                                                                              .MeshOffset = 0u,
                                                                              .MeshBytes = st->RigidMeshBytes,
                                                                              .InstanceOffset = 0u,
                                                                              .InstanceBytes = sizeof(instCopy),
                                                                              .IndexCount = 6u,
                                                                              .InstanceCount = 1u,
                                                                              .Albedo = st->CutoutTex,
                                                                              .AlbedoSampling = {0u, 1u, 0.0f, 1u},
                                                                              .Cutout = true,
                                                                              .LinearFilter = false,
                                                                              .AlphaCutoff = 0.5f}}};

                        WorldGraph wg{graph, imports, luisa, instancesBuf, {}, {}, {}, nullptr};
                        CompiledWorldFrame frame{};
                        frame.Scene = &world;
                        TitanVsmOutputs vsmOut{};
                        if (!st->Vsm->BuildForRigids(
                                wg, frame, rigidInputs, mainDepth, kWidth, kHeight,
                                TitanVsmSettings{.CascadeCount = 4u, .AllowReadback = true},
                                vsmOut)) {
                            return false;
                        }
                        st->Active = vsmOut.Active;
                        if (!vsmOut.Active) return false;
                        st->Vsm->CommitState();

                        const auto probePointsBuf = graph.CreateDynamicBuffer(
                            {.MaxSize = st->Probes.size_bytes(),
                             .Usage = radray::gpu::BufferUse::Resource,
                             .Alignment = sizeof(shaders::TitanVsmProbePoint)},
                            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->Probes)));
                        const auto probeOutBuf = graph.CreateBuffer({.Size = st->Probes.size() * sizeof(float),
                                                                     .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::UnorderedAccess | radray::gpu::BufferUse::CopySource});
                        const radray::RDGTextureViewDescriptor depthSrv{
                            .Dim = TextureDimension::Dim2D,
                            .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = radray::gpu::TextureAspect::Depth},
                            .Usage = radray::gpu::TextureViewUsage::Resource};
                        const shaders::TitanVsmProbeParams pp{static_cast<uint32_t>(st->Probes.size()), 0.0004f, {0u, 0u}};
                        if (!AddLuisaComputePass(
                                graph,
                                "Suite7b.VsmProbe",
                                BindLuisaArgs(
                                    probeProg, vsmOut.Params, pp,
                                    LuisaBufferInput{.Buffer = probePointsBuf},
                                    LuisaBufferInput{.Buffer = vsmOut.PageTable},
                                    LuisaTextureInput{.Texture = vsmOut.StaticAtlas, .View = depthSrv},
                                    LuisaTextureInput{.Texture = vsmOut.DynamicAtlas, .View = depthSrv},
                                    LuisaBufferInput{.Buffer = probeOutBuf}),
                                static_cast<uint32_t>(st->Probes.size()), 1u, 1u)) {
                            return false;
                        }
                        auto copyBuf = [&](radray::RDGBufferHandle src, radray::gpu::Buffer* dstBuf, uint64_t bytes) {
                            const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                            struct Cpy {
                                radray::RDGBufferHandle Src, Dst;
                                uint64_t Bytes;
                            };
                            auto p = graph.AddCopyPass(
                                "Suite7b.CopyBuf", Cpy{src, dst, bytes},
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
                        copyBuf(vsmOut.StatsBuffer, st->RbStats, kStatsBytes);
                        copyBuf(probeOutBuf, st->RbProbes, st->Probes.size() * sizeof(float));
                        return true;
                    };

                    h->Scheduler->BeginFrame();
                    h->Pipeline->Active = &rp;
                    const auto run = h->Scheduler->RunFrame();
                    h->Scheduler->WaitIdle();
                    h->Pipeline->Active = nullptr;
                    CHECK(run != radray::FrameRunResult::DeviceLost && rp.Ok && cst.Active);
                    CHECK(rbStats->InvalidateMappedRange({0u, kStatsBytes}));
                    std::memcpy(outStats.data(), rbStats->GetMappedData().Get(), sizeof(outStats));
                    CHECK(rbCutProbes->InvalidateMappedRange({0u, sizeof(outVis)}));
                    std::memcpy(outVis.data(), rbCutProbes->GetMappedData().Get(), sizeof(outVis));
                    return true;
                };

                std::array<uint32_t, 4> c0Stats{}, c1Stats{}, c2Stats{}, c3Stats{};
                std::array<float, 4> c0Vis{}, c1Vis{}, c2Vis{}, c3Vis{};
                CHECK(runCutStep(makeCutSceneBytes(400u, cutSecs, visGround), true, cutoutPixels, c0Stats, c0Vis));
                CHECK(c0Stats[0] > 0u && c0Stats[2] == c0Stats[0] && c0Stats[3] > 0u);
                CHECK(c0Vis[0] == 0.0f && c0Vis[1] == 1.0f && c0Vis[2] == 0.0f && c0Vis[3] == 1.0f);

                // Frame 2 steady state (no uploads, zero static redraw, persistent Import stays valid).
                CHECK(runCutStep(makeCutSceneBytes(400u, {}, visGround), false, {}, c1Stats, c1Vis));
                CHECK(c1Stats[2] == 0u && c1Stats[1] == c1Stats[0] && c1Stats[3] > 0u);
                CHECK(c1Vis == c0Vis);

                // Frame 3: swap left/right alpha of cutoutTex in-place with identical epoch, camera, light, and sections.
                // Only resident static pages tagged kTitanVsmPageHasCutout invalidate, while pure-SOLID pages stay cached.
                std::vector<uint8_t> flippedCutoutPixels(size_t{kCutDim} * kCutDim * 4u, 255u);
                for (uint32_t y = 0u; y < kCutDim; ++y) {
                    for (uint32_t x = 0u; x < kCutDim / 2u; ++x) {
                        flippedCutoutPixels[(size_t{y} * kCutDim + x) * 4u + 3u] = 0u;
                    }
                }
                CHECK(runCutStep(makeCutSceneBytes(400u, {}, visGround), false, flippedCutoutPixels, c2Stats, c2Vis));
                CHECK(c2Stats[2] > 0u && c2Stats[2] < c2Stats[0] && c2Stats[3] > 0u);
                CHECK(c2Vis[0] == 1.0f && c2Vis[1] == 0.0f && c2Vis[2] == 1.0f && c2Vis[3] == 0.0f);

                // Frame 4: steady state after in-place cutout update -> 100% static cache hit resumes.
                CHECK(runCutStep(makeCutSceneBytes(400u, {}, visGround), false, {}, c3Stats, c3Vis));
                CHECK(c3Stats[2] == 0u && c3Stats[1] == c3Stats[0] && c3Stats[3] > 0u);
                CHECK(c3Vis == c2Vis);
                std::printf("world_depth_test: %s Suite7b cutout VSM stats C0=(%u,%u,%u,%u) C1=(%u,%u,%u,%u) C2=(%u,%u,%u,%u) C3=(%u,%u,%u,%u)\n",
                            backendName,
                            c0Stats[0], c0Stats[1], c0Stats[2], c0Stats[3],
                            c1Stats[0], c1Stats[1], c1Stats[2], c1Stats[3],
                            c2Stats[0], c2Stats[1], c2Stats[2], c2Stats[3],
                            c3Stats[0], c3Stats[1], c3Stats[2], c3Stats[3]);

                // 7b-mip: SOLID -> CUTOUT -> TRANSLUCENT terrain anchors where TRANSLUCENT keeps base_mip=0
                // while CUTOUT switches base_mip from 0 (right half transparent) to 1 (all opaque in AtlasTex).
                luciora_terrain_section_desc cTransAnchor{};
                CHECK(AppendSectionToHeap(cutPageBytes, 4u, {0, 0, -16}, LUCIORA_TRANSLUCENT,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          {&qGroundE, 1u}, 1u, cTransAnchor));
                cTransAnchor.layers[0].index_resource_id = 2u;
                cTransAnchor.layers[0].index_byte_offset = 0u;
                cTransAnchor.layers[0].index_byte_size = 24u;
                luciora_gpu_buffer mipCutPageBuf{};
                mipCutPageBuf.Owner = h->FakeOwner;
                mipCutPageBuf.Live = true;
                mipCutPageBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
                mipCutPageBuf.Size = std::max<uint64_t>(256u, (cutPageBytes.size() + 15u) & ~uint64_t{15u});
                mipCutPageBuf.Gpu = radray::GpuBuffer::Create(
                                        device,
                                        {.Size = mipCutPageBuf.Size,
                                         .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                                        .Release();
                CHECK(mipCutPageBuf.Gpu);
                luciora_gpu_buffer transIdxBuf{};
                transIdxBuf.Owner = h->FakeOwner;
                transIdxBuf.Live = true;
                transIdxBuf.Usage = LUCIORA_GPU_BUFFER_INDEX | LUCIORA_GPU_BUFFER_COPY_DST;
                transIdxBuf.Size = 24u;
                transIdxBuf.Gpu = radray::GpuBuffer::Create(
                                      device,
                                      {.Size = transIdxBuf.Size,
                                       .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::CopyDestination})
                                      .Release();
                CHECK(transIdxBuf.Gpu);

                auto makeOrderedCutSceneBytes = [&](uint64_t epoch,
                                                    std::span<const luciora_terrain_section_desc> updates,
                                                    std::span<const uint32_t> visible) {
                    luciora_world_view_desc view = MakeBaseView();
                    view.camera_fraction[1] = 1.5f;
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
                    AppendPod(resPayload, ResEntry{1u, &mipCutPageBuf});
                    AppendPod(resPayload, ResEntry{2u, &transIdxBuf});

                    const uint32_t updatedBytes = static_cast<uint32_t>(updates.size() * sizeof(luciora_terrain_section_desc));
                    const uint32_t visibleBytes = static_cast<uint32_t>(visible.size() * sizeof(uint32_t));
                    const uint32_t zero = 0u;
                    std::vector<radray::byte> deltaPayload;
                    AppendPod(deltaPayload, updatedBytes);
                    AppendPod(deltaPayload, visibleBytes);
                    AppendPod(deltaPayload, zero);
                    AppendPod(deltaPayload, zero);
                    if (updatedBytes) AppendBytes(deltaPayload, updates.data(), updatedBytes);
                    if (visibleBytes) AppendBytes(deltaPayload, visible.data(), visibleBytes);

                    luciora_environment_desc envDesc{};
                    envDesc.struct_size = sizeof(envDesc);
                    envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                    const float invSqrt2 = 0.70710678f;
                    envDesc.sun_direction[1] = invSqrt2;
                    envDesc.sun_direction[2] = invSqrt2;
                    envDesc.has_temporal_history = 1u;
                    std::vector<radray::byte> envPayload;
                    AppendPod(envPayload, envDesc);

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
                    appendChunk(4u, envPayload);

                    struct SceneEnvelope {
                        uint32_t Op, TotalSize;
                        uint64_t Epoch;
                        uint32_t Options, ChunkCount;
                        int64_t Now, Fade;
                    } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, 512u, 4u, 1000, 0};
                    std::vector<radray::byte> out;
                    AppendPod(out, env);
                    out.insert(out.end(), sceneBody.begin(), sceneBody.end());
                    return out;
                };

                TitanVsm mipCutVsm;
                VisibleScene mipCutScene;
                radray::IntrusivePtr<radray::GpuBuffer> mipCutIdxResident;
                uint64_t mipCutIdxUploaded = 0u;
                const luciora_terrain_section_desc mipCutSecs[]{cGroundW, cGroundE, cTowerCutout, cTransAnchor};
                const uint32_t visOrderedGround[]{1u, 2u, 4u};

                auto runOrderedMipCutStep = [&](const std::vector<radray::byte>& sceneBytes,
                                                bool uploadPage,
                                                uint32_t cutoutBaseMip,
                                                std::array<uint32_t, 4>& outStats,
                                                std::array<float, 4>& outVis) -> bool {
                    struct MipCutState {
                        TestHarness* Harness{};
                        TitanVsm* Vsm{};
                        VisibleScene* Scene{};
                        WorldRenderer World{};
                        radray::IntrusivePtr<radray::GpuBuffer>* IdxResident{};
                        uint64_t* IdxUploaded{};
                        std::span<const radray::byte> SceneBytes;
                        std::span<const uint8_t> PageBytes;
                        luciora_gpu_buffer* PageBuf{};
                        luciora_gpu_buffer* TransIdxBuf{};
                        std::span<const shaders::TitanVsmProbePoint> Probes;
                        uint32_t CutoutBaseMip{};
                        bool UploadPage{};
                        bool Active{};
                        radray::gpu::Buffer* RbStats{};
                        radray::gpu::Buffer* RbProbes{};
                    } mst{h.get(), &mipCutVsm, &mipCutScene, {}, &mipCutIdxResident, &mipCutIdxUploaded, sceneBytes, cutPageBytes, &mipCutPageBuf, &transIdxBuf, cutProbes, cutoutBaseMip, uploadPage, false, rbStats.get(), rbCutProbes.get()};

                    TestFramePipeline::RunParams rp{};
                    rp.HookData = &mst;
                    rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                        auto* st = static_cast<MipCutState*>(ud);
                        auto& memory = slot.GetMemoryResource();
                        auto& luisa = st->Harness->Pipeline->Luisa();
                        auto& dev = st->Harness->DeviceCtx->GetDevice();
                        if (st->UploadPage) {
                            const auto ph = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                            graph.UploadBuffer(ph, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));
                            graph.MarkOutput(ph);
                            static constexpr std::array<uint32_t, 6> kQuadIdx{0u, 1u, 2u, 2u, 3u, 0u};
                            const auto ih = graph.ImportPersistentOwned(st->TransIdxBuf->Gpu);
                            graph.UploadBuffer(ih, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(std::span{kQuadIdx})));
                            graph.MarkOutput(ih);
                        }
                        auto& world = st->World;
                        if (!world.Capture(memory, st->SceneBytes, *st->Scene, st->Harness->FakeOwner, luisa)) return false;

                        const std::array<radray::gpu::TextureFormat, 1> kColorFmt{radray::gpu::TextureFormat::RGBA8_UNORM};
                        const RasterPassTargets targets{kColorFmt, kWidth, kHeight, nullptr};
                        auto recordLayer = [&](uint32_t layerOneBased, uint32_t baseMip) {
                            WorldDraw mark{};
                            mark.Opcode = 27u;
                            mark.Size = sizeof(WorldDraw);
                            mark.Domain = LUCIORA_WORLD_LIT;
                            mark.Layer = layerOneBased;
                            mark.Atlas = 0u;
                            mark.Light = 1u;
                            mark.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                            mark.Semantic = static_cast<uint32_t>(SemanticKind::ManagedTerrain);
                            mark.Sky = mark.Clouds = mark.CloudsDepth = mark.Water = mark.Overlay = UINT32_MAX;

                            std::vector<radray::byte> drawBytes;
                            wire::Draw d{};
                            d.Opcode = 14u;
                            d.Size = sizeof(wire::Draw) + 2u * sizeof(wire::Binding);
                            d.Kind = 3u;
                            d.Count = 1u;
                            d.Instances = 1u;
                            d.Scissor = {0, 0, kWidth, kHeight};
                            d.Bindings = 2u;
                            AppendPod(drawBytes, d);

                            wire::Binding bAtlas{};
                            bAtlas.Resource = reinterpret_cast<uint64_t>(&st->Harness->AtlasTex);
                            bAtlas.Kind = 5u;
                            bAtlas.Format = 28u;
                            bAtlas.Slot = 0u;
                            bAtlas.Routing = 0u;
                            bAtlas.Sampling = {baseMip, kAtlasMips - baseMip, 1000.0f, 4u};
                            AppendPod(drawBytes, bAtlas);

                            wire::Binding bLight{};
                            bLight.Resource = reinterpret_cast<uint64_t>(&st->Harness->LightTex);
                            bLight.Kind = 5u;
                            bLight.Format = 12u;
                            bLight.Slot = 1u;
                            bLight.Routing = 0u;
                            bLight.Sampling = {0u, 1u, 0.0f, 1u};
                            AppendPod(drawBytes, bLight);

                            ManagedTerrain* outPass = nullptr;
                            return world.Terrain(memory, mark, drawBytes, st->Harness->FakeOwner, targets, {0, 0, kWidth, kHeight}, outPass);
                        };
                        // Submit SOLID (base_mip=0), CUTOUT (base_mip=CutoutBaseMip), then TRANSLUCENT (base_mip=0).
                        if (!recordLayer(1u, 0u) || !recordLayer(2u, st->CutoutBaseMip) || !recordLayer(3u, 0u) || !world.Complete()) {
                            return false;
                        }
                        if (world.LayerAtlasState(LUCIORA_CUTOUT).Sampling.base_mip != st->CutoutBaseMip) {
                            return false;
                        }

                        world.RequireQuads(1u);
                        if (!world.ImportIndices(graph, dev, *st->IdxResident, *st->IdxUploaded)) return false;
                        if (!world.UploadBindless(graph)) return false;

                        std::pmr::vector<VisibleLayer> groundLayers(&memory);
                        for (const auto& l : world.Layers()) {
                            if (l.Layer && l.Layer->layer == LUCIORA_SOLID) groundLayers.push_back(l);
                        }
                        std::pmr::vector<shaders::TitanClusterInstanceData> groundClusters(&memory);
                        if (!world.PackResidentClusters(memory, groundLayers, false, groundClusters) || groundClusters.empty()) {
                            return false;
                        }
                        auto groundArray = FrameArray<shaders::TitanClusterInstanceData>(memory, groundClusters.size());
                        std::copy(groundClusters.begin(), groundClusters.end(), groundArray.begin());
                        const auto groundBuf = graph.CreateDynamicBuffer(
                            {.MaxSize = groundArray.size_bytes(),
                             .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                             .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(groundArray)));

                        using radray::gpu::TextureDimension;
                        using radray::gpu::TextureFormat;
                        using radray::gpu::TextureUse;
                        const auto mainDepth = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                                    .Width = kWidth,
                                                                    .Height = kHeight,
                                                                    .DepthOrArraySize = 1u,
                                                                    .MipLevels = 1u,
                                                                    .SampleCount = 1u,
                                                                    .Format = TextureFormat::D32_FLOAT,
                                                                    .Usage = TextureUse::DepthStencilWrite | TextureUse::Resource});
                        graph.AddClearDepthStencil(mainDepth, {0.0f, 0u}, true, false);
                        auto depthProg = luisa.Acquire(shaders::TitanDepthShaderDesc());
                        auto probeProg = luisa.Acquire(shaders::TitanVsmProbeShaderDesc());
                        if (!depthProg || !probeProg) return false;
                        {
                            shaders::TitanVisBufferParams vp{};
                            const auto& v = world.View();
                            std::copy_n(v.projection, 16u, vp.Projection);
                            std::copy_n(v.view_rotation, 16u, vp.Rotation);
                            std::copy_n(v.camera_block, 3u, vp.Camera);
                            std::copy_n(v.camera_fraction, 3u, vp.Fraction);
                            struct DepthPassData {
                                WorldRenderer* World{};
                                LuisaRasterProgram<shaders::TitanDepthSignature> Prog;
                                LuisaGlobalAllocation Globals;
                                radray::RDGBufferHandle Clusters;
                                radray::RDGBufferHandle Indices;
                                uint32_t Count{};
                                shaders::TitanVisBufferParams Params{};
                                radray::gpu::GraphicsPipelineState* Pso{};
                                LuisaPreparedBinding Prepared{};
                                radray::gpu::IndexBufferView IndexView{};
                                radray::gpu::VertexBufferBinding Vbv{};
                            };
                            const auto globals = AllocateLuisaGlobalBuffer(graph, *depthProg.Object(), 1u);
                            auto pass = graph.AddRasterPass(
                                "Suite7bMip.GroundDepth",
                                DepthPassData{&world, depthProg, globals, groundBuf, world.Indices(),
                                              static_cast<uint32_t>(groundClusters.size()), vp},
                                +[](radray::RDGRasterPassBuilder& builder, DepthPassData& d) {
                                    using radray::gpu::BufferSyncState;
                                    builder.ReadBuffer(d.Clusters, BufferSyncState::Vertex());
                                    builder.ReadBuffer(d.Indices, BufferSyncState::Index());
                                    if (d.Globals.IsValid()) builder.ReadBuffer(d.Globals.Buffer, BufferSyncState::ShaderRead());
                                    if (d.World->BindlessSlotTable().IsValid()) builder.ReadBuffer(d.World->BindlessSlotTable(), BufferSyncState::ShaderRead());
                                    if (d.World->BindlessBufferMeta().IsValid()) builder.ReadBuffer(d.World->BindlessBufferMeta(), BufferSyncState::ShaderRead());
                                    for (const auto& ph : d.World->TerrainPageHandles()) builder.ReadBuffer(ph, BufferSyncState::ShaderRead());
                                },
                                +[](const DepthPassData& d, radray::RDGRasterPassContext& c) noexcept {
                                    auto& enc = c.GetEncoder();
                                    enc.SetViewport({0.0f, 0.0f, float(kWidth), float(kHeight), 0.0f, 1.0f});
                                    enc.SetScissor({0, 0, kWidth, kHeight});
                                    enc.BindGraphicsPipelineState(d.Pso);
                                    if (!BindPreparedLuisa(enc, d.Prepared)) return false;
                                    enc.BindIndexBuffer(d.IndexView);
                                    enc.BindVertexBuffers({&d.Vbv, 1u});
                                    enc.DrawIndexed(6u, d.Count, 0u, 0, 0u);
                                    return enc.IsValid();
                                },
                                +[](DepthPassData& d, radray::RDGPrepareContext& c) noexcept {
                                    LuisaGraphicsKey key{};
                                    key.Primitive.Cull = radray::gpu::CullMode::None;
                                    key.DepthStencil = radray::gpu::DepthStencilState{
                                        .Format = TextureFormat::D32_FLOAT,
                                        .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                                    key.DepthStencil->DepthTestEnable = true;
                                    key.DepthStencil->DepthWriteEnable = true;
                                    ManagedTerrain::MakeClusterVertexInput(
                                        key.VertexLayouts, key.VertexAttributes, ManagedTerrain::ClusterVertexInputMode::Depth);
                                    d.Pso = d.Prog.Graphics(key);
                                    if (!d.Pso) return false;
                                    auto* heapSet = d.World->PrepareBindlessHeap(c, d.Prog.Object()->BindlessBufferLayout());
                                    if (!heapSet) return false;
                                    const LuisaBindlessInput pages{
                                        .SlotTable = d.World->BindlessSlotTable(),
                                        .BufferMetadata = d.World->BindlessBufferMeta(),
                                        .SlotCount = d.World->TerrainPageCount(),
                                        .BufferHeapSet = heapSet};
                                    if (!PrepareLuisaBinding(c, BindLuisaArgs(d.Prog, d.Params, pages), d.Globals, 0u, d.Prepared)) {
                                        return false;
                                    }
                                    d.IndexView = FrameIndexView(c.ResolveBuffer(d.Indices));
                                    d.Vbv = {0u, FrameVertexView(c.ResolveBuffer(d.Clusters))};
                                    return true;
                                });
                            pass.SetRenderArea({0, 0, kWidth, kHeight});
                            pass.SetDepthStencil(mainDepth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                                 radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                                                 radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0.0f, 0u});
                        }

                        FrameTextureImports imports{graph, slot, luisa.Caps()};
                        WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};
                        CompiledWorldFrame frame{};
                        frame.Scene = &world;
                        TitanVsmOutputs vsmOut{};
                        if (!st->Vsm->BuildForRigids(
                                wg, frame, {}, mainDepth, kWidth, kHeight,
                                TitanVsmSettings{.CascadeCount = 4u, .AllowReadback = true},
                                vsmOut)) {
                            return false;
                        }
                        st->Active = vsmOut.Active;
                        if (!vsmOut.Active) return false;
                        st->Vsm->CommitState();

                        const auto probePointsBuf = graph.CreateDynamicBuffer(
                            {.MaxSize = st->Probes.size_bytes(),
                             .Usage = radray::gpu::BufferUse::Resource,
                             .Alignment = sizeof(shaders::TitanVsmProbePoint)},
                            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->Probes)));
                        const auto probeOutBuf = graph.CreateBuffer({.Size = st->Probes.size() * sizeof(float),
                                                                     .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::UnorderedAccess | radray::gpu::BufferUse::CopySource});
                        const radray::RDGTextureViewDescriptor depthSrv{
                            .Dim = TextureDimension::Dim2D,
                            .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = radray::gpu::TextureAspect::Depth},
                            .Usage = radray::gpu::TextureViewUsage::Resource};
                        const shaders::TitanVsmProbeParams pp{static_cast<uint32_t>(st->Probes.size()), 0.0004f, {0u, 0u}};
                        if (!AddLuisaComputePass(
                                graph,
                                "Suite7bMip.VsmProbe",
                                BindLuisaArgs(
                                    probeProg, vsmOut.Params, pp,
                                    LuisaBufferInput{.Buffer = probePointsBuf},
                                    LuisaBufferInput{.Buffer = vsmOut.PageTable},
                                    LuisaTextureInput{.Texture = vsmOut.StaticAtlas, .View = depthSrv},
                                    LuisaTextureInput{.Texture = vsmOut.DynamicAtlas, .View = depthSrv},
                                    LuisaBufferInput{.Buffer = probeOutBuf}),
                                static_cast<uint32_t>(st->Probes.size()), 1u, 1u)) {
                            return false;
                        }
                        auto copyBuf = [&](radray::RDGBufferHandle src, radray::gpu::Buffer* dstBuf, uint64_t bytes) {
                            const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                            struct Cpy {
                                radray::RDGBufferHandle Src, Dst;
                                uint64_t Bytes;
                            };
                            auto p = graph.AddCopyPass(
                                "Suite7bMip.CopyBuf", Cpy{src, dst, bytes},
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
                        copyBuf(vsmOut.StatsBuffer, st->RbStats, kStatsBytes);
                        copyBuf(probeOutBuf, st->RbProbes, st->Probes.size() * sizeof(float));
                        return true;
                    };

                    h->Scheduler->BeginFrame();
                    h->Pipeline->Active = &rp;
                    const auto run = h->Scheduler->RunFrame();
                    h->Scheduler->WaitIdle();
                    h->Pipeline->Active = nullptr;
                    CHECK(run != radray::FrameRunResult::DeviceLost && rp.Ok && mst.Active);
                    CHECK(rbStats->InvalidateMappedRange({0u, kStatsBytes}));
                    std::memcpy(outStats.data(), rbStats->GetMappedData().Get(), sizeof(outStats));
                    CHECK(rbCutProbes->InvalidateMappedRange({0u, sizeof(outVis)}));
                    std::memcpy(outVis.data(), rbCutProbes->GetMappedData().Get(), sizeof(outVis));
                    return true;
                };

                std::array<uint32_t, 4> m0Stats{}, m1Stats{}, m2Stats{};
                std::array<float, 4> m0Vis{}, m1Vis{}, m2Vis{};
                CHECK(runOrderedMipCutStep(makeOrderedCutSceneBytes(410u, mipCutSecs, visOrderedGround), true, 0u, m0Stats, m0Vis));
                CHECK(m0Stats[2] == m0Stats[0] && m0Vis[0] == 0.0f && m0Vis[1] == 1.0f);
                // Switching CUTOUT base_mip 0 -> 1 while trailing TRANSLUCENT stays base_mip 0 MUST invalidate cutout pages and sample Mip 1 (opaque).
                CHECK(runOrderedMipCutStep(makeOrderedCutSceneBytes(410u, {}, visOrderedGround), false, 1u, m1Stats, m1Vis));
                CHECK(m1Stats[2] > 0u && m1Stats[2] < m1Stats[0] && m1Vis[0] == 0.0f && m1Vis[1] == 0.0f);
                CHECK(runOrderedMipCutStep(makeOrderedCutSceneBytes(410u, {}, visOrderedGround), false, 1u, m2Stats, m2Vis));
                CHECK(m2Stats[2] == 0u && m2Stats[1] == m2Stats[0] && m2Vis == m1Vis);
            }

            // Suite 7c: End-to-end TitanWorldPipeline::SetupGraph on an L3 pure-sky frame
            // (0 visible clusters -> invalid scene index buffer even after ImportIndices, behind-camera 360 resident cluster present).
            {
                TitanWorldPipeline titanPipe;
                VisibleScene skyScene;
                radray::IntrusivePtr<radray::GpuBuffer> skyIdxResident;
                uint64_t skyIdxUploaded = 0u;
                const auto skyBytes = makeVsmSceneBytes(500u, {&secTower, 1u}, {}, {});
                struct SkyState {
                    TestHarness* Harness{};
                    TitanWorldPipeline* Pipe{};
                    VisibleScene* Scene{};
                    WorldRenderer World{};
                    radray::IntrusivePtr<radray::GpuBuffer>* IdxResident{};
                    uint64_t* IdxUploaded{};
                    std::span<const radray::byte> SceneBytes;
                    radray::gpu::Buffer* RbStats{};
                    bool Ok{};
                } sst{h.get(), &titanPipe, &skyScene, {}, &skyIdxResident, &skyIdxUploaded, skyBytes, rbStats.get(), false};

                TestFramePipeline::RunParams rp{};
                rp.HookData = &sst;
                rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                    auto* st = static_cast<SkyState*>(ud);
                    auto& memory = slot.GetMemoryResource();
                    auto& luisa = st->Harness->Pipeline->Luisa();
                    auto& dev = st->Harness->DeviceCtx->GetDevice();
                    auto& world = st->World;
                    if (!world.Capture(memory, st->SceneBytes, *st->Scene, st->Harness->FakeOwner, luisa)) return false;
                    // Follow exact production order (FrameTapePlan::Replay calls ImportIndices before SetupGraph).
                    if (!world.ImportIndices(graph, dev, *st->IdxResident, *st->IdxUploaded)) return false;
                    // Confirm scene index buffer remains genuinely invalid on a 0-visible-quad pure-sky frame.
                    if (world.Indices().IsValid()) return false;

                    FrameTextureImports imports{graph, slot, luisa.Caps()};
                    (void)imports.Import(&st->Harness->ColorTex);
                    const uint64_t mirrorVerBefore = imports.TextureWriteVersion(st->Harness->ColorTex.Texture.Get());
                    WorldGraph wg{
                        graph, imports, luisa, {}, [](size_t, size_t) { return true; }, [](size_t, size_t) { return true; }, {}, nullptr};
                    CompiledWorldFrame frame{};
                    frame.Canvas = {
                        .Mirror = &st->Harness->ColorTex,
                        .Depth = &st->Harness->DepthTex,
                        .First = 0u,
                        .Width = kWidth,
                        .Height = kHeight,
                        .Claimable = true,
                        .ClearColor = true,
                        .ClearDepth = true,
                        .ColorClearValue = {{0.05f, 0.1f, 0.2f, 1.0f}},
                        .DepthClearValue = 0.0f};
                    frame.Scene = &world;
                    if (!st->Pipe->SetupGraph(wg, frame)) return false;
                    // Titan.DisplayResolve overwrote canvas.Mirror and MUST advance its TextureWriteVersion.
                    if (imports.TextureWriteVersion(st->Harness->ColorTex.Texture.Get()) <= mirrorVerBefore) return false;
                    const auto vsmStatsHandle = st->Pipe->Vsm().LastStatsBuffer();
                    if (!vsmStatsHandle.IsValid()) return false;
                    const auto dst = graph.ImportBuffer(st->RbStats, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                    struct Cpy {
                        radray::RDGBufferHandle Src, Dst;
                    };
                    auto p = graph.AddCopyPass(
                        "Suite7c.CopyVsmStats", Cpy{vsmStatsHandle, dst},
                        +[](const Cpy& d, radray::RDGCopyPassContext& c) noexcept {
                            const auto s = c.ResolveBuffer(d.Src);
                            const auto t = c.ResolveBuffer(d.Dst);
                            auto& cmd = c.GetCommandBuffer();
                            cmd.CopyBufferToBuffer(t.Buffer.Get(), t.Offset, s.Buffer.Get(), s.Offset, kStatsBytes);
                            return cmd.IsValid();
                        });
                    p.ReadBuffer(vsmStatsHandle).WriteBuffer(dst);
                    graph.MarkOutput(dst);
                    st->Ok = true;
                    return true;
                };

                h->Scheduler->BeginFrame();
                h->Pipeline->Active = &rp;
                const auto run = h->Scheduler->RunFrame();
                h->Scheduler->WaitIdle();
                h->Pipeline->Active = nullptr;
                CHECK(run != radray::FrameRunResult::DeviceLost && rp.Ok && sst.Ok);
                CHECK(titanPipe.Vsm().CommittedFrameCount() == 1u);
                CHECK(titanPipe.Vsm().StaticClusterRebuildCount() == 1u);
                CHECK(titanPipe.Vsm().StaticClusterCapacity() > 0u);
                std::array<uint32_t, 4> skyStats{1u, 1u, 1u, 1u};
                CHECK(rbStats->InvalidateMappedRange({0u, kStatsBytes}));
                std::memcpy(skyStats.data(), rbStats->GetMappedData().Get(), sizeof(skyStats));
                CHECK(skyStats[0] == 0u && skyStats[1] == 0u && skyStats[2] == 0u && skyStats[3] == 0u);
                titanPipe.OnDeactivate();
                std::printf("world_depth_test: %s Suite7c L3 pure-sky TitanWorldPipeline PASSED\n", backendName);
            }

            // Suite 7d: Regressions for skipped-VSM dirty generation loss, light-space Z hysteresis,
            // multi-page static draw capacity batching (>65,536 real draws & >1<<20 multi-batch),
            // and 64x81 (>4,096) dynamic rigid instance-page pairs within the 256-page dynamic pool.
            {
                // 7d-1: 3-submission skipped-VSM dirty-box loss regression.
                // Sub 1 caches tower shadow at gen G; Sub 2 applies Scene(removeTower) without running VSM
                // (advancing gen to G+1); Sub 3 submits empty delta (clearing DirtySections at gen G+1).
                VsmStepResult skip0{}, skip2{}, skip3{};
                CHECK(runVsmStep(makeVsmSceneBytes(310u, allSecs, {}, visGround), false, nullptr, skip0));
                CHECK(skip0.Vis[0] == 0.0f && skip0.Vis[1] == 0.0f);
                {
                    WorldRenderer skippedWorld{};
                    std::pmr::monotonic_buffer_resource scratchMem;
                    CHECK(skippedWorld.Capture(
                        scratchMem,
                        makeVsmSceneBytes(310u, {}, removeTower, visGround),
                        vsmScene,
                        h->FakeOwner,
                        h->Pipeline->Luisa()));
                }
                CHECK(runVsmStep(makeVsmSceneBytes(310u, {}, {}, visGround), false, nullptr, skip2));
                CHECK(skip2.Vis[0] == 1.0f && skip2.Vis[1] == 1.0f);
                // Stationary follow-up frame (gen delta == 0) must hit 100% static cache with 0 redraws.
                CHECK(runVsmStep(makeVsmSceneBytes(310u, {}, {}, visGround), false, nullptr, skip3));
                CHECK(skip3.Stats[2] == 0u && skip3.Stats[1] == skip3.Stats[0]);

                // 7d-2 / 7d-3 / 7d-4: Top-down vertical-sun setup (camera at (0,18,0) looking down -Y, sun = (0,1,0))
                // so Cascade 0 covers [-16,+16]x[-16,+16] (16x16 = 256 pages of 2mx2m).
                std::vector<uint8_t> stressPageBytes;
                luciora_terrain_section_desc sgNW{}, sgNE{}, sgSW{}, sgSE{};
                auto makeHorizQuad = [](float x0, float z0, float x1, float z1, float y) {
                    return QuadSpec{
                        .Pos = {{{x0, y, z1}, {x1, y, z1}, {x1, y, z0}, {x0, y, z0}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 200u,
                        .G = 200u,
                        .B = 200u,
                        .Alpha = 255u};
                };
                const auto qNW = makeHorizQuad(-16.0f, -16.0f, 0.0f, 0.0f, 0.0f);
                const auto qNE = makeHorizQuad(0.0f, -16.0f, 16.0f, 0.0f, 0.0f);
                const auto qSW = makeHorizQuad(-16.0f, 0.0f, 0.0f, 16.0f, 0.0f);
                const auto qSE = makeHorizQuad(0.0f, 0.0f, 16.0f, 16.0f, 0.0f);
                CHECK(AppendSectionToHeap(stressPageBytes, 1u, {-16, 0, -16}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false, {&qNW, 1u}, 1u, sgNW));
                CHECK(AppendSectionToHeap(stressPageBytes, 2u, {0, 0, -16}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false, {&qNE, 1u}, 1u, sgNE));
                CHECK(AppendSectionToHeap(stressPageBytes, 3u, {-16, 0, 0}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false, {&qSW, 1u}, 1u, sgSW));
                CHECK(AppendSectionToHeap(stressPageBytes, 4u, {0, 0, 0}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false, {&qSE, 1u}, 1u, sgSE));

                // Head occluder section (packed first in Batch 1 right after the 4 ground sections)
                // uniquely casting static shadow onto probe 0 at (-13.75, 0.0, -4.0), outside the dynamic [-10,+8]^2 grid.
                const auto qHeadOccluder = makeHorizQuad(-14.5f, -4.5f, -13.0f, -3.0f, 2.0f);
                luciora_terrain_section_desc headOccluderSec{};
                CHECK(AppendSectionToHeap(stressPageBytes, 5u, {-16, 0, -16}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          {&qHeadOccluder, 1u}, 1u, headOccluderSec));

                // Shared 64-cluster (4,096-quad) read-only slice whose clusters each span [-7.5,+7.5]^2 in XZ
                // (overlapping 8x8 = 64 dirty Cascade-0 pages) placed at Y = -5.0 (below Y = 0 ground) so all >229k
                // draws execute across Batch 1 and Batch 2 without occluding any Y = 0 ground probe.
                constexpr uint32_t kClustersPerSlice = 64u;
                constexpr uint32_t kQuadsPerSlice = kClustersPerSlice * 64u;
                std::vector<QuadSpec> wideClusterQuads(kQuadsPerSlice);
                const auto qCornerMin = makeHorizQuad(-7.5f, -7.5f, -7.4f, -7.4f, -5.0f);
                const auto qCornerMax = makeHorizQuad(7.4f, 7.4f, 7.5f, 7.5f, -5.0f);
                for (uint32_t c = 0u; c < kClustersPerSlice; ++c) {
                    wideClusterQuads[c * 64u + 0u] = qCornerMin;
                    for (uint32_t q = 1u; q < 64u; ++q) {
                        wideClusterQuads[c * 64u + q] = qCornerMax;
                    }
                }
                luciora_terrain_section_desc wideTemplate{};
                CHECK(AppendSectionToHeap(stressPageBytes, 6u, {-8, -16, -8}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          wideClusterQuads, 1u, wideTemplate));

                // Tail occluder section (highest section_id -> packed last in Batch 2 at ClusterOffset > 0)
                // uniquely casting static shadow onto probe 1 at (11.75, 0.0, -4.0), outside the dynamic [-10,+8]^2 grid.
                const auto qTailOccluder = makeHorizQuad(11.0f, -4.5f, 12.5f, -3.0f, 2.0f);
                luciora_terrain_section_desc tailOccluderSec{};
                CHECK(AppendSectionToHeap(stressPageBytes, 62u, {0, 0, -16}, LUCIORA_SOLID,
                                          LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false,
                                          {&qTailOccluder, 1u}, 1u, tailOccluderSec));

                std::vector<luciora_terrain_section_desc> stressSections;
                stressSections.reserve(62u);
                stressSections.push_back(sgNW);
                stressSections.push_back(sgNE);
                stressSections.push_back(sgSW);
                stressSections.push_back(sgSE);
                stressSections.push_back(headOccluderSec);
                // 56 sections x 64 clusters = 3,584 multi-page clusters (>229,000 real GPU draws > 65,536,
                // and >1,118,000 conservative draws > 1<<20 -> exercises 2 StaticDrawBatches + slice offset).
                for (uint32_t sid = 6u; sid <= 61u; ++sid) {
                    luciora_terrain_section_desc clone = wideTemplate;
                    clone.section_id = sid;
                    stressSections.push_back(clone);
                }
                stressSections.push_back(tailOccluderSec);

                luciora_gpu_buffer stressPageBuf{};
                stressPageBuf.Owner = h->FakeOwner;
                stressPageBuf.Live = true;
                stressPageBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
                stressPageBuf.Size = std::max<uint64_t>(256u, (stressPageBytes.size() + 15u) & ~uint64_t{15u});
                stressPageBuf.Gpu = radray::GpuBuffer::Create(
                                        device,
                                        {.Size = stressPageBuf.Size,
                                         .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                                        .Release();
                CHECK(stressPageBuf.Gpu);

                // 81-quad rigid mesh: one 12x12-texel (0.1875m x 0.1875m) quad per 2m Cascade-0 page (wx, wy) in [-5..+3]^2.
                // Combined with 64 sub-page-shifted instances (8x8 grid of 0.25m = 16-texel cells), each of the
                // 64 x 81 = 5,184 Cascade-0 (instance, page) pairs uniquely occludes its own disjoint ground probe!
                constexpr uint32_t kDynGridDim = 9u;
                constexpr uint32_t kDynPages = kDynGridDim * kDynGridDim;  // 81 pages
                constexpr uint32_t kDynInstances = 64u;
                constexpr uint32_t kDynPairProbes = kDynInstances * kDynPages;  // 5,184 bijection probes
                constexpr uint32_t kFixedStressProbes = 4u;
                constexpr uint32_t kTotalStressProbes = kFixedStressProbes + kDynPairProbes;
                std::vector<RigidVert> stressRigidVerts(kDynPages * 4u);
                for (uint32_t py = 0u; py < kDynGridDim; ++py) {
                    const float baseZ = 2.0f * static_cast<float>(static_cast<int32_t>(py) - 5);
                    const float z0 = baseZ + 0.03125f;
                    const float z1 = baseZ + 0.21875f;
                    for (uint32_t px = 0u; px < kDynGridDim; ++px) {
                        const float baseX = 2.0f * static_cast<float>(static_cast<int32_t>(px) - 5);
                        const float x0 = baseX + 0.03125f;
                        const float x1 = baseX + 0.21875f;
                        const size_t v = (size_t{py} * kDynGridDim + px) * 4u;
                        stressRigidVerts[v + 0u] = {{x0, 0.0f, z1}, {0.0f, 1.0f}, {0, 127, 0, 0}};
                        stressRigidVerts[v + 1u] = {{x0, 0.0f, z0}, {0.0f, 0.0f}, {0, 127, 0, 0}};
                        stressRigidVerts[v + 2u] = {{x1, 0.0f, z0}, {1.0f, 0.0f}, {0, 127, 0, 0}};
                        stressRigidVerts[v + 3u] = {{x1, 0.0f, z1}, {1.0f, 1.0f}, {0, 127, 0, 0}};
                    }
                }
                const uint64_t stressRigidMeshBytes = stressRigidVerts.size() * sizeof(RigidVert);
                auto stressRigidMeshBuf = radray::GpuBuffer::Create(
                                              device,
                                              {.Size = stressRigidMeshBytes,
                                               .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::CopyDestination})
                                              .Release();
                CHECK(stressRigidMeshBuf);

                // Anchor locks to Frame 0 camera_block = {0, 18, 0}, so ground y=0 is anchorRel.Y = -18.0f.
                std::vector<shaders::TitanVsmProbePoint> stressProbes(kTotalStressProbes);
                stressProbes[0] = {-13.75f, -18.0f, -4.0f, 0.0f};  // 0: shadowed ONLY by Batch 1 headOccluderSec
                stressProbes[1] = {11.75f, -18.0f, -4.0f, 0.0f};   // 1: shadowed ONLY by Batch 2 tailOccluderSec
                stressProbes[2] = {-13.75f, -18.0f, 4.0f, 0.0f};   // 2: unoccluded static control ground (lit)
                stressProbes[3] = {0.005f, -18.0f, 0.005f, 0.0f};  // 3: sub-page cell-gap control ground (lit even in 7d-4)
                for (uint32_t idx = 0u; idx < kDynInstances; ++idx) {
                    const float dx = 0.25f * static_cast<float>(idx & 7u);
                    const float dz = 0.25f * static_cast<float>(idx >> 3u);
                    for (uint32_t py = 0u; py < kDynGridDim; ++py) {
                        const float wz = 2.0f * static_cast<float>(static_cast<int32_t>(py) - 5) + dz + 0.125f;
                        for (uint32_t px = 0u; px < kDynGridDim; ++px) {
                            const float wx = 2.0f * static_cast<float>(static_cast<int32_t>(px) - 5) + dx + 0.125f;
                            const size_t pIdx = kFixedStressProbes + size_t{idx} * kDynPages + size_t{py} * kDynGridDim + px;
                            stressProbes[pIdx] = {wx, -18.0f, wz, 0.0f};
                        }
                    }
                }
                auto rbStressProbes = makeRb(stressProbes.size() * sizeof(float));
                CHECK(rbStressProbes);

                auto makeStressSceneBytes = [&](uint64_t epoch,
                                                int32_t camBlockY,
                                                float camFracY,
                                                std::span<const luciora_terrain_section_desc> updates,
                                                std::span<const uint32_t> visible) {
                    luciora_world_view_desc view = MakeBaseView();
                    // Look straight down -Y (right = +X, up = -Z, view -Z = -Y -> proper rotation det = +1).
                    std::fill(std::begin(view.view_rotation), std::end(view.view_rotation), 0.0f);
                    view.view_rotation[0] = 1.0f;
                    view.view_rotation[6] = 1.0f;
                    view.view_rotation[9] = -1.0f;
                    view.view_rotation[15] = 1.0f;
                    std::fill(std::begin(view.inv_view_rotation), std::end(view.inv_view_rotation), 0.0f);
                    view.inv_view_rotation[0] = 1.0f;
                    view.inv_view_rotation[6] = -1.0f;
                    view.inv_view_rotation[9] = 1.0f;
                    view.inv_view_rotation[15] = 1.0f;
                    view.camera_block[0] = 0;
                    view.camera_block[1] = camBlockY;
                    view.camera_block[2] = 0;
                    view.camera_fraction[0] = 0.0f;
                    view.camera_fraction[1] = camFracY;
                    view.camera_fraction[2] = 0.0f;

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
                    AppendPod(resPayload, ResEntry{1u, &stressPageBuf});

                    const uint32_t updatedBytes = static_cast<uint32_t>(updates.size() * sizeof(luciora_terrain_section_desc));
                    const uint32_t visibleBytes = static_cast<uint32_t>(visible.size() * sizeof(uint32_t));
                    const uint32_t zero = 0u;
                    std::vector<radray::byte> deltaPayload;
                    AppendPod(deltaPayload, updatedBytes);
                    AppendPod(deltaPayload, visibleBytes);
                    AppendPod(deltaPayload, zero);
                    AppendPod(deltaPayload, zero);
                    if (updatedBytes) AppendBytes(deltaPayload, updates.data(), updatedBytes);
                    if (visibleBytes) AppendBytes(deltaPayload, visible.data(), visibleBytes);

                    luciora_environment_desc envDesc{};
                    envDesc.struct_size = sizeof(envDesc);
                    envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                    envDesc.sun_direction[0] = 0.0f;
                    envDesc.sun_direction[1] = 1.0f;
                    envDesc.sun_direction[2] = 0.0f;
                    envDesc.has_temporal_history = 1u;
                    std::vector<radray::byte> envPayload;
                    AppendPod(envPayload, envDesc);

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
                    appendChunk(4u, envPayload);

                    struct SceneEnvelope {
                        uint32_t Op, TotalSize;
                        uint64_t Epoch;
                        uint32_t Options, ChunkCount;
                        int64_t Now, Fade;
                    } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, 0u, 4u, 1000, 0};
                    std::vector<radray::byte> out;
                    AppendPod(out, env);
                    out.insert(out.end(), sceneBody.begin(), sceneBody.end());
                    return out;
                };

                TitanVsm stressVsm;
                VisibleScene stressScene;
                radray::IntrusivePtr<radray::GpuBuffer> stressIdxResident;
                uint64_t stressIdxUploaded = 0u;
                const uint32_t visStressGround[]{1u, 2u, 3u, 4u};

                auto runStressStep = [&](TitanVsm& targetVsm,
                                         VisibleScene& targetScene,
                                         bool forceIndirectFallback,
                                         const std::vector<radray::byte>& sceneBytes,
                                         bool uploadPage,
                                         std::span<const luciora_rigid_instance_desc> rigidsSpan,
                                         std::array<uint32_t, 4>& outStats,
                                         std::vector<float>& outVis) -> bool {
                    struct StressState {
                        TestHarness* Harness{};
                        TitanVsm* Vsm{};
                        VisibleScene* Scene{};
                        WorldRenderer World{};
                        radray::IntrusivePtr<radray::GpuBuffer>* IdxResident{};
                        uint64_t* IdxUploaded{};
                        std::span<const radray::byte> SceneBytes;
                        std::span<const uint8_t> PageBytes;
                        luciora_gpu_buffer* PageBuf{};
                        radray::GpuBuffer* RigidMeshBuf{};
                        std::span<const RigidVert> RigidVerts;
                        uint64_t RigidMeshBytes{};
                        std::span<const luciora_rigid_instance_desc> Rigids;
                        std::span<const shaders::TitanVsmProbePoint> Probes;
                        bool UploadPage{};
                        bool ForceIndirectFallback{};
                        bool Active{};
                        radray::gpu::Buffer* RbStats{};
                        radray::gpu::Buffer* RbProbes{};
                    } stState{
                        h.get(), &targetVsm, &targetScene, {}, &stressIdxResident, &stressIdxUploaded, sceneBytes, stressPageBytes, &stressPageBuf, stressRigidMeshBuf.Get(), stressRigidVerts, stressRigidMeshBytes, rigidsSpan, stressProbes, uploadPage, forceIndirectFallback, false, rbStats.get(), rbStressProbes.get()};

                    TestFramePipeline::RunParams rp{};
                    rp.HookData = &stState;
                    rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                        auto* st = static_cast<StressState*>(ud);
                        auto& memory = slot.GetMemoryResource();
                        auto& luisa = st->Harness->Pipeline->Luisa();
                        auto& dev = st->Harness->DeviceCtx->GetDevice();

                        if (st->UploadPage) {
                            const auto pageHandle = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                            graph.UploadBuffer(pageHandle, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));
                            graph.MarkOutput(pageHandle);
                            const auto meshHandle = graph.ImportPersistentOwned(radray::IntrusivePtr<radray::GpuBuffer>(st->RigidMeshBuf));
                            graph.UploadBuffer(meshHandle, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->RigidVerts)));
                            graph.MarkOutput(meshHandle);
                        }
                        auto& world = st->World;
                        if (!world.Capture(memory, st->SceneBytes, *st->Scene, st->Harness->FakeOwner, luisa)) return false;
                        world.RequireQuads(kDynPages);
                        if (!world.ImportIndices(graph, dev, *st->IdxResident, *st->IdxUploaded)) return false;
                        if (!world.UploadBindless(graph)) return false;

                        std::pmr::vector<VisibleLayer> groundLayers(&memory);
                        for (const auto& l : world.Layers()) groundLayers.push_back(l);
                        std::pmr::vector<shaders::TitanClusterInstanceData> groundClusters(&memory);
                        if (!world.PackResidentClusters(memory, groundLayers, false, groundClusters) || groundClusters.empty()) {
                            return false;
                        }
                        auto groundArray = FrameArray<shaders::TitanClusterInstanceData>(memory, groundClusters.size());
                        std::copy(groundClusters.begin(), groundClusters.end(), groundArray.begin());
                        const auto groundBuf = graph.CreateDynamicBuffer(
                            {.MaxSize = groundArray.size_bytes(),
                             .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                             .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(groundArray)));

                        using radray::gpu::TextureDimension;
                        using radray::gpu::TextureFormat;
                        using radray::gpu::TextureUse;
                        const auto mainDepth = graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                                    .Width = kWidth,
                                                                    .Height = kHeight,
                                                                    .DepthOrArraySize = 1u,
                                                                    .MipLevels = 1u,
                                                                    .SampleCount = 1u,
                                                                    .Format = TextureFormat::D32_FLOAT,
                                                                    .Usage = TextureUse::DepthStencilWrite | TextureUse::Resource});
                        graph.AddClearDepthStencil(mainDepth, {0.0f, 0u}, true, false);

                        auto depthProg = luisa.Acquire(shaders::TitanDepthShaderDesc());
                        auto probeProg = luisa.Acquire(shaders::TitanVsmProbeShaderDesc());
                        if (!depthProg || !probeProg) return false;
                        {
                            shaders::TitanVisBufferParams vp{};
                            const auto& v = world.View();
                            std::copy_n(v.projection, 16u, vp.Projection);
                            std::copy_n(v.view_rotation, 16u, vp.Rotation);
                            std::copy_n(v.camera_block, 3u, vp.Camera);
                            std::copy_n(v.camera_fraction, 3u, vp.Fraction);
                            struct DepthPassData {
                                WorldRenderer* World{};
                                LuisaRasterProgram<shaders::TitanDepthSignature> Prog;
                                LuisaGlobalAllocation Globals;
                                radray::RDGBufferHandle Clusters;
                                radray::RDGBufferHandle Indices;
                                uint32_t Count{};
                                shaders::TitanVisBufferParams Params{};
                                radray::gpu::GraphicsPipelineState* Pso{};
                                LuisaPreparedBinding Prepared{};
                                radray::gpu::IndexBufferView IndexView{};
                                radray::gpu::VertexBufferBinding Vbv{};
                            };
                            const auto globals = AllocateLuisaGlobalBuffer(graph, *depthProg.Object(), 1u);
                            auto pass = graph.AddRasterPass(
                                "Suite7d.GroundDepth",
                                DepthPassData{&world, depthProg, globals, groundBuf, world.Indices(),
                                              static_cast<uint32_t>(groundClusters.size()), vp},
                                +[](radray::RDGRasterPassBuilder& builder, DepthPassData& d) {
                                    using radray::gpu::BufferSyncState;
                                    builder.ReadBuffer(d.Clusters, BufferSyncState::Vertex());
                                    builder.ReadBuffer(d.Indices, BufferSyncState::Index());
                                    if (d.Globals.IsValid()) builder.ReadBuffer(d.Globals.Buffer, BufferSyncState::ShaderRead());
                                    if (d.World->BindlessSlotTable().IsValid()) builder.ReadBuffer(d.World->BindlessSlotTable(), BufferSyncState::ShaderRead());
                                    if (d.World->BindlessBufferMeta().IsValid()) builder.ReadBuffer(d.World->BindlessBufferMeta(), BufferSyncState::ShaderRead());
                                    for (const auto& ph : d.World->TerrainPageHandles()) builder.ReadBuffer(ph, BufferSyncState::ShaderRead());
                                },
                                +[](const DepthPassData& d, radray::RDGRasterPassContext& c) noexcept {
                                    auto& enc = c.GetEncoder();
                                    enc.SetViewport({0.0f, 0.0f, float(kWidth), float(kHeight), 0.0f, 1.0f});
                                    enc.SetScissor({0, 0, kWidth, kHeight});
                                    enc.BindGraphicsPipelineState(d.Pso);
                                    if (!BindPreparedLuisa(enc, d.Prepared)) return false;
                                    enc.BindIndexBuffer(d.IndexView);
                                    enc.BindVertexBuffers({&d.Vbv, 1u});
                                    enc.DrawIndexed(6u, d.Count, 0u, 0, 0u);
                                    return enc.IsValid();
                                },
                                +[](DepthPassData& d, radray::RDGPrepareContext& c) noexcept {
                                    LuisaGraphicsKey key{};
                                    key.Primitive.Cull = radray::gpu::CullMode::None;
                                    key.DepthStencil = radray::gpu::DepthStencilState{
                                        .Format = TextureFormat::D32_FLOAT,
                                        .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                                    key.DepthStencil->DepthTestEnable = true;
                                    key.DepthStencil->DepthWriteEnable = true;
                                    ManagedTerrain::MakeClusterVertexInput(
                                        key.VertexLayouts, key.VertexAttributes, ManagedTerrain::ClusterVertexInputMode::Depth);
                                    d.Pso = d.Prog.Graphics(key);
                                    if (!d.Pso) return false;
                                    auto* heapSet = d.World->PrepareBindlessHeap(c, d.Prog.Object()->BindlessBufferLayout());
                                    if (!heapSet) return false;
                                    const LuisaBindlessInput pages{
                                        .SlotTable = d.World->BindlessSlotTable(),
                                        .BufferMetadata = d.World->BindlessBufferMeta(),
                                        .SlotCount = d.World->TerrainPageCount(),
                                        .BufferHeapSet = heapSet};
                                    if (!PrepareLuisaBinding(c, BindLuisaArgs(d.Prog, d.Params, pages), d.Globals, 0u, d.Prepared)) {
                                        return false;
                                    }
                                    d.IndexView = FrameIndexView(c.ResolveBuffer(d.Indices));
                                    d.Vbv = {0u, FrameVertexView(c.ResolveBuffer(d.Clusters))};
                                    return true;
                                });
                            pass.SetRenderArea({0, 0, kWidth, kHeight});
                            pass.SetDepthStencil(mainDepth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                                 radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                                                 radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0.0f, 0u});
                        }

                        radray::RDGBufferHandle instancesBuf{};
                        std::vector<TitanVsmRigidInput> rigidInputs;
                        if (!st->Rigids.empty()) {
                            auto instArray = FrameArray<luciora_rigid_instance_desc>(memory, st->Rigids.size());
                            std::copy(st->Rigids.begin(), st->Rigids.end(), instArray.begin());
                            instancesBuf = graph.CreateDynamicBuffer(
                                {.MaxSize = instArray.size_bytes(),
                                 .Usage = radray::gpu::BufferUse::Resource,
                                 .Alignment = 16u},
                                radray::RDGUploadSource::BorrowedBytes(std::as_bytes(instArray)));
                            rigidInputs.push_back({.Mesh = st->RigidMeshBuf,
                                                   .MeshOffset = 0u,
                                                   .MeshBytes = st->RigidMeshBytes,
                                                   .InstanceOffset = 0u,
                                                   .InstanceBytes = instArray.size_bytes(),
                                                   .IndexCount = kDynPages * 6u,
                                                   .InstanceCount = static_cast<uint32_t>(st->Rigids.size()),
                                                   .Albedo = &st->Harness->AtlasTex,
                                                   .AlbedoSampling = {0u, 1u, 0.0f, 1u},
                                                   .Cutout = false,
                                                   .LinearFilter = false,
                                                   .AlphaCutoff = 0.0f});
                        }

                        FrameTextureImports imports{graph, slot, luisa.Caps()};
                        WorldGraph wg{graph, imports, luisa, instancesBuf, {}, {}, {}, nullptr};
                        CompiledWorldFrame frame{};
                        frame.Scene = &world;
                        TitanVsmOutputs vsmOut{};
                        if (!st->Vsm->BuildForRigids(
                                wg, frame, rigidInputs, mainDepth, kWidth, kHeight,
                                TitanVsmSettings{.CascadeCount = 4u, .AllowReadback = true, .ForceIndirectFallback = st->ForceIndirectFallback},
                                vsmOut)) {
                            return false;
                        }
                        st->Active = vsmOut.Active;
                        if (!vsmOut.Active) return false;
                        st->Vsm->CommitState();

                        const auto probePointsBuf = graph.CreateDynamicBuffer(
                            {.MaxSize = st->Probes.size_bytes(),
                             .Usage = radray::gpu::BufferUse::Resource,
                             .Alignment = sizeof(shaders::TitanVsmProbePoint)},
                            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->Probes)));
                        const auto probeOutBuf = graph.CreateBuffer({.Size = st->Probes.size() * sizeof(float),
                                                                     .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::UnorderedAccess | radray::gpu::BufferUse::CopySource});
                        const radray::RDGTextureViewDescriptor depthSrv{
                            .Dim = TextureDimension::Dim2D,
                            .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = radray::gpu::TextureAspect::Depth},
                            .Usage = radray::gpu::TextureViewUsage::Resource};
                        const shaders::TitanVsmProbeParams pp{static_cast<uint32_t>(st->Probes.size()), 0.0004f, {0u, 0u}};
                        if (!AddLuisaComputePass(
                                graph,
                                "Suite7d.VsmProbe",
                                BindLuisaArgs(
                                    probeProg, vsmOut.Params, pp,
                                    LuisaBufferInput{.Buffer = probePointsBuf},
                                    LuisaBufferInput{.Buffer = vsmOut.PageTable},
                                    LuisaTextureInput{.Texture = vsmOut.StaticAtlas, .View = depthSrv},
                                    LuisaTextureInput{.Texture = vsmOut.DynamicAtlas, .View = depthSrv},
                                    LuisaBufferInput{.Buffer = probeOutBuf}),
                                static_cast<uint32_t>(st->Probes.size()), 1u, 1u)) {
                            return false;
                        }
                        auto copyBuf = [&](radray::RDGBufferHandle src, radray::gpu::Buffer* dstBuf, uint64_t bytes) {
                            const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                            struct Cpy {
                                radray::RDGBufferHandle Src, Dst;
                                uint64_t Bytes;
                            };
                            auto p = graph.AddCopyPass(
                                "Suite7d.CopyBuf", Cpy{src, dst, bytes},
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
                        copyBuf(vsmOut.StatsBuffer, st->RbStats, kStatsBytes);
                        copyBuf(probeOutBuf, st->RbProbes, st->Probes.size() * sizeof(float));
                        return true;
                    };

                    h->Scheduler->BeginFrame();
                    h->Pipeline->Active = &rp;
                    const auto run = h->Scheduler->RunFrame();
                    h->Scheduler->WaitIdle();
                    h->Pipeline->Active = nullptr;
                    CHECK(run != radray::FrameRunResult::DeviceLost && rp.Ok && stState.Active);
                    CHECK(rbStats->InvalidateMappedRange({0u, kStatsBytes}));
                    std::memcpy(outStats.data(), rbStats->GetMappedData().Get(), sizeof(outStats));
                    outVis.resize(stressProbes.size());
                    const uint64_t probeBytes = stressProbes.size() * sizeof(float);
                    CHECK(rbStressProbes->InvalidateMappedRange({0u, probeBytes}));
                    std::memcpy(outVis.data(), rbStressProbes->GetMappedData().Get(), probeBytes);
                    return true;
                };

                const auto allDynProbesEqual = [&](const std::vector<float>& vis, float expected) {
                    if (vis.size() != kTotalStressProbes) return false;
                    for (size_t i = kFixedStressProbes; i < kTotalStressProbes; ++i) {
                        if (vis[i] != expected) return false;
                    }
                    return true;
                };

                // 7d-3 Frame 0: 3,590 resident clusters across 2 StaticDrawBatches (>229k real draws > 65,536).
                // BOTH Batch 1 headOccluderSec (probe 0) AND Batch 2 tailOccluderSec (probe 1) MUST render and survive!
                std::array<uint32_t, 4> st0Stats{}, st1Stats{}, st2Stats{}, st3Stats{}, st4Stats{};
                std::vector<float> st0Vis, st1Vis, st2Vis, st3Vis, st4Vis;
                CHECK(runStressStep(stressVsm, stressScene, false,
                                    makeStressSceneBytes(600u, 18, 0.0f, stressSections, visStressGround),
                                    true, {}, st0Stats, st0Vis));
                CHECK(st0Stats[0] >= 256u && st0Stats[2] == st0Stats[0]);
                CHECK(st0Vis[0] == 0.0f && st0Vis[1] == 0.0f && st0Vis[2] == 1.0f && st0Vis[3] == 1.0f);
                CHECK(allDynProbesEqual(st0Vis, 1.0f));

                // 7d-3 Frame 1: stationary -> 100% clean cache hit (dirty == 0) and BOTH Batch 1 & Batch 2 shadows preserved.
                CHECK(runStressStep(stressVsm, stressScene, false,
                                    makeStressSceneBytes(600u, 18, 0.0f, {}, visStressGround),
                                    false, {}, st1Stats, st1Vis));
                CHECK(st1Stats[2] == 0u && st1Stats[1] == st1Stats[0]);
                CHECK(st1Vis == st0Vis);

                // 7d-2 Frame 2 & 3: oscillate camera Y by +1 cm and -1 cm across the camLightZ == 0 quantization
                // boundary without XY scroll -> hysteresis retains zSnapStep == 0 with zero static page eviction.
                CHECK(runStressStep(stressVsm, stressScene, false,
                                    makeStressSceneBytes(600u, 18, 0.01f, {}, visStressGround),
                                    false, {}, st2Stats, st2Vis));
                CHECK(st2Stats[2] == 0u && st2Stats[1] == st2Stats[0]);
                CHECK(st2Vis == st0Vis);

                CHECK(runStressStep(stressVsm, stressScene, false,
                                    makeStressSceneBytes(600u, 17, 0.99f, {}, visStressGround),
                                    false, {}, st3Stats, st3Vis));
                CHECK(st3Stats[2] == 0u && st3Stats[1] == st3Stats[0]);
                CHECK(st3Vis == st0Vis);

                // 7d-4 Frame 4: 64 sub-page-shifted 81-quad dynamic rigid instances each overlapping 9x9 = 81 Cascade-0 pages
                // (64 x 81 = 5,184 > 4,096 pairs while active dynamic pages < 256 pool).
                // Each of the 5,184 (instance, Cascade-0 page) pairs uniquely occludes its own disjoint ground probe;
                // by the Pigeonhole Principle, dropping even 1 pair deterministically leaves its probe equal to 1.0f!
                std::vector<luciora_rigid_instance_desc> bigRigids(kDynInstances);
                for (uint32_t idx = 0u; idx < kDynInstances; ++idx) {
                    const float dx = 0.25f * static_cast<float>(idx & 7u);
                    const float dz = 0.25f * static_cast<float>(idx >> 3u);
                    const float cy = 2.0f - (17.0f + 0.99f);  // camera eye is at (0, 17.99, 0)
                    luciora_rigid_instance_desc inst{};
                    inst.mesh_id = 1u;
                    inst.color_argb = 0xFFFFFFFFu;
                    inst.world_rel_matrix[0] = 1.0f;
                    inst.world_rel_matrix[5] = 1.0f;
                    inst.world_rel_matrix[10] = 1.0f;
                    inst.world_rel_matrix[12] = dx;
                    inst.world_rel_matrix[13] = cy;
                    inst.world_rel_matrix[14] = dz;
                    inst.world_rel_matrix[15] = 1.0f;
                    std::copy_n(inst.world_rel_matrix, 16u, inst.prev_world_rel_matrix);
                    inst.aabb_min[0] = -10.0f + dx + 0.03125f;
                    inst.aabb_min[1] = cy - 0.1f;
                    inst.aabb_min[2] = -10.0f + dz + 0.03125f;
                    inst.aabb_max[0] = 6.0f + dx + 0.21875f;
                    inst.aabb_max[1] = cy + 0.1f;
                    inst.aabb_max[2] = 6.0f + dz + 0.21875f;
                    inst.uv_rect[0] = 0.0f;
                    inst.uv_rect[1] = 1.0f;
                    inst.uv_rect[2] = 0.0f;
                    inst.uv_rect[3] = 1.0f;
                    bigRigids[idx] = inst;
                }
                CHECK(runStressStep(stressVsm, stressScene, false,
                                    makeStressSceneBytes(600u, 17, 0.99f, {}, visStressGround),
                                    false, bigRigids, st4Stats, st4Vis));
                CHECK(st4Stats[2] == 0u && st4Stats[3] >= kDynPages && st4Stats[3] < shaders::kTitanVsmMaxDynamicPages);
                CHECK(st4Vis[0] == 0.0f && st4Vis[1] == 0.0f && st4Vis[2] == 1.0f && st4Vis[3] == 1.0f);
                CHECK(allDynProbesEqual(st4Vis, 0.0f));

                // 7d-5: Multi-batch static fallback path (ForceIndirectFallback = true) exercising reusable
                // output buffers + GPU Titan.VsmZeroIndirect tail padding across Batch 1 and Batch 2.
                TitanVsm fallbackStressVsm;
                VisibleScene fallbackStressScene;
                std::array<uint32_t, 4> fb0Stats{}, fb1Stats{};
                std::vector<float> fb0Vis, fb1Vis;
                CHECK(runStressStep(fallbackStressVsm, fallbackStressScene, true,
                                    makeStressSceneBytes(610u, 18, 0.0f, stressSections, visStressGround),
                                    false, {}, fb0Stats, fb0Vis));
                CHECK(fb0Stats[0] >= 256u && fb0Stats[2] == fb0Stats[0]);
                CHECK(fb0Vis[0] == 0.0f && fb0Vis[1] == 0.0f && fb0Vis[2] == 1.0f && fb0Vis[3] == 1.0f);
                CHECK(allDynProbesEqual(fb0Vis, 1.0f));
                CHECK(runStressStep(fallbackStressVsm, fallbackStressScene, true,
                                    makeStressSceneBytes(610u, 18, 0.0f, {}, visStressGround),
                                    false, {}, fb1Stats, fb1Vis));
                CHECK(fb1Stats[2] == 0u && fb1Stats[1] == fb1Stats[0] && fb1Vis == fb0Vis);

                std::printf("world_depth_test: %s Suite7d stress & hysteresis stats ST0=(%u,%u,%u,%u) ST1=(%u,%u,%u,%u) ST4=(%u,%u,%u,%u) FB0=(%u,%u,%u,%u)\n",
                            backendName,
                            st0Stats[0], st0Stats[1], st0Stats[2], st0Stats[3],
                            st1Stats[0], st1Stats[1], st1Stats[2], st1Stats[3],
                            st4Stats[0], st4Stats[1], st4Stats[2], st4Stats[3],
                            fb0Stats[0], fb0Stats[1], fb0Stats[2], fb0Stats[3]);
            }
        }

        // ---------------------------------------------------------------------
        // Suite 8: [CP-4] Physical 0.53 deg PCSS Soft Shadows, Contact Shadows,
        // and end-to-end TitanWorldPipeline::SetupGraph Direct Lighting Integration
        // ---------------------------------------------------------------------
        {
            constexpr uint32_t kS8W = 256u;
            constexpr uint32_t kS8H = 256u;
            const uint64_t rgPitchAlign = std::lcm(uint64_t(4u), std::max<uint64_t>(4u, h->Pipeline->Luisa().Caps().TextureDataPitchAlignment));
            const uint32_t rgRowBytes = kS8W * 2u;  // RG8_UNORM
            const uint32_t rgPitch = static_cast<uint32_t>((uint64_t{rgRowBytes} + rgPitchAlign - 1u) / rgPitchAlign * rgPitchAlign);
            const uint64_t rgReadbackBytes = uint64_t{rgPitch} * kS8H;
            const uint32_t gcRowBytes = kS8W * 8u;  // RGBA16_UINT
            const uint32_t gcPitch = static_cast<uint32_t>((uint64_t{gcRowBytes} + rgPitchAlign - 1u) / rgPitchAlign * rgPitchAlign);
            const uint64_t gcReadbackBytes = uint64_t{gcPitch} * kS8H;
            constexpr uint64_t kPageTableBytes = uint64_t{shaders::kTitanVsmMaxVirtualPages} * sizeof(uint32_t);

            auto& device = h->DeviceCtx->GetDevice();
            auto rbShadow = device
                                .CreateBuffer({.Size = rgReadbackBytes,
                                               .Memory = radray::gpu::MemoryType::HostReadBack,
                                               .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                .Release();
            auto rbGbufC = device
                               .CreateBuffer({.Size = gcReadbackBytes,
                                              .Memory = radray::gpu::MemoryType::HostReadBack,
                                              .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                               .Release();
            auto rbPageTable = device
                                   .CreateBuffer({.Size = kPageTableBytes,
                                                  .Memory = radray::gpu::MemoryType::HostReadBack,
                                                  .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                   .Release();
            CHECK(rbShadow && rbGbufC && rbPageTable);

            // Solid white 16x16 RGBA8 texture (1 mip) so lit terrain albedo is pure white (1, 1, 1).
            constexpr uint32_t kWhiteDim = 16u;
            std::vector<uint8_t> whitePixels(size_t{kWhiteDim} * kWhiteDim * 4u, 255u);
            luciora_gpu_texture whiteTex{};
            whiteTex.Owner = h->FakeOwner;
            whiteTex.Live = true;
            whiteTex.Desc = {
                .Dim = radray::gpu::TextureDimension::Dim2D,
                .Width = kWhiteDim,
                .Height = kWhiteDim,
                .ArrayLayers = 1u,
                .MipLevels = 1u,
                .Format = radray::gpu::TextureFormat::RGBA8_UNORM,
                .Usage = radray::gpu::TextureUse::Resource | radray::gpu::TextureUse::CopyDestination};
            whiteTex.Texture = radray::GpuTexture::Create(device, whiteTex.Desc).Release();
            CHECK(whiteTex.Texture);

            auto makeLitSection = [](std::vector<uint8_t>& heapBytes,
                                     uint32_t sectionId,
                                     std::array<int32_t, 3> origin,
                                     std::span<const QuadSpec> quads,
                                     uint8_t blockLight,
                                     uint8_t skyLight,
                                     luciora_terrain_section_desc& outSection) -> bool {
                const uint32_t faceCount = static_cast<uint32_t>(quads.size());
                const uint64_t rawBytes = uint64_t{faceCount} * (kVanillaRawHeaderBytes + kVanillaRawBakedQuadBytes);
                std::vector<uint8_t> raw(rawBytes, 0u);
                const uint32_t lm16 = uint32_t{blockLight} | (uint32_t{skyLight} << 8u);
                const uint32_t lm32 = lm16 | (lm16 << 16u);
                for (uint32_t i = 0u; i < faceCount; ++i) {
                    const auto& q = quads[i];
                    const size_t hBase = size_t{i} * kVanillaRawHeaderBytes;
                    WriteU32(raw, hBase + 0u, 7u | (7u << 8u) | (7u << 16u));
                    WriteU32(raw, hBase + 4u, uint32_t(q.Alpha) | (uint32_t(q.R) << 8u) | (uint32_t(q.G) << 16u) | (uint32_t(q.B) << 24u));
                    WriteU32(raw, hBase + 8u, 0xFFFFFFFFu);
                    WriteU32(raw, hBase + 12u, lm32);
                    WriteU32(raw, hBase + 16u, lm32);
                    WriteU32(raw, hBase + 20u, i);
                    const size_t qBase = size_t{faceCount} * kVanillaRawHeaderBytes + size_t{i} * kVanillaRawBakedQuadBytes;
                    for (uint32_t c = 0u; c < 4u; ++c) {
                        const size_t vBase = qBase + size_t{c} * 32u;
                        WriteF32(raw, vBase + 0u, q.Pos[c][0] - float(origin[0]));
                        WriteF32(raw, vBase + 4u, q.Pos[c][1] - float(origin[1]));
                        WriteF32(raw, vBase + 8u, q.Pos[c][2] - float(origin[2]));
                        WriteF32(raw, vBase + 12u, q.Uv[c][0]);
                        WriteF32(raw, vBase + 16u, q.Uv[c][1]);
                        WriteU32(raw, vBase + 20u, 0xFFFFFFFFu);
                    }
                }
                while ((heapBytes.size() % 16u) != 0u) heapBytes.push_back(0u);
                const uint64_t byteOffset = heapBytes.size();
                uint64_t packedBytes = 0u;
                if (!MeasureTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, raw.size(), faceCount, packedBytes)) {
                    return false;
                }
                std::vector<uint8_t> packed(packedBytes, 0u);
                luciora_gpu_pack_terrain_result res{};
                if (!PackTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, LUCIORA_GPU_PACK_NONE,
                                      raw.data(), raw.size(), faceCount, packed.data(), packed.size(), res)) {
                    return false;
                }
                heapBytes.insert(heapBytes.end(), packed.begin(), packed.begin() + static_cast<ptrdiff_t>(res.packed_bytes));
                outSection = {};
                outSection.struct_size = sizeof(outSection);
                outSection.section_id = sectionId;
                outSection.origin[0] = origin[0];
                outSection.origin[1] = origin[1];
                outSection.origin[2] = origin[2];
                outSection.layer_count = 1u;
                auto& layer = outSection.layers[0];
                layer.struct_size = sizeof(layer);
                layer.heap_resource_id = 1u;
                layer.layer = LUCIORA_SOLID;
                layer.format = static_cast<luciora_terrain_format>(res.format);
                layer.face_count = faceCount;
                layer.index_count = faceCount * 6u;
                layer.byte_offset = byteOffset;
                layer.byte_size = res.packed_bytes;
                layer.face_texel_offset = static_cast<uint32_t>(byteOffset / 16u);
                layer.baked_texel_offset = static_cast<uint32_t>((byteOffset + uint64_t{faceCount} * (kTitanHotQuadBytes + kTitanColdQuadBytes)) / 16u);
                for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) layer.buckets[b] = res.buckets[b];
                for (int a = 0; a < 3; ++a) {
                    outSection.min_xyz[a] = res.bounds[a];
                    outSection.max_xyz[a] = res.bounds[a + 3];
                }
                return true;
            };

            auto decomposeCamCoord = [](double pos, int32_t& outBlock, float& outFrac) {
                const int32_t block = static_cast<int32_t>(std::floor(pos));
                outBlock = block;
                outFrac = std::min(static_cast<float>(pos - double(block)), std::nextafter(1.0f, 0.0f));
            };

            auto makeS8SceneBytesAt = [&](uint64_t epoch,
                                          std::array<double, 3> camPos,
                                          const float (&sunDir)[3],
                                          luciora_gpu_buffer* pageBufPtr,
                                          std::span<const luciora_terrain_section_desc> updates,
                                          std::span<const uint32_t> visible) {
                luciora_world_view_desc view = MakeBaseView();
                decomposeCamCoord(camPos[0], view.camera_block[0], view.camera_fraction[0]);
                decomposeCamCoord(camPos[1], view.camera_block[1], view.camera_fraction[1]);
                decomposeCamCoord(camPos[2], view.camera_block[2], view.camera_fraction[2]);

                WorldFrameContext ctx{};
                ctx.Block = &whiteTex;
                ctx.Lightmap = &h->LightTex;
                ctx.MainDepth = &h->DepthTex;
                ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                ctx.AtlasSamplerFormat = 0u;
                ctx.AtlasSampling = {0u, 1u, 0.0f, 1u};

                std::vector<radray::byte> corePayload;
                AppendPod(corePayload, view);
                Pad8(corePayload);
                AppendPod(corePayload, ctx);

                struct ResEntry {
                    uint64_t Id;
                    luciora_gpu_buffer* Buf;
                };
                std::vector<radray::byte> resPayload;
                AppendPod(resPayload, ResEntry{1u, pageBufPtr});

                const uint32_t updatedBytes = static_cast<uint32_t>(updates.size() * sizeof(luciora_terrain_section_desc));
                const uint32_t visibleBytes = static_cast<uint32_t>(visible.size() * sizeof(uint32_t));
                const uint32_t zero = 0u;
                std::vector<radray::byte> deltaPayload;
                AppendPod(deltaPayload, updatedBytes);
                AppendPod(deltaPayload, visibleBytes);
                AppendPod(deltaPayload, zero);
                AppendPod(deltaPayload, zero);
                if (updatedBytes) AppendBytes(deltaPayload, updates.data(), updatedBytes);
                if (visibleBytes) AppendBytes(deltaPayload, visible.data(), visibleBytes);

                luciora_environment_desc envDesc{};
                envDesc.struct_size = sizeof(envDesc);
                envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                envDesc.sun_direction[0] = sunDir[0];
                envDesc.sun_direction[1] = sunDir[1];
                envDesc.sun_direction[2] = sunDir[2];
                envDesc.has_temporal_history = 1u;
                std::vector<radray::byte> envPayload;
                AppendPod(envPayload, envDesc);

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
                appendChunk(4u, envPayload);

                struct SceneEnvelope {
                    uint32_t Op, TotalSize;
                    uint64_t Epoch;
                    uint32_t Options, ChunkCount;
                    int64_t Now, Fade;
                } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, 0u, 4u, 1000, 0};
                std::vector<radray::byte> out;
                AppendPod(out, env);
                out.insert(out.end(), sceneBody.begin(), sceneBody.end());
                return out;
            };

            auto makeS8SceneBytes = [&](uint64_t epoch,
                                        float camY,
                                        const float (&sunDir)[3],
                                        luciora_gpu_buffer* pageBufPtr,
                                        std::span<const luciora_terrain_section_desc> updates,
                                        std::span<const uint32_t> visible) {
                return makeS8SceneBytesAt(epoch, {0.0, double(camY), 0.0}, sunDir, pageBufPtr, updates, visible);
            };

            struct S8ResolveExtra {
                uint32_t CascadeCount{4u};
                luciora_surface_archetype Archetype{LUCIORA_ARCHETYPE_DEFAULT};
                float Subsurface{0.0f};
                float UpwardWeight{0.0f};
                TitanVsm* PersistentVsm{nullptr};
                VisibleScene* PersistentScene{nullptr};
                std::vector<uint8_t> SurfaceValid;
                std::vector<uint32_t> PageTable;
                shaders::TitanVsmParams VsmParams{};
            };

            // Shared helper: renders visible TITAN_CLUSTER_SOA sections into real VisBuffer/GBuffer/TileMask,
            // builds VSM (optional static clusters), runs Titan.ShadowResolve, and reads back RG8_UNORM mask
            // plus optional per-pixel GBufferC surface-valid flags and VSM PageTable residency.
            auto runShadowResolveCase = [&](std::span<const uint8_t> pageBytes,
                                            luciora_gpu_buffer* pageBufPtr,
                                            const std::vector<radray::byte>& sceneBytes,
                                            const TitanShadowResolveSettings& resolveSettings,
                                            bool includeStaticVsm,
                                            std::vector<uint8_t>& outRg,
                                            S8ResolveExtra* extra = nullptr) -> bool {
                VisibleScene localScene;
                TitanVsm localVsm;
                VisibleScene* activeScene = (extra && extra->PersistentScene) ? extra->PersistentScene : &localScene;
                TitanVsm* activeVsm = (extra && extra->PersistentVsm) ? extra->PersistentVsm : &localVsm;
                radray::IntrusivePtr<radray::GpuBuffer> s8IdxResident;
                uint64_t s8IdxUploaded = 0u;
                struct S8State {
                    TestHarness* Harness{};
                    TitanVsm* Vsm{};
                    VisibleScene* Scene{};
                    WorldRenderer World{};
                    radray::IntrusivePtr<radray::GpuBuffer>* IdxResident{};
                    uint64_t* IdxUploaded{};
                    std::span<const uint8_t> PageBytes;
                    std::span<const uint8_t> WhitePixels;
                    std::span<const radray::byte> SceneBytes;
                    luciora_gpu_buffer* PageBuf{};
                    luciora_gpu_texture* WhiteTex{};
                    TitanShadowResolveSettings ResolveSettings{};
                    bool IncludeStaticVsm{};
                    uint32_t RgPitch{};
                    uint32_t GcPitch{};
                    radray::gpu::Buffer* RbShadow{};
                    radray::gpu::Buffer* RbGbufC{};
                    radray::gpu::Buffer* RbPageTable{};
                    S8ResolveExtra* Extra{};
                    bool CopiedPageTable{false};
                } state{
                    h.get(), activeVsm, activeScene, {}, &s8IdxResident, &s8IdxUploaded, pageBytes, whitePixels, sceneBytes, pageBufPtr, &whiteTex, resolveSettings, includeStaticVsm, rgPitch, gcPitch, rbShadow.get(), rbGbufC.get(), rbPageTable.get(), extra, false};

                TestFramePipeline::RunParams rp{};
                rp.HookData = &state;
                rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                    auto* st = static_cast<S8State*>(ud);
                    auto& memory = slot.GetMemoryResource();
                    auto& luisa = st->Harness->Pipeline->Luisa();
                    auto& dev = st->Harness->DeviceCtx->GetDevice();

                    FrameTextureImports imports{graph, slot, luisa.Caps()};
                    const auto pageHandle = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                    graph.UploadBuffer(pageHandle, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));
                    graph.MarkOutput(pageHandle);
                    const auto texHandle = imports.Import(st->WhiteTex, true);
                    graph.UploadTexture(texHandle, {0u, 0u, 0u, 0u, kWhiteDim, kWhiteDim},
                                        radray::RDGTextureUploadSource::BorrowedBytes(std::as_bytes(st->WhitePixels)));
                    graph.MarkOutput(texHandle);

                    auto& world = st->World;
                    if (!world.Capture(memory, st->SceneBytes, *st->Scene, st->Harness->FakeOwner, luisa)) return false;
                    world.RequireQuads(64u);
                    if (!world.ImportIndices(graph, dev, *st->IdxResident, *st->IdxUploaded)) return false;
                    if (!world.UploadBindless(graph)) return false;

                    std::pmr::vector<VisibleLayer> visLayers(&memory);
                    for (const auto& l : world.Layers()) visLayers.push_back(l);
                    std::pmr::vector<shaders::TitanClusterInstanceData> visClusters(&memory);
                    if (!world.PackResidentClusters(memory, visLayers, false, visClusters) || visClusters.empty()) return false;
                    auto visArray = FrameArray<shaders::TitanClusterInstanceData>(memory, visClusters.size());
                    for (size_t i = 0u; i < visClusters.size(); ++i) {
                        visArray[i] = visClusters[i];
                        visArray[i].ClusterIdPlusOne = static_cast<uint32_t>(i + 1u);
                    }
                    const auto clusterBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = visArray.size_bytes(),
                         .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                         .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                        radray::RDGUploadSource::BorrowedBytes(std::as_bytes(visArray)));

                    using radray::gpu::TextureDimension;
                    using radray::gpu::TextureFormat;
                    using radray::gpu::TextureUse;
                    const auto kSurf = TextureUse::RenderTarget | TextureUse::Resource | TextureUse::UnorderedAccess;
                    const auto makeTex = [&](uint32_t w, uint32_t hh, TextureFormat fmt, radray::gpu::TextureUses u) {
                        return graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                    .Width = w,
                                                    .Height = hh,
                                                    .DepthOrArraySize = 1u,
                                                    .MipLevels = 1u,
                                                    .SampleCount = 1u,
                                                    .Format = fmt,
                                                    .Usage = u});
                    };
                    const auto visBuffer = makeTex(kS8W, kS8H, TextureFormat::R32_UINT, kSurf);
                    const auto mainDepth = makeTex(kS8W, kS8H, TextureFormat::D32_FLOAT, TextureUse::DepthStencilWrite | TextureUse::Resource);
                    const auto gbufferA = makeTex(kS8W, kS8H, TextureFormat::RGBA8_UNORM, kSurf);
                    const auto gbufferB = makeTex(kS8W, kS8H, TextureFormat::RGBA16_UINT, kSurf);
                    const auto gbufferC = makeTex(kS8W, kS8H, TextureFormat::RGBA16_UINT, kSurf | TextureUse::CopySource);
                    const auto velocity = makeTex(kS8W, kS8H, TextureFormat::RG16_FLOAT, kSurf);
                    const auto reactive = makeTex(kS8W, kS8H, TextureFormat::R8_UNORM, kSurf);
                    const auto tileMask = makeTex((kS8W + 7u) / 8u, (kS8H + 7u) / 8u, TextureFormat::R32_UINT,
                                                  TextureUse::Resource | TextureUse::UnorderedAccess);
                    graph.AddClearColor(visBuffer, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                    graph.AddClearDepthStencil(mainDepth, {0.0f, 0u}, true, false);
                    graph.AddClearColor(gbufferA, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                    graph.AddClearColor(gbufferB, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                    graph.AddClearColor(gbufferC, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                    graph.AddClearColor(velocity, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                    graph.AddClearColor(reactive, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});

                    // Configurable 64-byte material entry.
                    luciora_material_desc defMat{};
                    defMat.struct_size = sizeof(defMat);
                    defMat.archetype = st->Extra ? st->Extra->Archetype : LUCIORA_ARCHETYPE_DEFAULT;
                    defMat.roughness = 0.85f;
                    defMat.reflectance = 0.5f;
                    defMat.subsurface = st->Extra ? st->Extra->Subsurface : 0.0f;
                    defMat.upward_normal_weight = st->Extra ? st->Extra->UpwardWeight : 0.0f;
                    alignas(16) std::array<uint8_t, 64> matBytes{};
                    std::memcpy(matBytes.data(), &defMat, sizeof(defMat));
                    const auto matBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = matBytes.size(),
                         .Usage = radray::gpu::BufferUse::Resource,
                         .Alignment = sizeof(shaders::TitanMaterialWord)},
                        radray::RDGUploadSource::Generated(
                            matBytes.size(), matBytes, +[](const std::array<uint8_t, 64>& v, radray::RDGUploadWriteContext& ctx) noexcept {
                                std::memcpy(ctx.Bytes.data(), v.data(), v.size());
                                return true;
                            }));

                    auto visProg = luisa.Acquire(shaders::TitanVisBufferSolidShaderDesc());
                    auto resolveProg = luisa.Acquire(shaders::TitanVisBufferResolveShaderDesc(0u));
                    auto tileProg = luisa.Acquire(shaders::TitanTileClassifyShaderDesc());
                    if (!visProg || !resolveProg || !tileProg) return false;

                    // Rasterize VisBuffer + MainDepth (CullMode::None so any slope/ground test quad rasterizes cleanly).
                    {
                        shaders::TitanVisBufferParams vp{};
                        const auto& v = world.View();
                        std::copy_n(v.projection, 16u, vp.Projection);
                        std::copy_n(v.view_rotation, 16u, vp.Rotation);
                        std::copy_n(v.camera_block, 3u, vp.Camera);
                        std::copy_n(v.camera_fraction, 3u, vp.Fraction);
                        struct VisPassData {
                            WorldRenderer* World{};
                            LuisaRasterProgram<shaders::TitanVisBufferSolidSignature> Prog;
                            LuisaGlobalAllocation Globals;
                            radray::RDGBufferHandle Clusters;
                            radray::RDGBufferHandle Indices;
                            uint32_t Count{};
                            shaders::TitanVisBufferParams Params{};
                            radray::gpu::GraphicsPipelineState* Pso{};
                            LuisaPreparedBinding Prepared{};
                            radray::gpu::IndexBufferView IndexView{};
                            radray::gpu::VertexBufferBinding Vbv{};
                        };
                        const auto globals = AllocateLuisaGlobalBuffer(graph, *visProg.Object(), 1u);
                        auto pass = graph.AddRasterPass(
                            "Suite8.Vis",
                            VisPassData{&world, visProg, globals, clusterBuf, world.Indices(),
                                        static_cast<uint32_t>(visArray.size()), vp},
                            +[](radray::RDGRasterPassBuilder& builder, VisPassData& d) {
                                using radray::gpu::BufferSyncState;
                                builder.ReadBuffer(d.Clusters, BufferSyncState::Vertex());
                                builder.ReadBuffer(d.Indices, BufferSyncState::Index());
                                if (d.Globals.IsValid()) builder.ReadBuffer(d.Globals.Buffer, BufferSyncState::ShaderRead());
                                if (d.World->BindlessSlotTable().IsValid()) builder.ReadBuffer(d.World->BindlessSlotTable(), BufferSyncState::ShaderRead());
                                if (d.World->BindlessBufferMeta().IsValid()) builder.ReadBuffer(d.World->BindlessBufferMeta(), BufferSyncState::ShaderRead());
                                for (const auto& ph : d.World->TerrainPageHandles()) builder.ReadBuffer(ph, BufferSyncState::ShaderRead());
                            },
                            +[](const VisPassData& d, radray::RDGRasterPassContext& c) noexcept {
                                auto& enc = c.GetEncoder();
                                enc.SetViewport({0.0f, 0.0f, float(kS8W), float(kS8H), 0.0f, 1.0f});
                                enc.SetScissor({0, 0, kS8W, kS8H});
                                enc.BindGraphicsPipelineState(d.Pso);
                                if (!BindPreparedLuisa(enc, d.Prepared)) return false;
                                enc.BindIndexBuffer(d.IndexView);
                                enc.BindVertexBuffers({&d.Vbv, 1u});
                                enc.DrawIndexed(6u, d.Count, 0u, 0, 0u);
                                return enc.IsValid();
                            },
                            +[](VisPassData& d, radray::RDGPrepareContext& c) noexcept {
                                LuisaGraphicsKey key{};
                                key.Primitive.Cull = radray::gpu::CullMode::None;
                                key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(TextureFormat::R32_UINT));
                                key.DepthStencil = radray::gpu::DepthStencilState{
                                    .Format = TextureFormat::D32_FLOAT,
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
                                d.IndexView = FrameIndexView(c.ResolveBuffer(d.Indices));
                                d.Vbv = {0u, FrameVertexView(c.ResolveBuffer(d.Clusters))};
                                return true;
                            });
                        pass.SetRenderArea({0, 0, kS8W, kS8H});
                        pass.WriteColor(0u, visBuffer, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
                        pass.SetDepthStencil(mainDepth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                             radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                                             radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0.0f, 0u});
                    }

                    // Resolve VisBuffer -> GBufferA/B/C (real PackOct8 geometric normal in GBufferB.z).
                    const auto& view = world.View();
                    shaders::TitanVisResolveParams rp{};
                    std::copy_n(view.projection, 16u, rp.Projection);
                    std::copy_n(view.view_rotation, 16u, rp.ViewRotation);
                    std::copy_n(view.projection, 16u, rp.UnjitteredProjection);
                    std::copy_n(view.projection, 16u, rp.PrevUnjitteredProjection);
                    std::copy_n(view.view_rotation, 16u, rp.PrevViewRotation);
                    std::copy_n(view.camera_block, 3u, rp.CameraBlock);
                    std::copy_n(view.camera_fraction, 3u, rp.CameraFraction);
                    rp.ScreenWidth = kS8W;
                    rp.ScreenHeight = kS8H;
                    rp.MaterialCount = 1u;
                    rp.AtlasPixelSize[0] = 1.0f / float(kWhiteDim);
                    rp.AtlasPixelSize[1] = 1.0f / float(kWhiteDim);
                    const LuisaBindlessInput pagesInput{
                        .SlotTable = world.BindlessSlotTable(),
                        .BufferMetadata = world.BindlessBufferMeta(),
                        .SlotCount = world.TerrainPageCount(),
                        .Buffers = world.TerrainPageHandles()};
                    if (!AddLuisaComputePass(
                            graph, "Suite8.VisResolve",
                            BindLuisaArgs(resolveProg, rp,
                                          LuisaTextureInput{.Texture = visBuffer},
                                          pagesInput,
                                          LuisaBufferInput{.Buffer = clusterBuf},
                                          LuisaBufferInput{.Buffer = matBuf},
                                          LuisaTextureInput{.Texture = texHandle},
                                          LuisaTextureInput{.Texture = texHandle},
                                          LuisaTextureInput{.Texture = texHandle},
                                          LuisaTextureInput{.Texture = gbufferA},
                                          LuisaTextureInput{.Texture = gbufferB},
                                          LuisaTextureInput{.Texture = gbufferC},
                                          LuisaTextureInput{.Texture = velocity},
                                          LuisaTextureInput{.Texture = reactive}),
                            kS8W, kS8H, 1u)) {
                        return false;
                    }

                    const radray::RDGTextureViewDescriptor depthSrv{
                        .Dim = TextureDimension::Dim2D,
                        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = radray::gpu::TextureAspect::Depth},
                        .Usage = radray::gpu::TextureViewUsage::Resource};
                    const shaders::TitanTileClassifyParams tp{kS8W, kS8H, {0u, 0u}};
                    if (!AddLuisaComputePass(
                            graph, "Suite8.TileClassify",
                            BindLuisaArgs(tileProg, tp,
                                          LuisaTextureInput{.Texture = gbufferC},
                                          LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                                          LuisaTextureInput{.Texture = tileMask}),
                            kS8W, kS8H, 1u)) {
                        return false;
                    }

                    WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};
                    CompiledWorldFrame frame{};
                    frame.Scene = &world;
                    TitanVsmOutputs vsmOut{};
                    const uint32_t cascadeCount = st->Extra ? st->Extra->CascadeCount : 4u;
                    if (!st->Vsm->BuildForRigids(
                            wg, frame, {}, mainDepth, kS8W, kS8H,
                            TitanVsmSettings{.CascadeCount = cascadeCount, .AllowReadback = true}, vsmOut)) {
                        return false;
                    }
                    if (!vsmOut.Active) return false;
                    st->Vsm->CommitState();
                    if (st->Extra) {
                        st->Extra->VsmParams = vsmOut.Params;
                    }

                    auto resolveCfg = st->ResolveSettings;
                    resolveCfg.AllowReadback = true;
                    if (!st->IncludeStaticVsm) resolveCfg.EnableVsm = false;
                    radray::RDGTextureHandle shadowMask{};
                    if (!st->Vsm->ResolveScreenShadows(
                            wg, frame, vsmOut, gbufferB, gbufferC, mainDepth, tileMask,
                            kS8W, kS8H, resolveCfg, shadowMask)) {
                        return false;
                    }

                    auto copyTexToBuf = [&](const char* name, radray::RDGTextureHandle srcTex, radray::gpu::Buffer* dstBuf) {
                        const auto dst = graph.ImportBuffer(dstBuf, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                        struct Cpy {
                            radray::RDGTextureHandle Src;
                            radray::RDGBufferHandle Dst;
                            radray::gpu::Texture* Image{};
                        };
                        auto cp = graph.AddCopyPass(
                            name, Cpy{srcTex, dst},
                            +[](const Cpy& d, radray::RDGCopyPassContext& c) noexcept {
                                const auto t = c.ResolveBuffer(d.Dst);
                                auto& cmd = c.GetCommandBuffer();
                                cmd.CopyTextureToBuffer(t.Buffer.Get(), t.Offset, d.Image,
                                                        {0u, 1u, 0u, 1u, radray::gpu::TextureAspect::Color});
                                return cmd.IsValid();
                            },
                            +[](Cpy& d, radray::RDGPrepareContext& c) noexcept {
                                d.Image = &c.Resolve(d.Src);
                                return true;
                            });
                        cp.ReadTexture(srcTex, {0u, 1u, 0u, 1u}).WriteBuffer(dst);
                        graph.MarkOutput(dst);
                    };
                    copyTexToBuf("Suite8.CopyShadow", shadowMask, st->RbShadow);
                    if (st->Extra) {
                        copyTexToBuf("Suite8.CopyGbufC", gbufferC, st->RbGbufC);
                        if (vsmOut.PageTable.IsValid()) {
                            const auto dstPt = graph.ImportBuffer(st->RbPageTable, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                            struct PtCpy {
                                radray::RDGBufferHandle Src;
                                radray::RDGBufferHandle Dst;
                            };
                            auto pcp = graph.AddCopyPass(
                                "Suite8.CopyPageTable", PtCpy{vsmOut.PageTable, dstPt},
                                +[](const PtCpy& d, radray::RDGCopyPassContext& c) noexcept {
                                    const auto s = c.ResolveBuffer(d.Src);
                                    const auto t = c.ResolveBuffer(d.Dst);
                                    auto& cmd = c.GetCommandBuffer();
                                    cmd.CopyBufferToBuffer(t.Buffer.Get(), t.Offset, s.Buffer.Get(), s.Offset, kPageTableBytes);
                                    return cmd.IsValid();
                                });
                            pcp.ReadBuffer(vsmOut.PageTable).WriteBuffer(dstPt);
                            graph.MarkOutput(dstPt);
                            st->CopiedPageTable = true;
                        }
                    }
                    return true;
                };

                h->Scheduler->BeginFrame();
                h->Pipeline->Active = &rp;
                const auto run = h->Scheduler->RunFrame();
                h->Scheduler->WaitIdle();
                h->Pipeline->Active = nullptr;
                CHECK(run != radray::FrameRunResult::DeviceLost && rp.Ok);
                CHECK(rbShadow->InvalidateMappedRange({0u, rgReadbackBytes}));
                outRg.assign(size_t{kS8W} * kS8H * 2u, 0u);
                const auto* src = static_cast<const uint8_t*>(rbShadow->GetMappedData().Get());
                for (uint32_t y = 0u; y < kS8H; ++y) {
                    std::memcpy(outRg.data() + size_t{y} * rgRowBytes, src + size_t{y} * rgPitch, rgRowBytes);
                }
                if (extra) {
                    CHECK(rbGbufC->InvalidateMappedRange({0u, gcReadbackBytes}));
                    extra->SurfaceValid.assign(size_t{kS8W} * kS8H, 0u);
                    const auto* gcSrc = static_cast<const uint8_t*>(rbGbufC->GetMappedData().Get());
                    for (uint32_t y = 0u; y < kS8H; ++y) {
                        const auto* row = gcSrc + size_t{y} * gcPitch;
                        for (uint32_t x = 0u; x < kS8W; ++x) {
                            uint16_t gcY = 0u;
                            std::memcpy(&gcY, row + size_t{x} * 8u + 2u, sizeof(uint16_t));
                            const uint32_t flags = (uint32_t{gcY} >> 4u) & 0xFu;
                            extra->SurfaceValid[size_t{y} * kS8W + x] =
                                ((flags & shaders::kTitanSurfaceValid) != 0u) ? 1u : 0u;
                        }
                    }
                    extra->PageTable.assign(shaders::kTitanVsmMaxVirtualPages, 0u);
                    if (state.CopiedPageTable) {
                        CHECK(rbPageTable->InvalidateMappedRange({0u, kPageTableBytes}));
                        std::memcpy(extra->PageTable.data(), rbPageTable->GetMappedData().Get(), kPageTableBytes);
                    }
                }
                return true;
            };

            auto makePageBuf = [&](const std::vector<uint8_t>& bytes) {
                luciora_gpu_buffer buf{};
                buf.Owner = h->FakeOwner;
                buf.Live = true;
                buf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
                buf.Size = std::max<uint64_t>(256u, (bytes.size() + 15u) & ~uint64_t{15u});
                buf.Gpu = radray::GpuBuffer::Create(
                              device,
                              {.Size = buf.Size,
                               .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                              .Release();
                return buf;
            };

            // 8.1: Physical 0.53 deg PCSS contact hardening + cross-virtual-page seamless penumbra.
            // Sun from (+X, +Y) at 45 deg, camera at (0, 4, 0) looking -Z (ABI camera_block={0,4,0}); ground row z ~ -9.94 (py = 76).
            // With anchorBlock={0,4,0}, ground lightY = -(x + 4) / sqrt(2), so virtual page border lightY = -4.0 (wy=-2 vs wy=-3)
            // sits at x = 4 * sqrt(2) - 4 = 1.656854 m. Near blocker (0.3 m along L) shadows [-5.5, -3.0]; far blocker (28.0 m along L)
            // shadows [0.0, 1.656854] with physical penumbra radius 28 * tan(0.265 deg) = 0.1295 m (~4.7 px ground transition).
            {
                const float s = 0.70710678f;
                const float sunSide[3]{s, s, 0.0f};
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secGroundL{}, secGroundR{}, secNearPlate{}, secFarPlate{};
                const QuadSpec qGroundL{
                    .Pos = {{{-14.0f, 0.0f, -4.0f}, {0.0f, 0.0f, -4.0f}, {0.0f, 0.0f, -16.0f}, {-14.0f, 0.0f, -16.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qGroundR{
                    .Pos = {{{0.0f, 0.0f, -4.0f}, {14.0f, 0.0f, -4.0f}, {14.0f, 0.0f, -16.0f}, {0.0f, 0.0f, -16.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const float dNear = 0.3f * s;
                const QuadSpec qNearPlate{
                    .Pos = {{{-5.5f + dNear, dNear, -9.55f}, {-3.0f + dNear, dNear, -9.55f}, {-3.0f + dNear, dNear, -14.0f}, {-5.5f + dNear, dNear, -14.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 180u,
                    .G = 180u,
                    .B = 180u,
                    .Alpha = 255u};
                const float dFar = 28.0f * s;
                const float farEdgeX = 4.0f * std::sqrt(2.0f) - 4.0f;  // lightY = -4.0 page boundary at y = 0 (anchorY = 4)
                const QuadSpec qFarPlate{
                    .Pos = {{{0.0f + dFar, dFar, -6.0f}, {farEdgeX + dFar, dFar, -6.0f}, {farEdgeX + dFar, dFar, -14.0f}, {0.0f + dFar, dFar, -14.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 180u,
                    .G = 180u,
                    .B = 180u,
                    .Alpha = 255u};

                CHECK(makeLitSection(bytes, 1u, {-14, 0, -16}, {&qGroundL, 1u}, 0u, 240u, secGroundL));
                CHECK(makeLitSection(bytes, 2u, {0, 0, -16}, {&qGroundR, 1u}, 0u, 240u, secGroundR));
                CHECK(makeLitSection(bytes, 3u, {-6, 0, -14}, {&qNearPlate, 1u}, 0u, 240u, secNearPlate));
                CHECK(makeLitSection(bytes, 4u, {19, 19, -14}, {&qFarPlate, 1u}, 0u, 240u, secFarPlate));

                auto pageBuf = makePageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc allSecs[]{secGroundL, secGroundR, secNearPlate, secFarPlate};
                const uint32_t visGroundOnly[]{1u, 2u};
                const auto sceneBytes = makeS8SceneBytes(810u, 4.0f, sunSide, &pageBuf, allSecs, visGroundOnly);

                std::vector<uint8_t> rgPcss, rgHard;
                S8ResolveExtra extra81{};
                CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                           {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                           true, rgPcss, &extra81));
                CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                           {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                           true, rgHard));

                auto sampleVis = [&](const std::vector<uint8_t>& rg, uint32_t px, uint32_t py) {
                    return static_cast<float>(rg[(size_t{py} * kS8W + px) * 2u]) / 255.0f;
                };
                constexpr uint32_t kRow = 76u;  // z ~ -9.9418 with camY = 4.0
                const float rowNdcY = ((float(kRow) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                const float rowDist = -4.0f / rowNdcY;
                auto worldXToPx = [&](float wx) {
                    const float ndcX = wx / rowDist;
                    return static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                };
                const float nearUmbra = sampleVis(rgPcss, worldXToPx(-4.25f), kRow);
                const float farUmbra = sampleVis(rgPcss, worldXToPx(0.75f), kRow);
                const float midLit = sampleVis(rgPcss, worldXToPx(-1.5f), kRow);
                const float farLit = sampleVis(rgPcss, worldXToPx(3.2f), kRow);
                CHECK(nearUmbra == 0.0f);
                CHECK(farUmbra == 0.0f);
                CHECK(midLit == 1.0f);
                CHECK(farLit == 1.0f);

                uint32_t nearSoftCount = 0u;
                uint32_t farSoftCount = 0u;
                uint32_t hardFarSoftCount = 0u;
                for (uint32_t px = worldXToPx(-3.4f); px <= worldXToPx(-2.6f); ++px) {
                    const float v = sampleVis(rgPcss, px, kRow);
                    if (v > 0.05f && v < 0.95f) ++nearSoftCount;
                }
                for (uint32_t px = worldXToPx(1.1f); px <= worldXToPx(2.2f); ++px) {
                    const float vp = sampleVis(rgPcss, px, kRow);
                    if (vp > 0.05f && vp < 0.95f) ++farSoftCount;
                    const float vh = sampleVis(rgHard, px, kRow);
                    if (vh > 0.05f && vh < 0.95f) ++hardFarSoftCount;
                }
                uint32_t multiRowFarSoftSum = 0u;
                uint32_t multiRowCount = 0u;
                for (uint32_t py = 72u; py <= 80u; ++py) {
                    const float pyNdc = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                    const float pyDist = -4.0f / pyNdc;
                    const uint32_t pxLo = static_cast<uint32_t>(std::clamp(((1.1f / pyDist) * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                    const uint32_t pxHi = static_cast<uint32_t>(std::clamp(((2.2f / pyDist) * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                    for (uint32_t px = pxLo; px <= pxHi; ++px) {
                        const float vp = sampleVis(rgPcss, px, py);
                        if (vp > 0.05f && vp < 0.95f) ++multiRowFarSoftSum;
                    }
                    ++multiRowCount;
                }
                const float avgFarSoft = float(multiRowFarSoftSum) / float(multiRowCount);
                // Physical 0.53 deg half-angle at 28 m along 45 deg light projects to +-0.18315 m on ground
                // around farEdgeX = 1.65685 m ([1.4737, 1.8400 m] -> 3..4 px on kRow=76; 2x radius bug gives >=7 px
                // and leaks light at px=146 (wx ~ 1.378 m) while darkening px=153 (wx ~ 1.922 m)).
                const float innerGuardUmbra = sampleVis(rgPcss, 146u, kRow);
                const float outerGuardLit = sampleVis(rgPcss, 153u, kRow);
                std::printf("world_depth_test: %s Suite8.1 PCSS nearSoft=%u farSoft=%u avgFarSoft=%.2f hardFarSoft=%u guards=(%.3f,%.3f)\n",
                            backendName, nearSoftCount, farSoftCount, avgFarSoft, hardFarSoftCount, innerGuardUmbra, outerGuardLit);
                CHECK(farSoftCount >= 3u && farSoftCount <= 5u);
                CHECK(avgFarSoft >= 2.8f && avgFarSoft <= 5.2f);
                CHECK(innerGuardUmbra == 0.0f && outerGuardLit == 1.0f);
                CHECK(nearSoftCount <= 2u);
                CHECK(farSoftCount > nearSoftCount + 1u);
                CHECK(hardFarSoftCount < farSoftCount);
            }

            // 8.2: Zero self-shadowing acne on 45 deg slope, 10 deg grazing, 3.5 deg sunrise, and 0.716 deg
            // horizon grazing with per-pixel ResidentClean VSM page verification and same-scene control shadows.
            {
                // Reconstructs the 3D hit on test plane (n . P = planeD) for pixel (px, py) under MakeBaseView()
                // and verifies that the finest containing VSM cascade page is marked ResidentClean.
                auto isPixelVsmPageResident = [](const S8ResolveExtra& ex,
                                                 float camY,
                                                 uint32_t px,
                                                 uint32_t py,
                                                 float nx,
                                                 float ny,
                                                 float nz,
                                                 float planeD,
                                                 float camZ = 0.0f) -> bool {
                    const auto& vp = ex.VsmParams;
                    if (vp.CascadeCount == 0u || ex.PageTable.size() < shaders::kTitanVsmMaxVirtualPages) {
                        return false;
                    }
                    const float ndcX = ((float(px) + 0.5f) / float(kS8W)) * 2.0f - 1.0f;
                    const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                    const float denom = nx * ndcX + ny * ndcY - nz;
                    if (std::abs(denom) < 1e-6f) return false;
                    const float dist = (planeD - (ny * camY + nz * camZ)) / denom;
                    if (dist <= 0.0f) return false;
                    const float wx = ndcX * dist;
                    const float wy = camY + ndcY * dist;
                    const float wz = camZ - dist;
                    const float ax = wx - float(vp.AnchorBlock[0]);
                    const float ay = wy - float(vp.AnchorBlock[1]);
                    const float az = wz - float(vp.AnchorBlock[2]);
                    const float lxDir = -vp.LightForward[0];
                    const float lyDir = -vp.LightForward[1];
                    const float lzDir = -vp.LightForward[2];
                    const float cosNL = std::clamp(nx * lxDir + ny * lyDir + nz * lzDir, 0.0f, 1.0f);
                    const float sinNL2 = std::clamp(1.0f - cosNL * cosNL, 0.0f, 1.0f);

                    for (uint32_t c = 0u; c < std::min(vp.CascadeCount, shaders::kTitanVsmMaxCascades); ++c) {
                        const int32_t originX = vp.CascadeOriginSnap[c * 4u + 0u];
                        const int32_t originY = vp.CascadeOriginSnap[c * 4u + 1u];
                        const float pageSize = vp.CascadeBounds[c * 4u + 0u];
                        const float invPageSize = vp.CascadeBounds[c * 4u + 1u];
                        const float zOrigin = vp.CascadeBounds[c * 4u + 3u];
                        const float texelSize = pageSize / float(shaders::kTitanVsmPageTexels);
                        const float hN = texelSize * (0.82f * sinNL2);
                        const float bx = ax + nx * hN;
                        const float by = ay + ny * hN;
                        const float bz = az + nz * hN;
                        const float lx = bx * vp.LightRight[0] + by * vp.LightRight[1] + bz * vp.LightRight[2];
                        const float ly = bx * vp.LightUp[0] + by * vp.LightUp[1] + bz * vp.LightUp[2];
                        const float lz = bx * vp.LightForward[0] + by * vp.LightForward[1] + bz * vp.LightForward[2];
                        const int32_t pageX = static_cast<int32_t>(std::floor(lx * invPageSize));
                        const int32_t pageY = static_cast<int32_t>(std::floor(ly * invPageSize));
                        if (pageX >= originX && pageX < originX + 16 &&
                            pageY >= originY && pageY < originY + 16 &&
                            std::abs(lz - zOrigin) <= vp.ZHalfExtent) {
                            const uint32_t tx = static_cast<uint32_t>(pageX) & 15u;
                            const uint32_t ty = static_cast<uint32_t>(pageY) & 15u;
                            const uint32_t vPage = c * shaders::kTitanVsmPagesPerCascade +
                                                   ty * shaders::kTitanVsmGridDim + tx;
                            return (ex.PageTable[vPage] & shaders::kTitanVsmPageResidentClean) != 0u;
                        }
                    }
                    return false;
                };

                // 8.2a: 45 deg sloped quad facing (0, 0.707, 0.707) on plane (y + z = -6), light 30 deg above slope,
                // plus an overhead control blocker shading the far right strip (x in [2.6, 4.0]).
                {
                    const float invS2 = 0.70710678f;
                    const float sunSlope[3]{0.0f, 0.9659258f, -0.2588190f};
                    std::vector<uint8_t> bytes;
                    luciora_terrain_section_desc secSlope{}, secCtrl{};
                    const QuadSpec qSlope{
                        .Pos = {{{-4.0f, -1.0f, -5.0f}, {4.0f, -1.0f, -5.0f}, {4.0f, 3.0f, -9.0f}, {-4.0f, 3.0f, -9.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qCtrl{
                        .Pos = {{{2.6f, 4.5f, -5.0f}, {4.2f, 4.5f, -5.0f}, {4.2f, 4.5f, -9.5f}, {2.6f, 4.5f, -9.5f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    CHECK(makeLitSection(bytes, 1u, {-4, -1, -9}, {&qSlope, 1u}, 0u, 240u, secSlope));
                    CHECK(makeLitSection(bytes, 2u, {2, 4, -10}, {&qCtrl, 1u}, 0u, 240u, secCtrl));
                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    const luciora_terrain_section_desc secs[]{secSlope, secCtrl};
                    const uint32_t visSlope[]{1u};
                    const auto sceneBytes = makeS8SceneBytes(820u, 2.0f, sunSlope, &pageBuf, secs, visSlope);
                    std::vector<uint8_t> rg;
                    S8ResolveExtra extra{};
                    CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = true},
                                               true, rg, &extra));
                    uint32_t checked = 0u;
                    uint32_t residentChecked = 0u;
                    float minVis = 1.0f;
                    for (uint32_t py = 100u; py <= 138u; ++py) {
                        for (uint32_t px = 88u; px <= 148u; ++px) {
                            const size_t pIdx = size_t{py} * kS8W + px;
                            if (extra.SurfaceValid[pIdx] == 0u) continue;
                            if (isPixelVsmPageResident(extra, 2.0f, px, py, 0.0f, invS2, invS2, -6.0f * invS2)) {
                                ++residentChecked;
                            }
                            const float v = static_cast<float>(rg[pIdx * 2u]) / 255.0f;
                            minVis = std::min(minVis, v);
                            ++checked;
                        }
                    }
                    // Control shadowed point on right side of slope: (wx = 3.3, wy = 1.0, wz = -7.0) -> ndcX = 3.3/7, ndcY = -1/7.
                    const uint32_t ctrlPx = static_cast<uint32_t>(((3.3f / 7.0f) * 0.5f + 0.5f) * float(kS8W));
                    const uint32_t ctrlPy = static_cast<uint32_t>(((-1.0f / 7.0f) * 0.5f + 0.5f) * float(kS8H));
                    const size_t ctrlIdx = size_t{ctrlPy} * kS8W + ctrlPx;
                    CHECK(extra.SurfaceValid[ctrlIdx] != 0u);
                    CHECK(isPixelVsmPageResident(extra, 2.0f, ctrlPx, ctrlPy, 0.0f, invS2, invS2, -6.0f * invS2));
                    const float ctrlVis = static_cast<float>(rg[ctrlIdx * 2u]) / 255.0f;
                    std::printf("world_depth_test: %s Suite8.2a 45deg slope minVis=%.4f (%u/%u resident px) ctrlVis=%.4f\n",
                                backendName, minVis, residentChecked, checked, ctrlVis);
                    CHECK(checked >= 1500u && residentChecked == checked && minVis > 0.98f);
                    CHECK(ctrlVis < 0.10f);
                }

                // 8.2b: Flat horizontal ground lit at exact 10 deg grazing elevation + control wall on right strip.
                {
                    const float sun10Deg[3]{0.0f, 0.17364818f, 0.98480775f};
                    std::vector<uint8_t> bytes;
                    luciora_terrain_section_desc secFlat{}, secCtrl{};
                    const QuadSpec qFlat{
                        .Pos = {{{-8.0f, 0.0f, -4.0f}, {8.0f, 0.0f, -4.0f}, {8.0f, 0.0f, -16.0f}, {-8.0f, 0.0f, -16.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qCtrl{
                        .Pos = {{{5.5f, 0.0f, -3.0f}, {8.0f, 0.0f, -3.0f}, {8.0f, 3.0f, -3.0f}, {5.5f, 3.0f, -3.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    CHECK(makeLitSection(bytes, 1u, {-8, 0, -16}, {&qFlat, 1u}, 0u, 240u, secFlat));
                    CHECK(makeLitSection(bytes, 2u, {5, 0, -3}, {&qCtrl, 1u}, 0u, 240u, secCtrl));
                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    const luciora_terrain_section_desc secs[]{secFlat, secCtrl};
                    const uint32_t visFlat[]{1u};
                    const auto sceneBytes = makeS8SceneBytes(821u, 3.0f, sun10Deg, &pageBuf, secs, visFlat);
                    std::vector<uint8_t> rg;
                    S8ResolveExtra extra{};
                    CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = true},
                                               true, rg, &extra));
                    uint32_t checked = 0u;
                    uint32_t residentChecked = 0u;
                    float minVis = 1.0f;
                    for (uint32_t py = 60u; py <= 96u; ++py) {
                        for (uint32_t px = 64u; px <= 160u; ++px) {
                            const size_t pIdx = size_t{py} * kS8W + px;
                            if (extra.SurfaceValid[pIdx] == 0u) continue;
                            if (isPixelVsmPageResident(extra, 3.0f, px, py, 0.0f, 1.0f, 0.0f, 0.0f)) {
                                ++residentChecked;
                            }
                            const float v = static_cast<float>(rg[pIdx * 2u]) / 255.0f;
                            minVis = std::min(minVis, v);
                            ++checked;
                        }
                    }
                    const uint32_t ctrlPx = static_cast<uint32_t>(((6.5f / 10.0f) * 0.5f + 0.5f) * float(kS8W));
                    const uint32_t ctrlPy = static_cast<uint32_t>(((-3.0f / 10.0f) * 0.5f + 0.5f) * float(kS8H));
                    const size_t ctrlIdx = size_t{ctrlPy} * kS8W + ctrlPx;
                    CHECK(extra.SurfaceValid[ctrlIdx] != 0u);
                    CHECK(isPixelVsmPageResident(extra, 3.0f, ctrlPx, ctrlPy, 0.0f, 1.0f, 0.0f, 0.0f));
                    const float ctrlVis = static_cast<float>(rg[ctrlIdx * 2u]) / 255.0f;
                    std::printf("world_depth_test: %s Suite8.2b 10deg grazing minVis=%.4f (%u/%u resident px) ctrlVis=%.4f\n",
                                backendName, minVis, residentChecked, checked, ctrlVis);
                    CHECK(checked >= 2500u && residentChecked == checked && minVis > 0.98f);
                    CHECK(ctrlVis < 0.10f);
                }

                // 8.2c: 3.5 deg sunrise grazing flat ground (rawNL ~ 0.061) zero acne + vertical wall real shadow.
                {
                    const float elev = 3.5f * 3.14159265f / 180.0f;
                    const float sun35Deg[3]{0.0f, std::sin(elev), std::cos(elev)};
                    std::vector<uint8_t> bytes;
                    luciora_terrain_section_desc secFlat{}, secWall{};
                    const QuadSpec qFlat{
                        .Pos = {{{-10.0f, 0.0f, -4.0f}, {10.0f, 0.0f, -4.0f}, {10.0f, 0.0f, -16.0f}, {-10.0f, 0.0f, -16.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qWall{
                        .Pos = {{{-2.0f, 0.0f, -3.0f}, {2.0f, 0.0f, -3.0f}, {2.0f, 3.0f, -3.0f}, {-2.0f, 3.0f, -3.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    CHECK(makeLitSection(bytes, 1u, {-10, 0, -16}, {&qFlat, 1u}, 0u, 240u, secFlat));
                    CHECK(makeLitSection(bytes, 2u, {-2, 0, -3}, {&qWall, 1u}, 0u, 240u, secWall));
                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    const luciora_terrain_section_desc secs[]{secFlat, secWall};
                    const uint32_t visFlatOnly[]{1u};
                    const auto sceneBytes = makeS8SceneBytes(822u, 3.0f, sun35Deg, &pageBuf, secs, visFlatOnly);
                    std::vector<uint8_t> rg;
                    S8ResolveExtra extra{};
                    CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = true},
                                               true, rg, &extra));
                    auto samplePairAt = [&](float wx, float wz, bool& outValid, bool& outResident) {
                        const float d = -wz;
                        const float ndcX = wx / d;
                        const float ndcY = -3.0f / d;
                        const uint32_t px = static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                        const uint32_t py = static_cast<uint32_t>(std::clamp((ndcY * 0.5f + 0.5f) * float(kS8H), 0.0f, float(kS8H - 1u)));
                        const size_t pIdx = size_t{py} * kS8W + px;
                        outValid = extra.SurfaceValid[pIdx] != 0u;
                        outResident = outValid && isPixelVsmPageResident(extra, 3.0f, px, py, 0.0f, 1.0f, 0.0f, 0.0f);
                        return std::pair<float, float>{float(rg[pIdx * 2u]) / 255.0f, float(rg[pIdx * 2u + 1u]) / 255.0f};
                    };
                    uint32_t litChecked = 0u;
                    uint32_t litResident = 0u;
                    float minLitVis = 1.0f;
                    float minContact = 1.0f;
                    float failX = 0.0f, failZ = 0.0f;
                    for (float wz : {-8.0f, -9.0f, -10.0f, -11.0f, -12.0f}) {
                        for (float wx = -7.0f; wx <= -4.0f; wx += 0.25f) {
                            bool valid = false, resident = false;
                            const auto [v, c] = samplePairAt(wx, wz, valid, resident);
                            if (!valid) continue;
                            if (resident) ++litResident;
                            if (v < minLitVis) {
                                minLitVis = v;
                                minContact = c;
                                failX = wx;
                                failZ = wz;
                            }
                            ++litChecked;
                        }
                        for (float wx = 4.0f; wx <= 7.0f; wx += 0.25f) {
                            bool valid = false, resident = false;
                            const auto [v, c] = samplePairAt(wx, wz, valid, resident);
                            if (!valid) continue;
                            if (resident) ++litResident;
                            if (v < minLitVis) {
                                minLitVis = v;
                                minContact = c;
                                failX = wx;
                                failZ = wz;
                            }
                            ++litChecked;
                        }
                    }
                    bool umbraValid = false, umbraResident = false;
                    const float umbraVis = samplePairAt(0.0f, -10.0f, umbraValid, umbraResident).first;
                    std::printf("world_depth_test: %s Suite8.2c 3.5deg sunrise minLitVis=%.4f contact=%.4f at (%.2f,%.2f) (%u/%u resident px) umbraVis=%.4f\n",
                                backendName, minLitVis, minContact, failX, failZ, litResident, litChecked, umbraVis);
                    CHECK(litChecked >= 120u && litResident == litChecked && minLitVis > 0.98f);
                    CHECK(umbraValid && umbraResident && umbraVis < 0.05f);
                }

                // 8.2d: 0.716 deg extreme horizon sunrise (normalize(1, 0.0125, 0), slope ~ 80) across a 64 m+
                // open flat plain stays 100% acne-free (including pixel (153, 67)) with active control wall shadow.
                {
                    const float invLen = 1.0f / std::sqrt(1.0f + 0.0125f * 0.0125f);
                    const float sun07Deg[3]{1.0f * invLen, 0.0125f * invLen, 0.0f};
                    std::vector<uint8_t> bytes;
                    std::vector<luciora_terrain_section_desc> secs;
                    std::vector<uint32_t> visIds;
                    uint32_t nextId = 1u;
                    for (int32_t z0 : {-20, -36}) {
                        for (int32_t x0 = -16; x0 <= 64; x0 += 16) {
                            const float fx0 = float(x0);
                            const float fx1 = float(x0 + 16);
                            const float fz0 = float(z0 + 16);
                            const float fz1 = float(z0);
                            const QuadSpec qTile{
                                .Pos = {{{fx0, 0.0f, fz0}, {fx1, 0.0f, fz0}, {fx1, 0.0f, fz1}, {fx0, 0.0f, fz1}}},
                                .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                .R = 255u,
                                .G = 255u,
                                .B = 255u,
                                .Alpha = 255u};
                            luciora_terrain_section_desc sec{};
                            CHECK(makeLitSection(bytes, nextId, {x0, 0, z0}, {&qTile, 1u}, 0u, 240u, sec));
                            secs.push_back(sec);
                            visIds.push_back(nextId);
                            ++nextId;
                        }
                    }
                    // Control wall at x = 12, z in [-30, -24], y in [0, 3] casting shadow toward -X at z = -27.
                    const QuadSpec qCtrlWall{
                        .Pos = {{{12.0f, 0.0f, -24.0f}, {12.0f, 3.0f, -24.0f}, {12.0f, 3.0f, -30.0f}, {12.0f, 0.0f, -30.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    luciora_terrain_section_desc secCtrl{};
                    CHECK(makeLitSection(bytes, nextId, {12, 0, -30}, {&qCtrlWall, 1u}, 0u, 240u, secCtrl));
                    secs.push_back(secCtrl);

                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    const auto sceneBytes = makeS8SceneBytes(823u, 3.0f, sun07Deg, &pageBuf, secs, visIds);
                    std::vector<uint8_t> rg;
                    S8ResolveExtra extra{};
                    CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = true},
                                               true, rg, &extra));
                    uint32_t checked = 0u;
                    uint32_t residentChecked = 0u;
                    float minVis = 1.0f;
                    for (uint32_t py = 58u; py <= 96u; ++py) {
                        for (uint32_t px = 96u; px <= 176u; ++px) {
                            const size_t pIdx = size_t{py} * kS8W + px;
                            if (extra.SurfaceValid[pIdx] == 0u) continue;
                            if (isPixelVsmPageResident(extra, 3.0f, px, py, 0.0f, 1.0f, 0.0f, 0.0f)) {
                                ++residentChecked;
                            }
                            const float v = static_cast<float>(rg[pIdx * 2u]) / 255.0f;
                            minVis = std::min(minVis, v);
                            ++checked;
                        }
                    }
                    const size_t px153_67 = size_t{67u} * kS8W + 153u;
                    CHECK(extra.SurfaceValid[px153_67] != 0u);
                    CHECK(isPixelVsmPageResident(extra, 3.0f, 153u, 67u, 0.0f, 1.0f, 0.0f, 0.0f));
                    const float vis153_67 = static_cast<float>(rg[px153_67 * 2u]) / 255.0f;

                    const uint32_t ctrlPx = static_cast<uint32_t>(((4.0f / 27.0f) * 0.5f + 0.5f) * float(kS8W));
                    const uint32_t ctrlPy = static_cast<uint32_t>(((-3.0f / 27.0f) * 0.5f + 0.5f) * float(kS8H));
                    const size_t ctrlIdx = size_t{ctrlPy} * kS8W + ctrlPx;
                    CHECK(extra.SurfaceValid[ctrlIdx] != 0u);
                    CHECK(isPixelVsmPageResident(extra, 3.0f, ctrlPx, ctrlPy, 0.0f, 1.0f, 0.0f, 0.0f));
                    const float ctrlVis = static_cast<float>(rg[ctrlIdx * 2u]) / 255.0f;

                    // Near-wall umbra beyond contact-shadow reach (including pixel (180, 112) at ~1.84 m from x=12 wall)
                    // must remain solidly occluded without grazing slope-bias light leaks.
                    const size_t px180_112 = size_t{112u} * kS8W + 180u;
                    CHECK(extra.SurfaceValid[px180_112] != 0u);
                    CHECK(isPixelVsmPageResident(extra, 3.0f, 180u, 112u, 0.0f, 1.0f, 0.0f, 0.0f));
                    const float vis180_112 = static_cast<float>(rg[px180_112 * 2u]) / 255.0f;
                    uint32_t nearWallChecked = 0u;
                    uint32_t nearWallResident = 0u;
                    float maxNearWallVis = 0.0f;
                    for (uint32_t py = 106u; py <= 114u; ++py) {
                        const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                        const float dist = -3.0f / ndcY;
                        const float wz = -dist;
                        if (wz < -29.5f || wz > -24.5f) continue;
                        for (uint32_t px = 160u; px <= 186u; ++px) {
                            const float ndcX = ((float(px) + 0.5f) / float(kS8W)) * 2.0f - 1.0f;
                            const float wx = ndcX * dist;
                            if (wx < 6.0f || wx > 11.3f) continue;
                            const size_t pIdx = size_t{py} * kS8W + px;
                            if (extra.SurfaceValid[pIdx] == 0u) continue;
                            if (isPixelVsmPageResident(extra, 3.0f, px, py, 0.0f, 1.0f, 0.0f, 0.0f)) {
                                ++nearWallResident;
                            }
                            maxNearWallVis = std::max(maxNearWallVis, float(rg[pIdx * 2u]) / 255.0f);
                            ++nearWallChecked;
                        }
                    }
                    std::printf("world_depth_test: %s Suite8.2d 0.716deg sunrise minVis=%.4f px(153,67)=%.4f (%u/%u resident px) ctrlVis=%.4f px(180,112)=%.4f nearWallMax=%.4f (%u/%u)\n",
                                backendName, minVis, vis153_67, residentChecked, checked, ctrlVis, vis180_112, maxNearWallVis, nearWallResident, nearWallChecked);
                    CHECK(vis153_67 > 0.98f);
                    CHECK(checked >= 1500u && residentChecked == checked && minVis > 0.98f);
                    CHECK(ctrlVis < 0.20f);
                    CHECK(vis180_112 < 0.05f);
                    CHECK(nearWallChecked >= 60u && nearWallResident == nearWallChecked && maxNearWallVis < 0.10f);

                    // 8.2d-ii: Shifted near wall at x = 10 across sub-texel VSM phases (including pixel (168, 114)
                    // at ~1.00 m from wall, beyond 0.55 m contact shadow reach) stays solidly occluded while open
                    // 0.716 deg grazing ground remains 100% acne-free.
                    {
                        std::vector<uint8_t> bytesW10;
                        std::vector<luciora_terrain_section_desc> secsW10;
                        std::vector<uint32_t> visIdsW10;
                        uint32_t nextW10Id = 1u;
                        for (int32_t z0 : {-20, -36}) {
                            for (int32_t x0 = -16; x0 <= 64; x0 += 16) {
                                const QuadSpec qTile{
                                    .Pos = {{{float(x0), 0.0f, float(z0 + 16)},
                                             {float(x0 + 16), 0.0f, float(z0 + 16)},
                                             {float(x0 + 16), 0.0f, float(z0)},
                                             {float(x0), 0.0f, float(z0)}}},
                                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                    .R = 255u,
                                    .G = 255u,
                                    .B = 255u,
                                    .Alpha = 255u};
                                luciora_terrain_section_desc sec{};
                                CHECK(makeLitSection(bytesW10, nextW10Id, {x0, 0, z0}, {&qTile, 1u}, 0u, 240u, sec));
                                secsW10.push_back(sec);
                                visIdsW10.push_back(nextW10Id);
                                ++nextW10Id;
                            }
                        }
                        const QuadSpec qWall10{
                            .Pos = {{{10.0f, 0.0f, -24.0f}, {10.0f, 3.0f, -24.0f}, {10.0f, 3.0f, -30.0f}, {10.0f, 0.0f, -30.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        luciora_terrain_section_desc secWall10{};
                        CHECK(makeLitSection(bytesW10, nextW10Id, {10, 0, -30}, {&qWall10, 1u}, 0u, 240u, secWall10));
                        secsW10.push_back(secWall10);

                        auto pageBufW10 = makePageBuf(bytesW10);
                        CHECK(pageBufW10.Gpu);
                        const auto sceneW10 = makeS8SceneBytes(8231u, 3.0f, sun07Deg, &pageBufW10, secsW10, visIdsW10);
                        std::vector<uint8_t> rgW10;
                        S8ResolveExtra extraW10{};
                        CHECK(runShadowResolveCase(bytesW10, &pageBufW10, sceneW10,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = true},
                                                   true, rgW10, &extraW10));
                        const size_t px168_114 = size_t{114u} * kS8W + 168u;
                        CHECK(extraW10.SurfaceValid[px168_114] != 0u);
                        CHECK(isPixelVsmPageResident(extraW10, 3.0f, 168u, 114u, 0.0f, 1.0f, 0.0f, 0.0f));
                        const float vis168_114 = static_cast<float>(rgW10[px168_114 * 2u]) / 255.0f;

                        uint32_t nw10Checked = 0u;
                        uint32_t nw10Resident = 0u;
                        float maxNw10Vis = 0.0f;
                        for (uint32_t py = 106u; py <= 114u; ++py) {
                            const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                            const float dist = -3.0f / ndcY;
                            const float wz = -dist;
                            if (wz < -29.5f || wz > -24.5f) continue;
                            for (uint32_t px = 152u; px <= 180u; ++px) {
                                const float ndcX = ((float(px) + 0.5f) / float(kS8W)) * 2.0f - 1.0f;
                                const float wx = ndcX * dist;
                                if (wx < 4.0f || wx > 9.3f) continue;
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (extraW10.SurfaceValid[pIdx] == 0u) continue;
                                if (isPixelVsmPageResident(extraW10, 3.0f, px, py, 0.0f, 1.0f, 0.0f, 0.0f)) {
                                    ++nw10Resident;
                                }
                                maxNw10Vis = std::max(maxNw10Vis, float(rgW10[pIdx * 2u]) / 255.0f);
                                ++nw10Checked;
                            }
                        }
                        std::printf("world_depth_test: %s Suite8.2d-wall10 px(168,114)=%.4f nearWallMax=%.4f (%u/%u)\n",
                                    backendName, vis168_114, maxNw10Vis, nw10Resident, nw10Checked);
                        CHECK(vis168_114 < 0.05f);
                        CHECK(nw10Checked >= 60u && nw10Resident == nw10Checked && maxNw10Vis < 0.10f);

                        // Hard 4-tap PCF ("pcss": false, contact shadows disabled) at 0.573 deg horizon sunrise
                        // keeps all 63 near-wall pixels (including (161, 113)) solidly occluded without grazing leaks (ISSUE-23).
                        const float invLen057W = 1.0f / std::sqrt(1.0f + 0.01f * 0.01f);
                        const float sun057W[3]{1.0f * invLen057W, 0.01f * invLen057W, 0.0f};
                        const auto sceneW10Hard = makeS8SceneBytes(8240u, 3.0f, sun057W, &pageBufW10, secsW10, visIdsW10);
                        std::vector<uint8_t> rgW10Hard;
                        S8ResolveExtra exW10Hard{};
                        CHECK(runShadowResolveCase(bytesW10, &pageBufW10, sceneW10Hard,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rgW10Hard, &exW10Hard));
                        const size_t px161_113 = size_t{113u} * kS8W + 161u;
                        CHECK(exW10Hard.SurfaceValid[px161_113] != 0u);
                        CHECK(isPixelVsmPageResident(exW10Hard, 3.0f, 161u, 113u, 0.0f, 1.0f, 0.0f, 0.0f));
                        const float visHard161_113 = static_cast<float>(rgW10Hard[px161_113 * 2u]) / 255.0f;
                        uint32_t nw10HardChecked = 0u;
                        uint32_t nw10HardResident = 0u;
                        float maxNw10HardVis = 0.0f;
                        for (uint32_t py = 106u; py <= 114u; ++py) {
                            const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                            const float dist = -3.0f / ndcY;
                            const float wz = -dist;
                            if (wz < -29.5f || wz > -24.5f) continue;
                            for (uint32_t px = 152u; px <= 180u; ++px) {
                                const float ndcX = ((float(px) + 0.5f) / float(kS8W)) * 2.0f - 1.0f;
                                const float wx = ndcX * dist;
                                if (wx < 4.0f || wx > 9.3f) continue;
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (exW10Hard.SurfaceValid[pIdx] == 0u) continue;
                                if (isPixelVsmPageResident(exW10Hard, 3.0f, px, py, 0.0f, 1.0f, 0.0f, 0.0f)) {
                                    ++nw10HardResident;
                                }
                                maxNw10HardVis = std::max(maxNw10HardVis, float(rgW10Hard[pIdx * 2u]) / 255.0f);
                                ++nw10HardChecked;
                            }
                        }
                        std::printf("world_depth_test: %s Suite8.2d-wall10-hard057 px(161,113)=%.4f nearWallMax=%.4f (%u/%u)\n",
                                    backendName, visHard161_113, maxNw10HardVis, nw10HardResident, nw10HardChecked);
                        CHECK(visHard161_113 < 0.05f);
                        CHECK(nw10HardChecked >= 60u && nw10HardResident == nw10HardChecked && maxNw10HardVis < 0.05f);
                    }

                    // 8.2d-iii: Continuous horizontal y = 1 m opaque overhang (x in [8, 152], z in [-20, -4]) under
                    // 0.716 deg sunrise casts a leak-free full umbra across all 3159 ground pixels (including (103, 77)).
                    {
                        std::vector<uint8_t> bytesCeil;
                        std::vector<luciora_terrain_section_desc> secsCeil;
                        std::vector<uint32_t> visIdsCeil;
                        uint32_t nextCeilId = 1u;
                        for (int32_t z0 : {-20, -36}) {
                            for (int32_t x0 = -16; x0 <= 64; x0 += 16) {
                                const QuadSpec qTile{
                                    .Pos = {{{float(x0), 0.0f, float(z0 + 16)},
                                             {float(x0 + 16), 0.0f, float(z0 + 16)},
                                             {float(x0 + 16), 0.0f, float(z0)},
                                             {float(x0), 0.0f, float(z0)}}},
                                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                    .R = 255u,
                                    .G = 255u,
                                    .B = 255u,
                                    .Alpha = 255u};
                                luciora_terrain_section_desc sec{};
                                CHECK(makeLitSection(bytesCeil, nextCeilId, {x0, 0, z0}, {&qTile, 1u}, 0u, 240u, sec));
                                secsCeil.push_back(sec);
                                visIdsCeil.push_back(nextCeilId);
                                ++nextCeilId;
                            }
                        }
                        for (int32_t x0 = 8; x0 < 152; x0 += 16) {
                            const QuadSpec qCeil{
                                .Pos = {{{float(x0), 1.0f, -4.0f},
                                         {float(x0 + 16), 1.0f, -4.0f},
                                         {float(x0 + 16), 1.0f, -20.0f},
                                         {float(x0), 1.0f, -20.0f}}},
                                .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                .R = 180u,
                                .G = 180u,
                                .B = 180u,
                                .Alpha = 255u};
                            luciora_terrain_section_desc sec{};
                            CHECK(makeLitSection(bytesCeil, nextCeilId, {x0, 0, -20}, {&qCeil, 1u}, 0u, 240u, sec));
                            secsCeil.push_back(sec);
                            ++nextCeilId;
                        }
                        auto pageBufCeil = makePageBuf(bytesCeil);
                        CHECK(pageBufCeil.Gpu);
                        const auto sceneCeil = makeS8SceneBytes(8232u, 3.0f, sun07Deg, &pageBufCeil, secsCeil, visIdsCeil);
                        std::vector<uint8_t> rgCeil;
                        S8ResolveExtra extraCeil{};
                        CHECK(runShadowResolveCase(bytesCeil, &pageBufCeil, sceneCeil,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgCeil, &extraCeil));

                        const size_t px103_77 = size_t{77u} * kS8W + 103u;
                        CHECK(extraCeil.SurfaceValid[px103_77] != 0u);
                        CHECK(isPixelVsmPageResident(extraCeil, 3.0f, 103u, 77u, 0.0f, 1.0f, 0.0f, 0.0f));
                        const float vis103_77 = static_cast<float>(rgCeil[px103_77 * 2u]) / 255.0f;

                        uint32_t ceilChecked = 0u;
                        uint32_t ceilResident = 0u;
                        float maxCeilVis = 0.0f;
                        float sumCeilVis = 0.0f;
                        for (uint32_t py = 58u; py <= 96u; ++py) {
                            for (uint32_t px = 96u; px <= 176u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (extraCeil.SurfaceValid[pIdx] == 0u) continue;
                                if (isPixelVsmPageResident(extraCeil, 3.0f, px, py, 0.0f, 1.0f, 0.0f, 0.0f)) {
                                    ++ceilResident;
                                }
                                const float v = static_cast<float>(rgCeil[pIdx * 2u]) / 255.0f;
                                maxCeilVis = std::max(maxCeilVis, v);
                                sumCeilVis += v;
                                ++ceilChecked;
                            }
                        }
                        const float avgCeilVis = sumCeilVis / float(std::max(ceilChecked, 1u));
                        std::printf("world_depth_test: %s Suite8.2d-overhang px(103,77)=%.4f avgVis=%.5f maxVis=%.4f (%u/%u)\n",
                                    backendName, vis103_77, avgCeilVis, maxCeilVis, ceilResident, ceilChecked);
                        CHECK(vis103_77 < 0.02f);
                        CHECK(ceilChecked >= 3000u && ceilResident == ceilChecked && maxCeilVis < 0.02f && avgCeilVis < 0.005f);
                    }

                    // 8.2d-iv: Sub-0.6 deg extreme horizon sunrise (normalize(1, 0.01, 0), ~0.573 deg, invCosFull = 500)
                    // with extended y = 1 m continuous overhang (x in [8, 200]) casts a leak-free full umbra across all
                    // 3159 ground pixels (including pixel (119, 84)) while open 0.573 deg ground stays 100% acne-free.
                    {
                        const float invLen057 = 1.0f / std::sqrt(1.0f + 0.01f * 0.01f);
                        const float sun057Deg[3]{1.0f * invLen057, 0.01f * invLen057, 0.0f};
                        std::vector<uint8_t> bytesCeil057;
                        std::vector<luciora_terrain_section_desc> secsCeil057;
                        std::vector<uint32_t> visIdsCeil057;
                        uint32_t nextCeil057Id = 1u;
                        for (int32_t z0 : {-20, -36}) {
                            for (int32_t x0 = -16; x0 <= 64; x0 += 16) {
                                const QuadSpec qTile{
                                    .Pos = {{{float(x0), 0.0f, float(z0 + 16)},
                                             {float(x0 + 16), 0.0f, float(z0 + 16)},
                                             {float(x0 + 16), 0.0f, float(z0)},
                                             {float(x0), 0.0f, float(z0)}}},
                                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                    .R = 255u,
                                    .G = 255u,
                                    .B = 255u,
                                    .Alpha = 255u};
                                luciora_terrain_section_desc sec{};
                                CHECK(makeLitSection(bytesCeil057, nextCeil057Id, {x0, 0, z0}, {&qTile, 1u}, 0u, 240u, sec));
                                secsCeil057.push_back(sec);
                                visIdsCeil057.push_back(nextCeil057Id);
                                ++nextCeil057Id;
                            }
                        }
                        auto pageBufPlain057 = makePageBuf(bytesCeil057);
                        CHECK(pageBufPlain057.Gpu);
                        const auto scenePlain057 = makeS8SceneBytes(8233u, 3.0f, sun057Deg, &pageBufPlain057, secsCeil057, visIdsCeil057);
                        std::vector<uint8_t> rgPlain057;
                        S8ResolveExtra extraPlain057{};
                        CHECK(runShadowResolveCase(bytesCeil057, &pageBufPlain057, scenePlain057,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = true},
                                                   true, rgPlain057, &extraPlain057));

                        for (int32_t x0 = 8; x0 < 200; x0 += 16) {
                            const QuadSpec qCeil{
                                .Pos = {{{float(x0), 1.0f, -4.0f},
                                         {float(x0 + 16), 1.0f, -4.0f},
                                         {float(x0 + 16), 1.0f, -20.0f},
                                         {float(x0), 1.0f, -20.0f}}},
                                .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                .R = 180u,
                                .G = 180u,
                                .B = 180u,
                                .Alpha = 255u};
                            luciora_terrain_section_desc sec{};
                            CHECK(makeLitSection(bytesCeil057, nextCeil057Id, {x0, 0, -20}, {&qCeil, 1u}, 0u, 240u, sec));
                            secsCeil057.push_back(sec);
                            ++nextCeil057Id;
                        }
                        auto pageBufCeil057 = makePageBuf(bytesCeil057);
                        CHECK(pageBufCeil057.Gpu);
                        const auto sceneCeil057 = makeS8SceneBytes(8234u, 3.0f, sun057Deg, &pageBufCeil057, secsCeil057, visIdsCeil057);
                        std::vector<uint8_t> rgCeil057;
                        S8ResolveExtra extraCeil057{};
                        CHECK(runShadowResolveCase(bytesCeil057, &pageBufCeil057, sceneCeil057,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgCeil057, &extraCeil057));

                        const size_t px119_84 = size_t{84u} * kS8W + 119u;
                        CHECK(extraCeil057.SurfaceValid[px119_84] != 0u);
                        CHECK(isPixelVsmPageResident(extraCeil057, 3.0f, 119u, 84u, 0.0f, 1.0f, 0.0f, 0.0f));
                        const float vis119_84 = static_cast<float>(rgCeil057[px119_84 * 2u]) / 255.0f;

                        uint32_t c057Checked = 0u;
                        uint32_t c057Resident = 0u;
                        float minPlain057Vis = 1.0f;
                        float maxCeil057Vis = 0.0f;
                        float sumCeil057Vis = 0.0f;
                        for (uint32_t py = 58u; py <= 96u; ++py) {
                            for (uint32_t px = 96u; px <= 176u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (extraCeil057.SurfaceValid[pIdx] == 0u) continue;
                                if (isPixelVsmPageResident(extraCeil057, 3.0f, px, py, 0.0f, 1.0f, 0.0f, 0.0f)) {
                                    ++c057Resident;
                                }
                                minPlain057Vis = std::min(minPlain057Vis, float(rgPlain057[pIdx * 2u]) / 255.0f);
                                const float v = static_cast<float>(rgCeil057[pIdx * 2u]) / 255.0f;
                                maxCeil057Vis = std::max(maxCeil057Vis, v);
                                sumCeil057Vis += v;
                                ++c057Checked;
                            }
                        }
                        const float avgCeil057Vis = sumCeil057Vis / float(std::max(c057Checked, 1u));
                        std::printf("world_depth_test: %s Suite8.2d-overhang057 plainMin=%.4f px(119,84)=%.4f avgVis=%.5f maxVis=%.4f (%u/%u)\n",
                                    backendName, minPlain057Vis, vis119_84, avgCeil057Vis, maxCeil057Vis, c057Resident, c057Checked);
                        CHECK(minPlain057Vis > 0.98f);
                        CHECK(vis119_84 < 0.02f);
                        CHECK(c057Checked >= 3000u && c057Resident == c057Checked && maxCeil057Vis < 0.02f && avgCeil057Vis < 0.005f);
                    }

                    // 8.2d-v: Open diagonal y = x slope at cosNL ~ 0.00177 (< 0.002) stays 100% acne-free (ISSUE-21),
                    // while y = 11x/16 slope + parallel y = 11x/16 + 1 overhang under normalize(327, 230, 0)
                    // casts a leak-free full umbra under PackOct8 normal quantization (ISSUE-20).
                    {
                        const float invLen21 = 1.0f / std::sqrt(282.0f * 282.0f + 283.0f * 283.0f);
                        const float sun21[3]{282.0f * invLen21, 283.0f * invLen21, 0.0f};
                        const float invS2 = 1.0f / std::sqrt(2.0f);
                        std::vector<uint8_t> bytes21;
                        luciora_terrain_section_desc secSlope21{};
                        const QuadSpec qSlope21{
                            .Pos = {{{-4.0f, -4.0f, -4.0f},
                                     {12.0f, 12.0f, -4.0f},
                                     {12.0f, 12.0f, -16.0f},
                                     {-4.0f, -4.0f, -16.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 255u,
                            .G = 255u,
                            .B = 255u,
                            .Alpha = 255u};
                        CHECK(makeLitSection(bytes21, 1u, {-4, -4, -16}, {&qSlope21, 1u}, 0u, 240u, secSlope21));
                        auto pb21 = makePageBuf(bytes21);
                        CHECK(pb21.Gpu);
                        const luciora_terrain_section_desc secs21[]{secSlope21};
                        const uint32_t vis21[]{1u};
                        const auto sc21 = makeS8SceneBytes(8235u, 3.0f, sun21, &pb21, secs21, vis21);
                        std::vector<uint8_t> rg21;
                        S8ResolveExtra ex21{};
                        CHECK(runShadowResolveCase(bytes21, &pb21, sc21,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg21, &ex21));
                        const size_t px99_68 = size_t{68u} * kS8W + 99u;
                        CHECK(ex21.SurfaceValid[px99_68] != 0u);
                        CHECK(isPixelVsmPageResident(ex21, 3.0f, 99u, 68u, -invS2, invS2, 0.0f, 0.0f));
                        const float v99_68 = static_cast<float>(rg21[px99_68 * 2u]) / 255.0f;
                        uint32_t s21Checked = 0u;
                        uint32_t s21Resident = 0u;
                        float minVis21 = 1.0f;
                        for (uint32_t py = 60u; py <= 108u; ++py) {
                            for (uint32_t px = 90u; px <= 172u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (ex21.SurfaceValid[pIdx] == 0u) continue;
                                if (isPixelVsmPageResident(ex21, 3.0f, px, py, -invS2, invS2, 0.0f, 0.0f)) {
                                    ++s21Resident;
                                }
                                minVis21 = std::min(minVis21, float(rg21[pIdx * 2u]) / 255.0f);
                                ++s21Checked;
                            }
                        }

                        const float invLen20 = 1.0f / std::sqrt(327.0f * 327.0f + 230.0f * 230.0f);
                        const float sun20[3]{327.0f * invLen20, 230.0f * invLen20, 0.0f};
                        const float n20X = -11.0f / std::sqrt(377.0f);
                        const float n20Y = 16.0f / std::sqrt(377.0f);
                        std::vector<uint8_t> bytes20;
                        std::vector<luciora_terrain_section_desc> secs20;
                        std::vector<uint32_t> visIds20;
                        uint32_t next20Id = 1u;
                        for (int32_t z0 : {-20, -36}) {
                            for (int32_t k = -1; k <= 2; ++k) {
                                const int32_t x0 = k * 16;
                                const int32_t y0 = k * 11;
                                const QuadSpec qTile{
                                    .Pos = {{{float(x0), float(y0), float(z0 + 16)},
                                             {float(x0 + 16), float(y0 + 11), float(z0 + 16)},
                                             {float(x0 + 16), float(y0 + 11), float(z0)},
                                             {float(x0), float(y0), float(z0)}}},
                                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                    .R = 255u,
                                    .G = 255u,
                                    .B = 255u,
                                    .Alpha = 255u};
                                luciora_terrain_section_desc sec{};
                                CHECK(makeLitSection(bytes20, next20Id, {x0, y0, z0}, {&qTile, 1u}, 0u, 240u, sec));
                                secs20.push_back(sec);
                                visIds20.push_back(next20Id);
                                ++next20Id;
                            }
                        }
                        auto pb20Open = makePageBuf(bytes20);
                        CHECK(pb20Open.Gpu);
                        const auto sc20Open = makeS8SceneBytes(8236u, 3.0f, sun20, &pb20Open, secs20, visIds20);
                        std::vector<uint8_t> rg20Open;
                        S8ResolveExtra ex20Open{};
                        CHECK(runShadowResolveCase(bytes20, &pb20Open, sc20Open,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg20Open, &ex20Open));

                        for (int32_t k = 0; k < 10; ++k) {
                            const int32_t x0 = k * 16;
                            const int32_t y0 = k * 11;
                            const QuadSpec qOver{
                                .Pos = {{{float(x0), float(y0 + 1), -4.0f},
                                         {float(x0 + 16), float(y0 + 12), -4.0f},
                                         {float(x0 + 16), float(y0 + 12), -20.0f},
                                         {float(x0), float(y0 + 1), -20.0f}}},
                                .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                .R = 180u,
                                .G = 180u,
                                .B = 180u,
                                .Alpha = 255u};
                            luciora_terrain_section_desc sec{};
                            CHECK(makeLitSection(bytes20, next20Id, {x0, y0, -20}, {&qOver, 1u}, 0u, 240u, sec));
                            secs20.push_back(sec);
                            ++next20Id;
                        }
                        auto pb20Over = makePageBuf(bytes20);
                        CHECK(pb20Over.Gpu);
                        const auto sc20Over = makeS8SceneBytes(8237u, 3.0f, sun20, &pb20Over, secs20, visIds20);
                        std::vector<uint8_t> rg20Over;
                        S8ResolveExtra ex20Over{};
                        CHECK(runShadowResolveCase(bytes20, &pb20Over, sc20Over,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg20Over, &ex20Over));

                        const size_t px20_119_84 = size_t{84u} * kS8W + 119u;
                        CHECK(ex20Over.SurfaceValid[px20_119_84] != 0u);
                        CHECK(isPixelVsmPageResident(ex20Over, 3.0f, 119u, 84u, n20X, n20Y, 0.0f, 0.0f));
                        const float v20Open119_84 = static_cast<float>(rg20Open[px20_119_84 * 2u]) / 255.0f;
                        const float v20Over119_84 = static_cast<float>(rg20Over[px20_119_84 * 2u]) / 255.0f;
                        uint32_t s20Checked = 0u;
                        uint32_t s20Resident = 0u;
                        float minOpen20 = 1.0f;
                        float maxOver20 = 0.0f;
                        for (uint32_t py = 76u; py <= 88u; ++py) {
                            for (uint32_t px = 112u; px <= 148u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (ex20Over.SurfaceValid[pIdx] == 0u) continue;
                                if (isPixelVsmPageResident(ex20Over, 3.0f, px, py, n20X, n20Y, 0.0f, 0.0f)) {
                                    ++s20Resident;
                                }
                                minOpen20 = std::min(minOpen20, float(rg20Open[pIdx * 2u]) / 255.0f);
                                maxOver20 = std::max(maxOver20, float(rg20Over[pIdx * 2u]) / 255.0f);
                                ++s20Checked;
                            }
                        }
                        std::printf("world_depth_test: %s Suite8.2d-slopeGrazing y=x(px(99,68)=%.4f min=%.4f %u/%u) y=11x/16(px(119,84)=%.4f->%.4f openMin=%.4f overMax=%.4f %u/%u)\n",
                                    backendName, v99_68, minVis21, s21Resident, s21Checked,
                                    v20Open119_84, v20Over119_84, minOpen20, maxOver20, s20Resident, s20Checked);
                        CHECK(v99_68 > 0.98f && s21Checked >= 1500u && s21Resident == s21Checked && minVis21 > 0.98f);
                        CHECK(v20Open119_84 > 0.98f && v20Over119_84 < 0.02f);
                        CHECK(s20Checked >= 350u && s20Resident == s20Checked && minOpen20 > 0.98f && maxOver20 < 0.02f);

                        // Dual-axis grazing slope y = 11x/16 - (z + 8)/16 + parallel +0.5 m overhang under
                        // normalize(328, 229, 0) (cosNL_dec ~ 0.00109, single-point perpH < 0, ISSUE-20)
                        // plus open dual-axis slope y = (14x + 13z)/16 under 4-tap hard PCF ("pcss": false, ISSUE-22).
                        const float invLen20B = 1.0f / std::sqrt(328.0f * 328.0f + 229.0f * 229.0f);
                        const float sun20B[3]{328.0f * invLen20B, 229.0f * invLen20B, 0.0f};
                        const float invN20B = 1.0f / std::sqrt(378.0f);
                        const float n20BX = -11.0f * invN20B;
                        const float n20BY = 16.0f * invN20B;
                        const float n20BZ = 1.0f * invN20B;
                        const float d20B = -8.0f * invN20B;
                        auto evalY20B = [](float x, float z) {
                            return (11.0f * x - (z + 8.0f)) * (1.0f / 16.0f);
                        };
                        std::vector<uint8_t> bytes20B;
                        std::vector<luciora_terrain_section_desc> secs20B;
                        std::vector<uint32_t> visIds20B;
                        uint32_t next20BId = 1u;
                        for (int32_t z0 : {-20, -36}) {
                            for (int32_t k = -1; k <= 2; ++k) {
                                const int32_t x0 = k * 16;
                                const int32_t y0 = k * 11;
                                const float fx0 = float(x0);
                                const float fx1 = float(x0 + 16);
                                const float fz0 = float(z0 + 16);
                                const float fz1 = float(z0);
                                const QuadSpec qTile{
                                    .Pos = {{{fx0, evalY20B(fx0, fz0), fz0},
                                             {fx1, evalY20B(fx1, fz0), fz0},
                                             {fx1, evalY20B(fx1, fz1), fz1},
                                             {fx0, evalY20B(fx0, fz1), fz1}}},
                                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                    .R = 255u,
                                    .G = 255u,
                                    .B = 255u,
                                    .Alpha = 255u};
                                luciora_terrain_section_desc sec{};
                                CHECK(makeLitSection(bytes20B, next20BId, {x0, y0, z0}, {&qTile, 1u}, 0u, 240u, sec));
                                secs20B.push_back(sec);
                                visIds20B.push_back(next20BId);
                                ++next20BId;
                            }
                        }
                        auto pb20BOpen = makePageBuf(bytes20B);
                        CHECK(pb20BOpen.Gpu);
                        const auto sc20BOpen = makeS8SceneBytes(8241u, 3.0f, sun20B, &pb20BOpen, secs20B, visIds20B);
                        std::vector<uint8_t> rg20BOpen;
                        S8ResolveExtra ex20BOpen{};
                        CHECK(runShadowResolveCase(bytes20B, &pb20BOpen, sc20BOpen,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg20BOpen, &ex20BOpen));

                        for (int32_t k = 0; k < 10; ++k) {
                            const int32_t x0 = k * 16;
                            const int32_t y0 = k * 11;
                            const float fx0 = float(x0);
                            const float fx1 = float(x0 + 16);
                            const QuadSpec qOver{
                                .Pos = {{{fx0, evalY20B(fx0, -4.0f) + 0.5f, -4.0f},
                                         {fx1, evalY20B(fx1, -4.0f) + 0.5f, -4.0f},
                                         {fx1, evalY20B(fx1, -20.0f) + 0.5f, -20.0f},
                                         {fx0, evalY20B(fx0, -20.0f) + 0.5f, -20.0f}}},
                                .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                .R = 180u,
                                .G = 180u,
                                .B = 180u,
                                .Alpha = 255u};
                            luciora_terrain_section_desc sec{};
                            CHECK(makeLitSection(bytes20B, next20BId, {x0, y0, -20}, {&qOver, 1u}, 0u, 240u, sec));
                            secs20B.push_back(sec);
                            ++next20BId;
                        }
                        auto pb20BOver = makePageBuf(bytes20B);
                        CHECK(pb20BOver.Gpu);
                        const auto sc20BOver = makeS8SceneBytes(8242u, 3.0f, sun20B, &pb20BOver, secs20B, visIds20B);
                        std::vector<uint8_t> rg20BOver;
                        S8ResolveExtra ex20BOver{};
                        CHECK(runShadowResolveCase(bytes20B, &pb20BOver, sc20BOver,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg20BOver, &ex20BOver));

                        CHECK(ex20BOver.SurfaceValid[px20_119_84] != 0u);
                        CHECK(isPixelVsmPageResident(ex20BOver, 3.0f, 119u, 84u, n20BX, n20BY, n20BZ, d20B));
                        const float v20BOpen119_84 = static_cast<float>(rg20BOpen[px20_119_84 * 2u]) / 255.0f;
                        const float v20BOver119_84 = static_cast<float>(rg20BOver[px20_119_84 * 2u]) / 255.0f;
                        uint32_t s20BChecked = 0u;
                        uint32_t s20BResident = 0u;
                        float minOpen20B = 1.0f;
                        float maxOver20B = 0.0f;
                        for (uint32_t py = 76u; py <= 88u; ++py) {
                            for (uint32_t px = 112u; px <= 148u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (ex20BOver.SurfaceValid[pIdx] == 0u) continue;
                                if (isPixelVsmPageResident(ex20BOver, 3.0f, px, py, n20BX, n20BY, n20BZ, d20B)) {
                                    ++s20BResident;
                                }
                                minOpen20B = std::min(minOpen20B, float(rg20BOpen[pIdx * 2u]) / 255.0f);
                                maxOver20B = std::max(maxOver20B, float(rg20BOver[pIdx * 2u]) / 255.0f);
                                ++s20BChecked;
                            }
                        }

                        const float invLen22 = 1.0f / std::sqrt(247.0f * 247.0f + 315.0f * 315.0f);
                        const float sun22[3]{247.0f * invLen22, 315.0f * invLen22, 0.0f};
                        const float invN22 = 1.0f / std::sqrt(14.0f * 14.0f + 16.0f * 16.0f + 13.0f * 13.0f);
                        std::vector<uint8_t> bytes22S;
                        luciora_terrain_section_desc secSlope22{};
                        const QuadSpec qSlope22{
                            .Pos = {{{0.0f, -3.25f, -4.0f},
                                     {8.0f, 3.75f, -4.0f},
                                     {8.0f, -2.75f, -12.0f},
                                     {0.0f, -9.75f, -12.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 255u,
                            .G = 255u,
                            .B = 255u,
                            .Alpha = 255u};
                        CHECK(makeLitSection(bytes22S, 1u, {0, -8, -12}, {&qSlope22, 1u}, 0u, 240u, secSlope22));
                        auto pb22S = makePageBuf(bytes22S);
                        CHECK(pb22S.Gpu);
                        const luciora_terrain_section_desc secs22S[]{secSlope22};
                        const auto sc22S = makeS8SceneBytes(8243u, 3.0f, sun22, &pb22S, secs22S, vis21);
                        std::vector<uint8_t> rg22Hard;
                        S8ResolveExtra ex22Hard{};
                        CHECK(runShadowResolveCase(bytes22S, &pb22S, sc22S,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rg22Hard, &ex22Hard));
                        const size_t px235_56 = size_t{56u} * kS8W + 235u;
                        CHECK(ex22Hard.SurfaceValid[px235_56] != 0u);
                        CHECK(isPixelVsmPageResident(ex22Hard, 3.0f, 235u, 56u, -14.0f * invN22, 16.0f * invN22, -13.0f * invN22, 0.0f));
                        const float v22Hard235_56 = static_cast<float>(rg22Hard[px235_56 * 2u]) / 255.0f;
                        uint32_t s22Checked = 0u;
                        uint32_t s22Resident = 0u;
                        float minHard22 = 1.0f;
                        for (uint32_t py = 44u; py <= 140u; ++py) {
                            for (uint32_t px = 132u; px <= 248u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (ex22Hard.SurfaceValid[pIdx] == 0u) continue;
                                if (isPixelVsmPageResident(ex22Hard, 3.0f, px, py, -14.0f * invN22, 16.0f * invN22, -13.0f * invN22, 0.0f)) {
                                    ++s22Resident;
                                }
                                minHard22 = std::min(minHard22, float(rg22Hard[pIdx * 2u]) / 255.0f);
                                ++s22Checked;
                            }
                        }
                        std::printf("world_depth_test: %s Suite8.2d-dualAxis over0.5m(px(119,84)=%.4f->%.4f openMin=%.4f overMax=%.4f %u/%u) hardOpen(px(235,56)=%.4f min=%.4f %u/%u)\n",
                                    backendName, v20BOpen119_84, v20BOver119_84, minOpen20B, maxOver20B, s20BResident, s20BChecked,
                                    v22Hard235_56, minHard22, s22Resident, s22Checked);
                        CHECK(v20BOpen119_84 > 0.98f && v20BOver119_84 < 0.02f);
                        CHECK(s20BChecked >= 350u && s20BResident == s20BChecked && minOpen20B > 0.98f && maxOver20B < 0.02f);
                        CHECK(v22Hard235_56 > 0.98f && s22Checked >= 1000u && s22Resident == s22Checked && minHard22 > 0.98f);

                        // 8.2d-vi: Sub-quantization sunrise (normalize(400, 3, 0), cosNL ~ 0.00750 < oct8QuantMargin)
                        // ground-extension controls (x in [-16, 0] vs extended x in [-16, 16]): neither 4-tap hard PCF
                        // at x = 8 wall edge (px(126, 92) ~ 0.75) nor PCSS at x = 24 wall edge (px(105, 66) ~ 0.50)
                        // may misclassify the receiver ground itself as a continuous layer of the wall (ISSUE-24).
                        const float invLen24 = 1.0f / std::sqrt(400.0f * 400.0f + 3.0f * 3.0f);
                        const float sun24[3]{400.0f * invLen24, 3.0f * invLen24, 0.0f};
                        const QuadSpec qGnd24L{
                            .Pos = {{{-16.0f, 0.0f, -4.0f}, {0.0f, 0.0f, -4.0f}, {0.0f, 0.0f, -20.0f}, {-16.0f, 0.0f, -20.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 255u,
                            .G = 255u,
                            .B = 255u,
                            .Alpha = 255u};
                        const QuadSpec qGnd24R{
                            .Pos = {{{0.0f, 0.0f, -4.0f}, {16.0f, 0.0f, -4.0f}, {16.0f, 0.0f, -20.0f}, {0.0f, 0.0f, -20.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 255u,
                            .G = 255u,
                            .B = 255u,
                            .Alpha = 255u};
                        const QuadSpec qWall24H{
                            .Pos = {{{8.0f, 0.0f, -4.0f}, {8.0f, 3.0f, -4.0f}, {8.0f, 3.0f, -10.8125f}, {8.0f, 0.0f, -10.8125f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qWall24P{
                            .Pos = {{{24.0f, 0.0f, -4.0f}, {24.0f, 3.0f, -4.0f}, {24.0f, 3.0f, -6.25f}, {24.0f, 0.0f, -6.25f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const uint32_t vis24Base[]{1u};
                        const uint32_t vis24Ext[]{1u, 2u};

                        std::vector<uint8_t> bytes24H0, bytes24H1;
                        luciora_terrain_section_desc s24H0G{}, s24H0W{}, s24H1GL{}, s24H1GR{}, s24H1W{};
                        CHECK(makeLitSection(bytes24H0, 1u, {-16, 0, -20}, {&qGnd24L, 1u}, 0u, 240u, s24H0G));
                        CHECK(makeLitSection(bytes24H0, 2u, {8, 0, -11}, {&qWall24H, 1u}, 0u, 240u, s24H0W));
                        CHECK(makeLitSection(bytes24H1, 1u, {-16, 0, -20}, {&qGnd24L, 1u}, 0u, 240u, s24H1GL));
                        CHECK(makeLitSection(bytes24H1, 2u, {0, 0, -20}, {&qGnd24R, 1u}, 0u, 240u, s24H1GR));
                        CHECK(makeLitSection(bytes24H1, 3u, {8, 0, -11}, {&qWall24H, 1u}, 0u, 240u, s24H1W));
                        auto pb24H0 = makePageBuf(bytes24H0);
                        auto pb24H1 = makePageBuf(bytes24H1);
                        CHECK(pb24H0.Gpu && pb24H1.Gpu);
                        const luciora_terrain_section_desc secs24H0[]{s24H0G, s24H0W};
                        const luciora_terrain_section_desc secs24H1[]{s24H1GL, s24H1GR, s24H1W};
                        const auto sc24H0 = makeS8SceneBytes(8244u, 3.0f, sun24, &pb24H0, secs24H0, vis24Base);
                        const auto sc24H1 = makeS8SceneBytes(8245u, 3.0f, sun24, &pb24H1, secs24H1, vis24Ext);
                        std::vector<uint8_t> rg24H0, rg24H1;
                        S8ResolveExtra ex24H0{}, ex24H1{};
                        CHECK(runShadowResolveCase(bytes24H0, &pb24H0, sc24H0,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rg24H0, &ex24H0));
                        CHECK(runShadowResolveCase(bytes24H1, &pb24H1, sc24H1,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rg24H1, &ex24H1));
                        const size_t px126_92 = size_t{92u} * kS8W + 126u;
                        CHECK(ex24H0.SurfaceValid[px126_92] != 0u && ex24H1.SurfaceValid[px126_92] != 0u);
                        CHECK(isPixelVsmPageResident(ex24H1, 3.0f, 126u, 92u, 0.0f, 1.0f, 0.0f, 0.0f));
                        const float v24HardBase = static_cast<float>(rg24H0[px126_92 * 2u]) / 255.0f;
                        const float v24HardExt = static_cast<float>(rg24H1[px126_92 * 2u]) / 255.0f;
                        float max24HardDelta = 0.0f;
                        uint32_t cnt24Hard = 0u;
                        for (uint32_t py = 86u; py <= 98u; ++py) {
                            for (uint32_t px = 100u; px <= 126u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (ex24H0.SurfaceValid[pIdx] == 0u || ex24H1.SurfaceValid[pIdx] == 0u) continue;
                                const float vb = static_cast<float>(rg24H0[pIdx * 2u]) / 255.0f;
                                const float ve = static_cast<float>(rg24H1[pIdx * 2u]) / 255.0f;
                                max24HardDelta = std::max(max24HardDelta, std::abs(ve - vb));
                                ++cnt24Hard;
                            }
                        }

                        std::vector<uint8_t> bytes24P0, bytes24P1;
                        luciora_terrain_section_desc s24P0G{}, s24P0W{}, s24P1GL{}, s24P1GR{}, s24P1W{};
                        CHECK(makeLitSection(bytes24P0, 1u, {-16, 0, -20}, {&qGnd24L, 1u}, 0u, 240u, s24P0G));
                        CHECK(makeLitSection(bytes24P0, 2u, {24, 0, -7}, {&qWall24P, 1u}, 0u, 240u, s24P0W));
                        CHECK(makeLitSection(bytes24P1, 1u, {-16, 0, -20}, {&qGnd24L, 1u}, 0u, 240u, s24P1GL));
                        CHECK(makeLitSection(bytes24P1, 2u, {0, 0, -20}, {&qGnd24R, 1u}, 0u, 240u, s24P1GR));
                        CHECK(makeLitSection(bytes24P1, 3u, {24, 0, -7}, {&qWall24P, 1u}, 0u, 240u, s24P1W));
                        auto pb24P0 = makePageBuf(bytes24P0);
                        auto pb24P1 = makePageBuf(bytes24P1);
                        CHECK(pb24P0.Gpu && pb24P1.Gpu);
                        const luciora_terrain_section_desc secs24P0[]{s24P0G, s24P0W};
                        const luciora_terrain_section_desc secs24P1[]{s24P1GL, s24P1GR, s24P1W};
                        const auto sc24P0 = makeS8SceneBytes(8246u, 3.0f, sun24, &pb24P0, secs24P0, vis24Base);
                        const auto sc24P1 = makeS8SceneBytes(8247u, 3.0f, sun24, &pb24P1, secs24P1, vis24Ext);
                        std::vector<uint8_t> rg24P0, rg24P1;
                        S8ResolveExtra ex24P0{}, ex24P1{};
                        CHECK(runShadowResolveCase(bytes24P0, &pb24P0, sc24P0,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg24P0, &ex24P0));
                        CHECK(runShadowResolveCase(bytes24P1, &pb24P1, sc24P1,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg24P1, &ex24P1));
                        const size_t px105_66 = size_t{66u} * kS8W + 105u;
                        CHECK(ex24P0.SurfaceValid[px105_66] != 0u && ex24P1.SurfaceValid[px105_66] != 0u);
                        CHECK(isPixelVsmPageResident(ex24P1, 3.0f, 105u, 66u, 0.0f, 1.0f, 0.0f, 0.0f));
                        const float v24PcssBase = static_cast<float>(rg24P0[px105_66 * 2u]) / 255.0f;
                        const float v24PcssExt = static_cast<float>(rg24P1[px105_66 * 2u]) / 255.0f;
                        float max24PcssDelta = 0.0f;
                        uint32_t cnt24Pcss = 0u;
                        for (uint32_t py = 62u; py <= 72u; ++py) {
                            for (uint32_t px = 96u; px <= 124u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (ex24P0.SurfaceValid[pIdx] == 0u || ex24P1.SurfaceValid[pIdx] == 0u) continue;
                                const float vb = static_cast<float>(rg24P0[pIdx * 2u]) / 255.0f;
                                const float ve = static_cast<float>(rg24P1[pIdx * 2u]) / 255.0f;
                                max24PcssDelta = std::max(max24PcssDelta, std::abs(ve - vb));
                                ++cnt24Pcss;
                            }
                        }

                        // Reversed-depth-order hard PCF control under normalize(400, 2, 0) (cosNL ~ 0.00500)
                        // with near wall at x = 0.75 (wall distKM ~ 0.877 m < ground distIM ~ 1.697 m): exact
                        // PackOct8 cell upper bound must reject negative-height ground merges (0.75 -> 0.75, ISSUE-24).
                        const float invLen24Rev = 1.0f / std::sqrt(400.0f * 400.0f + 2.0f * 2.0f);
                        const float sun24Rev[3]{400.0f * invLen24Rev, 2.0f * invLen24Rev, 0.0f};
                        const QuadSpec qWall24Rev{
                            .Pos = {{{0.75f, 0.0f, -4.0f}, {0.75f, 3.0f, -4.0f}, {0.75f, 3.0f, -10.8125f}, {0.75f, 0.0f, -10.8125f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes24R0, bytes24R1;
                        luciora_terrain_section_desc s24R0G{}, s24R0W{}, s24R1GL{}, s24R1GR{}, s24R1W{};
                        CHECK(makeLitSection(bytes24R0, 1u, {-16, 0, -20}, {&qGnd24L, 1u}, 0u, 240u, s24R0G));
                        CHECK(makeLitSection(bytes24R0, 2u, {0, 0, -11}, {&qWall24Rev, 1u}, 0u, 240u, s24R0W));
                        CHECK(makeLitSection(bytes24R1, 1u, {-16, 0, -20}, {&qGnd24L, 1u}, 0u, 240u, s24R1GL));
                        CHECK(makeLitSection(bytes24R1, 2u, {0, 0, -20}, {&qGnd24R, 1u}, 0u, 240u, s24R1GR));
                        CHECK(makeLitSection(bytes24R1, 3u, {0, 0, -11}, {&qWall24Rev, 1u}, 0u, 240u, s24R1W));
                        auto pb24R0 = makePageBuf(bytes24R0);
                        auto pb24R1 = makePageBuf(bytes24R1);
                        CHECK(pb24R0.Gpu && pb24R1.Gpu);
                        const luciora_terrain_section_desc secs24R0[]{s24R0G, s24R0W};
                        const luciora_terrain_section_desc secs24R1[]{s24R1GL, s24R1GR, s24R1W};
                        const auto sc24R0 = makeS8SceneBytes(8248u, 3.0f, sun24Rev, &pb24R0, secs24R0, vis24Base);
                        const auto sc24R1 = makeS8SceneBytes(8249u, 3.0f, sun24Rev, &pb24R1, secs24R1, vis24Ext);
                        std::vector<uint8_t> rg24R0, rg24R1;
                        S8ResolveExtra ex24R0{}, ex24R1{};
                        CHECK(runShadowResolveCase(bytes24R0, &pb24R0, sc24R0,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rg24R0, &ex24R0));
                        CHECK(runShadowResolveCase(bytes24R1, &pb24R1, sc24R1,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rg24R1, &ex24R1));
                        CHECK(ex24R0.SurfaceValid[px126_92] != 0u && ex24R1.SurfaceValid[px126_92] != 0u);
                        CHECK(isPixelVsmPageResident(ex24R1, 3.0f, 126u, 92u, 0.0f, 1.0f, 0.0f, 0.0f));
                        const float v24RevBase = static_cast<float>(rg24R0[px126_92 * 2u]) / 255.0f;
                        const float v24RevExt = static_cast<float>(rg24R1[px126_92 * 2u]) / 255.0f;
                        float max24RevDelta = 0.0f;
                        uint32_t cnt24Rev = 0u;
                        for (uint32_t py = 86u; py <= 98u; ++py) {
                            for (uint32_t px = 100u; px <= 126u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (ex24R0.SurfaceValid[pIdx] == 0u || ex24R1.SurfaceValid[pIdx] == 0u) continue;
                                const float vb = static_cast<float>(rg24R0[pIdx * 2u]) / 255.0f;
                                const float ve = static_cast<float>(rg24R1[pIdx * 2u]) / 255.0f;
                                max24RevDelta = std::max(max24RevDelta, std::abs(ve - vb));
                                ++cnt24Rev;
                            }
                        }

                        // Ultra-near x = 0.25 wall under normalize(400, 2, 0) where PackOct8 cell [dirLower, dirUpper]
                        // intersects [-localTolM, +localTolM]: 3-tap receiver-plane coplanarity / 2nd-order linearity
                        // rejects ground merges outside the wall (px(126, 92) 0.75 -> 0.75, ISSUE-24).
                        const QuadSpec qWall24Rev025{
                            .Pos = {{{0.25f, 0.0f, -4.0f}, {0.25f, 3.0f, -4.0f}, {0.25f, 3.0f, -10.8125f}, {0.25f, 0.0f, -10.8125f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes24R025_0, bytes24R025_1;
                        luciora_terrain_section_desc s24R025_0G{}, s24R025_0W{}, s24R025_1GL{}, s24R025_1GR{}, s24R025_1W{};
                        CHECK(makeLitSection(bytes24R025_0, 1u, {-16, 0, -20}, {&qGnd24L, 1u}, 0u, 240u, s24R025_0G));
                        CHECK(makeLitSection(bytes24R025_0, 2u, {0, 0, -11}, {&qWall24Rev025, 1u}, 0u, 240u, s24R025_0W));
                        CHECK(makeLitSection(bytes24R025_1, 1u, {-16, 0, -20}, {&qGnd24L, 1u}, 0u, 240u, s24R025_1GL));
                        CHECK(makeLitSection(bytes24R025_1, 2u, {0, 0, -20}, {&qGnd24R, 1u}, 0u, 240u, s24R025_1GR));
                        CHECK(makeLitSection(bytes24R025_1, 3u, {0, 0, -11}, {&qWall24Rev025, 1u}, 0u, 240u, s24R025_1W));
                        auto pb24R025_0 = makePageBuf(bytes24R025_0);
                        auto pb24R025_1 = makePageBuf(bytes24R025_1);
                        CHECK(pb24R025_0.Gpu && pb24R025_1.Gpu);
                        const luciora_terrain_section_desc secs24R025_0[]{s24R025_0G, s24R025_0W};
                        const luciora_terrain_section_desc secs24R025_1[]{s24R025_1GL, s24R025_1GR, s24R025_1W};
                        const auto sc24R025_0 = makeS8SceneBytes(8250u, 3.0f, sun24Rev, &pb24R025_0, secs24R025_0, vis24Base);
                        const auto sc24R025_1 = makeS8SceneBytes(8251u, 3.0f, sun24Rev, &pb24R025_1, secs24R025_1, vis24Ext);
                        std::vector<uint8_t> rg24R025_0, rg24R025_1;
                        S8ResolveExtra ex24R025_0{}, ex24R025_1{};
                        CHECK(runShadowResolveCase(bytes24R025_0, &pb24R025_0, sc24R025_0,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rg24R025_0, &ex24R025_0));
                        CHECK(runShadowResolveCase(bytes24R025_1, &pb24R025_1, sc24R025_1,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rg24R025_1, &ex24R025_1));
                        CHECK(ex24R025_0.SurfaceValid[px126_92] != 0u && ex24R025_1.SurfaceValid[px126_92] != 0u);
                        CHECK(isPixelVsmPageResident(ex24R025_1, 3.0f, 126u, 92u, 0.0f, 1.0f, 0.0f, 0.0f));
                        const float v24Rev025Base = static_cast<float>(rg24R025_0[px126_92 * 2u]) / 255.0f;
                        const float v24Rev025Ext = static_cast<float>(rg24R025_1[px126_92 * 2u]) / 255.0f;
                        float max24Rev025OutDelta = 0.0f;
                        float max24Rev025Bright = 0.0f;
                        uint32_t cnt24Rev025Out = 0u;
                        for (uint32_t py = 86u; py <= 98u; ++py) {
                            for (uint32_t px = 100u; px <= 126u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (ex24R025_0.SurfaceValid[pIdx] == 0u || ex24R025_1.SurfaceValid[pIdx] == 0u) continue;
                                const float vb = static_cast<float>(rg24R025_0[pIdx * 2u]) / 255.0f;
                                const float ve = static_cast<float>(rg24R025_1[pIdx * 2u]) / 255.0f;
                                max24Rev025Bright = std::max(max24Rev025Bright, ve - vb);
                                if (py >= 92u) {
                                    max24Rev025OutDelta = std::max(max24Rev025OutDelta, std::abs(ve - vb));
                                    ++cnt24Rev025Out;
                                }
                            }
                        }

                        // Near x = 1.5 wall under normalize(400, 2, 0) where dzIKM (~0.06995 m) <= maxZStepM
                        // (~0.10011 m): confirmed 3-tap receiver-plane consistency (both collinear at camZ = 0 and
                        // L-shaped at camZ = -1/256 m) must gate light-Z continuity recovery too (0.75 -> 0.75, ISSUE-24).
                        const QuadSpec qWall24Rev15{
                            .Pos = {{{1.5f, 0.0f, -4.0f}, {1.5f, 3.0f, -4.0f}, {1.5f, 3.0f, -10.8125f}, {1.5f, 0.0f, -10.8125f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes24R15_0, bytes24R15_1;
                        luciora_terrain_section_desc s24R15_0G{}, s24R15_0W{}, s24R15_1GL{}, s24R15_1GR{}, s24R15_1W{};
                        CHECK(makeLitSection(bytes24R15_0, 1u, {-16, 0, -20}, {&qGnd24L, 1u}, 0u, 240u, s24R15_0G));
                        CHECK(makeLitSection(bytes24R15_0, 2u, {1, 0, -11}, {&qWall24Rev15, 1u}, 0u, 240u, s24R15_0W));
                        CHECK(makeLitSection(bytes24R15_1, 1u, {-16, 0, -20}, {&qGnd24L, 1u}, 0u, 240u, s24R15_1GL));
                        CHECK(makeLitSection(bytes24R15_1, 2u, {0, 0, -20}, {&qGnd24R, 1u}, 0u, 240u, s24R15_1GR));
                        CHECK(makeLitSection(bytes24R15_1, 3u, {1, 0, -11}, {&qWall24Rev15, 1u}, 0u, 240u, s24R15_1W));
                        auto pb24R15_0 = makePageBuf(bytes24R15_0);
                        auto pb24R15_1 = makePageBuf(bytes24R15_1);
                        CHECK(pb24R15_0.Gpu && pb24R15_1.Gpu);
                        const luciora_terrain_section_desc secs24R15_0[]{s24R15_0G, s24R15_0W};
                        const luciora_terrain_section_desc secs24R15_1[]{s24R15_1GL, s24R15_1GR, s24R15_1W};
                        const auto sc24R15C_0 = makeS8SceneBytes(8252u, 3.0f, sun24Rev, &pb24R15_0, secs24R15_0, vis24Base);
                        const auto sc24R15C_1 = makeS8SceneBytes(8253u, 3.0f, sun24Rev, &pb24R15_1, secs24R15_1, vis24Ext);
                        std::vector<uint8_t> rg24R15C_0, rg24R15C_1;
                        S8ResolveExtra ex24R15C_0{}, ex24R15C_1{};
                        CHECK(runShadowResolveCase(bytes24R15_0, &pb24R15_0, sc24R15C_0,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rg24R15C_0, &ex24R15C_0));
                        CHECK(runShadowResolveCase(bytes24R15_1, &pb24R15_1, sc24R15C_1,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rg24R15C_1, &ex24R15C_1));
                        CHECK(ex24R15C_0.SurfaceValid[px126_92] != 0u && ex24R15C_1.SurfaceValid[px126_92] != 0u);
                        CHECK(isPixelVsmPageResident(ex24R15C_1, 3.0f, 126u, 92u, 0.0f, 1.0f, 0.0f, 0.0f));
                        const float v24Rev15CBase = static_cast<float>(rg24R15C_0[px126_92 * 2u]) / 255.0f;
                        const float v24Rev15CExt = static_cast<float>(rg24R15C_1[px126_92 * 2u]) / 255.0f;
                        float max24Rev15COutDelta = 0.0f;
                        float max24Rev15CBright = 0.0f;
                        uint32_t cnt24Rev15COut = 0u;
                        for (uint32_t py = 86u; py <= 98u; ++py) {
                            for (uint32_t px = 100u; px <= 126u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (ex24R15C_0.SurfaceValid[pIdx] == 0u || ex24R15C_1.SurfaceValid[pIdx] == 0u) continue;
                                const float vb = static_cast<float>(rg24R15C_0[pIdx * 2u]) / 255.0f;
                                const float ve = static_cast<float>(rg24R15C_1[pIdx * 2u]) / 255.0f;
                                max24Rev15CBright = std::max(max24Rev15CBright, ve - vb);
                                if (py >= 92u) {
                                    max24Rev15COutDelta = std::max(max24Rev15COutDelta, std::abs(ve - vb));
                                    ++cnt24Rev15COut;
                                }
                            }
                        }

                        const double camZ15L = -1.0 / 256.0;
                        const auto sc24R15L_0 =
                            makeS8SceneBytesAt(8254u, {0.0, 3.0, camZ15L}, sun24Rev, &pb24R15_0, secs24R15_0, vis24Base);
                        const auto sc24R15L_1 =
                            makeS8SceneBytesAt(8255u, {0.0, 3.0, camZ15L}, sun24Rev, &pb24R15_1, secs24R15_1, vis24Ext);
                        std::vector<uint8_t> rg24R15L_0, rg24R15L_1;
                        S8ResolveExtra ex24R15L_0{}, ex24R15L_1{};
                        CHECK(runShadowResolveCase(bytes24R15_0, &pb24R15_0, sc24R15L_0,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rg24R15L_0, &ex24R15L_0));
                        CHECK(runShadowResolveCase(bytes24R15_1, &pb24R15_1, sc24R15L_1,
                                                   {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                                   true, rg24R15L_1, &ex24R15L_1));
                        CHECK(ex24R15L_0.SurfaceValid[px126_92] != 0u && ex24R15L_1.SurfaceValid[px126_92] != 0u);
                        CHECK(isPixelVsmPageResident(
                            ex24R15L_1, 3.0f, 126u, 92u, 0.0f, 1.0f, 0.0f, 0.0f, static_cast<float>(camZ15L)));
                        const float v24Rev15LBase = static_cast<float>(rg24R15L_0[px126_92 * 2u]) / 255.0f;
                        const float v24Rev15LExt = static_cast<float>(rg24R15L_1[px126_92 * 2u]) / 255.0f;
                        float max24Rev15LOutDelta = 0.0f;
                        float max24Rev15LBright = 0.0f;
                        uint32_t cnt24Rev15LOut = 0u;
                        for (uint32_t py = 86u; py <= 98u; ++py) {
                            for (uint32_t px = 100u; px <= 126u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (ex24R15L_0.SurfaceValid[pIdx] == 0u || ex24R15L_1.SurfaceValid[pIdx] == 0u) continue;
                                const float vb = static_cast<float>(rg24R15L_0[pIdx * 2u]) / 255.0f;
                                const float ve = static_cast<float>(rg24R15L_1[pIdx * 2u]) / 255.0f;
                                max24Rev15LBright = std::max(max24Rev15LBright, ve - vb);
                                if (py >= 92u) {
                                    max24Rev15LOutDelta = std::max(max24Rev15LOutDelta, std::abs(ve - vb));
                                    ++cnt24Rev15LOut;
                                }
                            }
                        }

                        std::printf("world_depth_test: %s Suite8.2d-gndExt hard(126,92)=(%.4f->%.4f maxD=%.5f %u px) hardRev(126,92)=(%.4f->%.4f maxD=%.5f %u px) hardRev025(126,92)=(%.4f->%.4f outMaxD=%.5f %u px) hardRev15C(126,92)=(%.4f->%.4f outMaxD=%.5f %u px) hardRev15L(126,92)=(%.4f->%.4f outMaxD=%.5f %u px) pcss(105,66)=(%.4f->%.4f maxD=%.5f %u px)\n",
                                    backendName, v24HardBase, v24HardExt, max24HardDelta, cnt24Hard,
                                    v24RevBase, v24RevExt, max24RevDelta, cnt24Rev,
                                    v24Rev025Base, v24Rev025Ext, max24Rev025OutDelta, cnt24Rev025Out,
                                    v24Rev15CBase, v24Rev15CExt, max24Rev15COutDelta, cnt24Rev15COut,
                                    v24Rev15LBase, v24Rev15LExt, max24Rev15LOutDelta, cnt24Rev15LOut,
                                    v24PcssBase, v24PcssExt, max24PcssDelta, cnt24Pcss);
                        CHECK(v24HardBase > 0.65f && v24HardBase < 0.85f);
                        CHECK(std::abs(v24HardExt - v24HardBase) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(cnt24Hard >= 300u && max24HardDelta <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v24RevBase > 0.65f && v24RevBase < 0.85f);
                        CHECK(std::abs(v24RevExt - v24RevBase) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(cnt24Rev >= 300u && max24RevDelta <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v24Rev025Base > 0.65f && v24Rev025Base < 0.85f);
                        CHECK(std::abs(v24Rev025Ext - v24Rev025Base) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(cnt24Rev025Out >= 180u && max24Rev025OutDelta <= (1.0f / 255.0f + 1e-4f));
                        CHECK(max24Rev025Bright <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v24Rev15CBase > 0.65f && v24Rev15CBase < 0.85f);
                        CHECK(std::abs(v24Rev15CExt - v24Rev15CBase) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(cnt24Rev15COut >= 180u && max24Rev15COutDelta <= (1.0f / 255.0f + 1e-4f));
                        CHECK(max24Rev15CBright <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v24Rev15LBase > 0.65f && v24Rev15LBase < 0.85f);
                        CHECK(std::abs(v24Rev15LExt - v24Rev15LBase) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(cnt24Rev15LOut >= 180u && max24Rev15LOutDelta <= (1.0f / 255.0f + 1e-4f));
                        CHECK(max24Rev15LBright <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v24PcssBase > 0.40f && v24PcssBase < 0.60f);
                        CHECK(std::abs(v24PcssExt - v24PcssBase) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(cnt24Pcss >= 250u && max24PcssDelta <= (1.0f / 255.0f + 1e-4f));
                    }
                }
            }

            // 8.3: Screen-space Contact Shadows (VSM disabled) + finite thickness rejection.
            {
                // Positive +Z component ensures dot(nGeom, lightDir) > 0.35 on qWall (nGeom = +Z),
                // unambiguously running the 20-step march and finite-thickness rejection.
                const float rawLen = std::sqrt(0.65f * 0.65f + 0.65f * 0.65f + 0.39f * 0.39f);
                const float sunSide[3]{0.65f / rawLen, 0.65f / rawLen, 0.39f / rawLen};
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secGround{}, secStep{}, secWall{}, secFgCube{};
                const QuadSpec qGround{
                    .Pos = {{{-6.0f, 0.0f, -3.0f}, {6.0f, 0.0f, -3.0f}, {6.0f, 0.0f, -12.0f}, {-6.0f, 0.0f, -12.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                // 0.2m tall step at x in [0, 1], z in [-6, -4].
                const std::array<QuadSpec, 2> stepQuads{{
                    {.Pos = {{{0.0f, 0.0f, -4.0f}, {0.0f, 0.2f, -4.0f}, {0.0f, 0.2f, -6.0f}, {0.0f, 0.0f, -6.0f}}},
                     .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                     .R = 200u,
                     .G = 200u,
                     .B = 200u,
                     .Alpha = 255u},
                    {.Pos = {{{0.0f, 0.2f, -4.0f}, {1.0f, 0.2f, -4.0f}, {1.0f, 0.2f, -6.0f}, {0.0f, 0.2f, -6.0f}}},
                     .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                     .R = 200u,
                     .G = 200u,
                     .B = 200u,
                     .Alpha = 255u},
                }};
                // Background wall at z = -14 spanning x in [2, 14], y in [-1, 5].
                const QuadSpec qWall{
                    .Pos = {{{2.0f, -1.0f, -14.0f}, {14.0f, -1.0f, -14.0f}, {14.0f, 5.0f, -14.0f}, {2.0f, 5.0f, -14.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                // Foreground floating quad 10 m closer than wall (z = -4.0, x in [2.4, 2.8] -> ndcX in [0.6, 0.7]).
                const QuadSpec qFgCube{
                    .Pos = {{{2.4f, 0.5f, -4.0f}, {2.8f, 0.5f, -4.0f}, {2.8f, 1.5f, -4.0f}, {2.4f, 1.5f, -4.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 120u,
                    .G = 120u,
                    .B = 120u,
                    .Alpha = 255u};

                CHECK(makeLitSection(bytes, 1u, {-6, 0, -12}, {&qGround, 1u}, 0u, 240u, secGround));
                CHECK(makeLitSection(bytes, 2u, {0, 0, -6}, stepQuads, 0u, 240u, secStep));
                CHECK(makeLitSection(bytes, 3u, {2, -1, -14}, {&qWall, 1u}, 0u, 240u, secWall));
                CHECK(makeLitSection(bytes, 4u, {2, 0, -4}, {&qFgCube, 1u}, 0u, 240u, secFgCube));
                auto pageBuf = makePageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc allSecs[]{secGround, secStep, secWall, secFgCube};
                const uint32_t visAll[]{1u, 2u, 3u, 4u};
                const auto sceneBytes = makeS8SceneBytes(830u, 1.5f, sunSide, &pageBuf, allSecs, visAll);

                std::vector<uint8_t> rg;
                CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                           {.EnableVsm = false, .EnablePcss = false, .EnableContactShadows = true},
                                           false, rg));

                auto sampleContact = [&](float wx, float wy, float wz) {
                    const float d = -wz;
                    const float ndcX = wx / d;
                    const float ndcY = (wy - 1.5f) / d;
                    const uint32_t px = static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                    const uint32_t py = static_cast<uint32_t>(std::clamp((ndcY * 0.5f + 0.5f) * float(kS8H), 0.0f, float(kS8H - 1u)));
                    return static_cast<float>(rg[(size_t{py} * kS8W + px) * 2u + 1u]) / 255.0f;
                };
                const float nearStep = sampleContact(-0.10f, 0.0f, -5.0f);
                const float farGround = sampleContact(-1.5f, 0.0f, -5.0f);
                // Wall pixel at ndcX = 0.58 (just left of floating cube at ndcX = 0.60, 10 m behind it).
                const float wallBehindFg = sampleContact(0.58f * 14.0f, 1.0f, -14.0f);
                std::printf("world_depth_test: %s Suite8.3 contact nearStep=%.3f farGround=%.3f wallBehindFg=%.3f\n",
                            backendName, nearStep, farGround, wallBehindFg);
                CHECK(nearStep < 0.5f);
                CHECK(farGround == 1.0f);
                CHECK(wallBehindFg == 1.0f);
            }

            // 8.4: End-to-end TitanWorldPipeline::SetupGraph real shadow in final Mirror color buffer.
            {
                const float s = 0.70710678f;
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secGroundW{}, secGroundE{}, secTower{};
                const QuadSpec qGroundW{
                    .Pos = {{{-16.0f, 0.0f, -2.0f}, {0.0f, 0.0f, -2.0f}, {0.0f, 0.0f, -16.0f}, {-16.0f, 0.0f, -16.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qGroundE{
                    .Pos = {{{0.0f, 0.0f, -2.0f}, {16.0f, 0.0f, -2.0f}, {16.0f, 0.0f, -16.0f}, {0.0f, 0.0f, -16.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qTower{
                    .Pos = {{{-2.0f, 0.0f, 4.0f}, {-2.0f, 12.0f, 4.0f}, {2.0f, 12.0f, 4.0f}, {2.0f, 0.0f, 4.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                    .R = 200u,
                    .G = 200u,
                    .B = 200u,
                    .Alpha = 255u};
                CHECK(makeLitSection(bytes, 1u, {-16, 0, -16}, {&qGroundW, 1u}, 0u, 240u, secGroundW));
                CHECK(makeLitSection(bytes, 2u, {0, 0, -16}, {&qGroundE, 1u}, 0u, 240u, secGroundE));
                CHECK(makeLitSection(bytes, 3u, {-2, 0, 4}, {&qTower, 1u}, 0u, 240u, secTower));

                TitanWorldPipeline titanPipe;
                CHECK(titanPipe.Configure(R"({"autoExposure":false,"exposureEv":0.0,"bloomStrength":0.0})"));
                CHECK(h->UploadHeap(titanPipe, bytes));
                {
                    std::vector<radray::byte> cmds;
                    std::vector<radray::byte> uploadData;
                    AppendBytes(uploadData, whitePixels.data(), whitePixels.size());
                    struct WireUploadCmd {
                        uint32_t Op, Size;
                        luciora_gpu_texture* Id;
                        uint32_t Mip, Layer, X, Y, W, H;
                        uint32_t Pitch, Reserved;
                        uint64_t Offset;
                    } wcmd{4u, sizeof(WireUploadCmd), &whiteTex, 0u, 0u, 0u, 0u, kWhiteDim, kWhiteDim, kWhiteDim * 4u, 0u, 0u};
                    AppendPod(cmds, wcmd);
                    CHECK(h->ExecuteBatch(titanPipe, cmds, uploadData, false, false, UINT32_MAX, nullptr));
                }

                std::vector<radray::byte> cmds;
                {
                    struct PhaseCmd {
                        uint32_t Op, Size, Phase, Reserved;
                    } p{25u, sizeof(PhaseCmd), 1u, 0u};
                    AppendPod(cmds, p);

                    const float sunFront[3]{0.0f, s, s};
                    const luciora_terrain_section_desc allSecs[]{secGroundW, secGroundE, secTower};
                    const uint32_t visGround[]{1u, 2u};
                    auto sceneBytes = makeS8SceneBytes(840u, 1.5f, sunFront, &h->HeapBuf, allSecs, visGround);
                    cmds.insert(cmds.end(), sceneBytes.begin(), sceneBytes.end());

                    wire::Pass pass{};
                    pass.Opcode = 28u;  // BeginCanvas
                    pass.Size = sizeof(wire::Pass) + 2u * sizeof(wire::Attachment);
                    pass.Colors = 1u;
                    pass.Depth = 1u;
                    pass.Area = {0, 0, kWidth, kHeight};
                    AppendPod(cmds, pass);

                    wire::Attachment colorAtt{};
                    colorAtt.View = {&h->ColorTex, 0u, 0u};
                    colorAtt.Clear = 1u;
                    colorAtt.Value = {{0.05f, 0.1f, 0.25f, 1.0f}};
                    AppendPod(cmds, colorAtt);

                    wire::Attachment depthAtt{};
                    depthAtt.View = {&h->DepthTex, 0u, 0u};
                    depthAtt.Clear = 1u;
                    depthAtt.Value = {{0.0f, 0.0f, 0.0f, 0.0f}};
                    AppendPod(cmds, depthAtt);

                    WorldDraw domain{};
                    domain.Opcode = 27u;
                    domain.Size = sizeof(WorldDraw);
                    domain.Domain = LUCIORA_WORLD_LIT;
                    domain.Layer = 1u;  // 1=SOLID, 2=CUTOUT, 3=TRANSLUCENT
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
                    d.Kind = 3u;
                    d.Count = 1u;
                    d.Instances = 1u;
                    d.Scissor = {0, 0, kWidth, kHeight};
                    d.Bindings = 2u;
                    AppendPod(cmds, d);

                    wire::Binding bAtlas{};
                    bAtlas.Resource = reinterpret_cast<uint64_t>(&whiteTex);
                    bAtlas.Kind = 5u;
                    bAtlas.Format = 0u;
                    bAtlas.Slot = 0u;
                    bAtlas.Routing = 0u;
                    bAtlas.Sampling = {0u, 1u, 0.0f, 1u};
                    AppendPod(cmds, bAtlas);

                    wire::Binding bLight{};
                    bLight.Resource = reinterpret_cast<uint64_t>(&h->LightTex);
                    bLight.Kind = 5u;
                    bLight.Format = 12u;
                    bLight.Slot = 1u;
                    bLight.Routing = 0u;
                    bLight.Sampling = {0u, 1u, 0.0f, 1u};
                    AppendPod(cmds, bLight);

                    struct EndPassCmd {
                        uint32_t Op, Size;
                    } endPass{13u, sizeof(EndPassCmd)};
                    AppendPod(cmds, endPass);

                    struct PhaseEnd {
                        uint32_t Op, Size, Phase, Reserved;
                    } pe{25u, sizeof(PhaseEnd), 2u, 0u};
                    AppendPod(cmds, pe);
                }

                FrameReadout readout{};
                CHECK(h->ExecuteBatch(titanPipe, cmds, {}, true, false, UINT32_MAX, &readout));
                titanPipe.OnDeactivate();

                auto pixelLuma = [&](uint32_t px, uint32_t py) {
                    const size_t idx = (size_t{py} * kWidth + px) * 4u;
                    const float r = float(readout.Color[idx + 0u]) / 255.0f;
                    const float g = float(readout.Color[idx + 1u]) / 255.0f;
                    const float b = float(readout.Color[idx + 2u]) / 255.0f;
                    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
                };
                // At z = -5 (camY = 1.5), ndcY = -0.3 -> py = 22.
                // Tower shadow spans x in [-2, 2] -> px in [19, 44]; sunlit ground at x = ±3.5 -> px in [9..12], [51..54].
                float shadowSum = 0.0f;
                uint32_t shadowN = 0u;
                for (uint32_t px = 28u; px <= 35u; ++px) {
                    shadowSum += pixelLuma(px, 22u);
                    ++shadowN;
                }
                float litSum = 0.0f;
                uint32_t litN = 0u;
                for (uint32_t px = 8u; px <= 13u; ++px) {
                    litSum += pixelLuma(px, 22u);
                    ++litN;
                }
                for (uint32_t px = 50u; px <= 55u; ++px) {
                    litSum += pixelLuma(px, 22u);
                    ++litN;
                }
                const float shadowLuma = shadowSum / float(shadowN);
                const float litLuma = litSum / float(litN);
                std::printf("world_depth_test: %s Suite8.4 end-to-end shadowLuma=%.4f litLuma=%.4f ratio=%.2f\n",
                            backendName, shadowLuma, litLuma, litLuma / std::max(shadowLuma, 1e-4f));
                CHECK(shadowLuma > 0.01f);
                CHECK(litLuma > shadowLuma * 1.35f);
            }

            // 8.5: Halo page dilation across an unrendered virtual page boundary (ABI camera_block={0,4,0}).
            // Ground lightY = -(x + 4) / sqrt(2), so page border lightY = -4.0 (wy=-2 vs wy=-3) sits at x = 1.656854 m.
            // Receiver sits strictly inside wy=-2 (x in [-0.50, 1.645]); elevated blocker (48 m along L) sits strictly
            // inside neighbor wy=-3 (shadow x in [1.66, 3.80]) with ZERO main-camera pixels in wy=-3.
            {
                const float s = 0.70710678f;
                const float sunSide[3]{s, s, 0.0f};
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secRecv{}, secOffPageBlocker{};
                const QuadSpec qRecv{
                    .Pos = {{{-0.50f, 0.0f, -9.0f}, {1.645f, 0.0f, -9.0f}, {1.645f, 0.0f, -11.0f}, {-0.50f, 0.0f, -11.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const float dFar = 48.0f * s;
                const QuadSpec qBlocker{
                    .Pos = {{{1.66f + dFar, dFar, -6.0f}, {3.80f + dFar, dFar, -6.0f}, {3.80f + dFar, dFar, -14.0f}, {1.66f + dFar, dFar, -14.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 180u,
                    .G = 180u,
                    .B = 180u,
                    .Alpha = 255u};
                CHECK(makeLitSection(bytes, 1u, {-1, 0, -11}, {&qRecv, 1u}, 0u, 240u, secRecv));
                CHECK(makeLitSection(bytes, 2u, {35, 33, -14}, {&qBlocker, 1u}, 0u, 240u, secOffPageBlocker));
                auto pageBuf = makePageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc secs[]{secRecv, secOffPageBlocker};
                const uint32_t visRecv[]{1u};
                const auto sceneBytes = makeS8SceneBytes(850u, 4.0f, sunSide, &pageBuf, secs, visRecv);
                std::vector<uint8_t> rg;
                S8ResolveExtra extra{};
                CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                           {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                           true, rg, &extra));

                // Explicitly verify ABI anchorBlock={0,4,0} and distinct virtual pages for receiver vs blocker.
                CHECK(extra.VsmParams.AnchorBlock[1] == 4);
                const auto& vp = extra.VsmParams;
                const float invPage0 = vp.CascadeBounds[1];
                auto pageCoordAtWorld = [&](float wx, float wy, float wz) {
                    const float rx = wx - float(vp.AnchorBlock[0]);
                    const float ry = wy - float(vp.AnchorBlock[1]);
                    const float rz = wz - float(vp.AnchorBlock[2]);
                    const float lx = rx * vp.LightRight[0] + ry * vp.LightRight[1] + rz * vp.LightRight[2];
                    const float ly = rx * vp.LightUp[0] + ry * vp.LightUp[1] + rz * vp.LightUp[2];
                    return std::pair<int32_t, int32_t>{
                        static_cast<int32_t>(std::floor(lx * invPage0)),
                        static_cast<int32_t>(std::floor(ly * invPage0))};
                };
                const auto [recvPageX, recvPageY] = pageCoordAtWorld(1.62f, 0.0f, -10.0f);
                const auto [blkPageX, blkPageY] = pageCoordAtWorld(1.66f + dFar, dFar, -10.0f);
                CHECK(recvPageY == -2 && blkPageY == -3 && recvPageY != blkPageY);
                const uint32_t vPageRecv = (static_cast<uint32_t>(recvPageY) & 15u) * shaders::kTitanVsmGridDim +
                                           (static_cast<uint32_t>(recvPageX) & 15u);
                const uint32_t vPageBlk = (static_cast<uint32_t>(blkPageY) & 15u) * shaders::kTitanVsmGridDim +
                                          (static_cast<uint32_t>(blkPageX) & 15u);
                CHECK((extra.PageTable[vPageRecv] & shaders::kTitanVsmPageResidentClean) != 0u);
                CHECK((extra.PageTable[vPageBlk] & shaders::kTitanVsmPageResidentClean) != 0u);

                bool valid85 = true;
                auto sampleAt = [&](float wx, float wz) -> float {
                    const float d = -wz;
                    const float ndcX = wx / d;
                    const float ndcY = -4.0f / d;
                    const uint32_t px = static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                    const uint32_t py = static_cast<uint32_t>(std::clamp((ndcY * 0.5f + 0.5f) * float(kS8H), 0.0f, float(kS8H - 1u)));
                    const size_t pIdx = size_t{py} * kS8W + px;
                    if (extra.SurfaceValid[pIdx] == 0u) valid85 = false;
                    return static_cast<float>(rg[pIdx * 2u]) / 255.0f;
                };
                const float interiorLit = sampleAt(0.20f, -10.0f);
                const float borderPenumbra = sampleAt(1.62f, -10.0f);
                std::printf("world_depth_test: %s Suite8.5 halo border pages=(%d vs %d) interiorLit=%.3f borderPenumbra=%.3f\n",
                            backendName, recvPageY, blkPageY, interiorLit, borderPenumbra);
                CHECK(valid85);
                CHECK(interiorLit == 1.0f);
                CHECK(borderPenumbra < 0.85f);
            }

            // 8.6: Twilight sun + moon isolation with fixed atmospheric LUTs (zero ambient confounding)
            // plus end-to-end ABI-compliant twilight validation.
            {
                // Shared isolated DeferredLighting harness: holds atmosphere LUTs/volume fixed while controlling
                // TitanLightingParams (SunDir/MoonDir/MoonIntensity/VsmFlags) and per-pixel DirectShadowMask.
                constexpr uint32_t kDlW = 4u;
                constexpr uint32_t kDlH = 1u;
                const uint32_t hdrRowBytes = kDlW * 16u;  // RGBA32_FLOAT
                const uint32_t hdrPitch = static_cast<uint32_t>((uint64_t{hdrRowBytes} + rgPitchAlign - 1u) / rgPitchAlign * rgPitchAlign);
                auto rbHdr = device
                                 .CreateBuffer({.Size = hdrPitch,
                                                .Memory = radray::gpu::MemoryType::HostReadBack,
                                                .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                 .Release();
                CHECK(rbHdr);

                auto packOct16Cpu = [](float nx, float ny, float nz) {
                    const float invL1 = 1.0f / (std::abs(nx) + std::abs(ny) + std::abs(nz));
                    float ox = nx * invL1;
                    float oy = ny * invL1;
                    if (nz < 0.0f) {
                        const float tx = (1.0f - std::abs(oy)) * (ox >= 0.0f ? 1.0f : -1.0f);
                        const float ty = (1.0f - std::abs(ox)) * (oy >= 0.0f ? 1.0f : -1.0f);
                        ox = tx;
                        oy = ty;
                    }
                    const auto qx = static_cast<uint16_t>(std::clamp((ox * 0.5f + 0.5f) * 65535.0f + 0.5f, 0.0f, 65535.0f));
                    const auto qy = static_cast<uint16_t>(std::clamp((oy * 0.5f + 0.5f) * 65535.0f + 0.5f, 0.0f, 65535.0f));
                    return std::pair<uint16_t, uint16_t>{qx, qy};
                };

                // Pixel 0: upward ground with configurable shadow mask; Pixel 1: upward ground lit (mask=1);
                // Pixel 2: west-facing wall with configurable shadow mask; Pixel 3: east-facing wall with configurable shadow mask.
                auto runIsolatedDeferredLighting = [&](const shaders::TitanLightingParams& customLp,
                                                       std::array<float, 4>& outLuma,
                                                       uint8_t px0ShadowByte = 0u,
                                                       uint8_t wallShadowByte = 0u) -> bool {
                    struct DlState {
                        TestHarness* Harness{};
                        TitanAtmosphere Atmo{};
                        VisibleScene Scene{};
                        WorldRenderer World{};
                        std::span<const radray::byte> FixedAtmoScene;
                        luciora_gpu_buffer* PageBuf{};
                        luciora_gpu_texture* WhiteTex{};
                        std::span<const uint8_t> WhitePixels;
                        shaders::TitanLightingParams Lp{};
                        radray::gpu::Buffer* RbHdr{};
                        decltype(packOct16Cpu) PackOct;
                        uint8_t Px0Shadow{};
                        uint8_t WallShadow{};
                    };

                    // Build minimal ABI-valid fixed-atmosphere scene so SkyViewLut & AerialPerspective3D never vary.
                    std::vector<uint8_t> dummyHeap(64u, 0u);
                    auto dummyBuf = makePageBuf(dummyHeap);
                    if (!dummyBuf.Gpu) return false;
                    const float fixedAtmoSun[3]{0.0f, 0.25f, 0.9682458f};
                    const auto fixedSceneBytes = makeS8SceneBytes(8600u, 1.5f, fixedAtmoSun, &dummyBuf, {}, {});

                    DlState st{h.get(), {}, {}, {}, fixedSceneBytes, &dummyBuf, &whiteTex, whitePixels, customLp, rbHdr.get(), packOct16Cpu, px0ShadowByte, wallShadowByte};
                    TestFramePipeline::RunParams rp{};
                    rp.HookData = &st;
                    rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                        auto* s = static_cast<DlState*>(ud);
                        auto& memory = slot.GetMemoryResource();
                        auto& luisa = s->Harness->Pipeline->Luisa();
                        FrameTextureImports imports{graph, slot, luisa.Caps()};
                        const auto pageHandle = graph.ImportPersistentOwned(s->PageBuf->Gpu);
                        graph.MarkOutput(pageHandle);
                        const auto texHandle = imports.Import(s->WhiteTex, true);
                        graph.UploadTexture(texHandle, {0u, 0u, 0u, 0u, kWhiteDim, kWhiteDim},
                                            radray::RDGTextureUploadSource::BorrowedBytes(std::as_bytes(s->WhitePixels)));
                        graph.MarkOutput(texHandle);
                        if (!s->World.Capture(memory, s->FixedAtmoScene, s->Scene, s->Harness->FakeOwner, luisa)) return false;

                        WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};
                        CompiledWorldFrame frame{};
                        frame.Scene = &s->World;
                        TitanAtmosphereOutputs atmoOut{};
                        if (!s->Atmo.Build(wg, frame, 2.0f, atmoOut)) return false;

                        auto dlProg = luisa.Acquire(shaders::TitanDeferredLightingShaderDesc());
                        if (!dlProg) return false;

                        using radray::gpu::TextureDimension;
                        using radray::gpu::TextureFormat;
                        using radray::gpu::TextureUse;
                        const auto mk2d = [&](uint32_t w, uint32_t hh, TextureFormat fmt, radray::gpu::TextureUses u) {
                            return graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                        .Width = w,
                                                        .Height = hh,
                                                        .DepthOrArraySize = 1u,
                                                        .MipLevels = 1u,
                                                        .SampleCount = 1u,
                                                        .Format = fmt,
                                                        .Usage = u});
                        };
                        const auto kIn = TextureUse::Resource | TextureUse::CopyDestination;
                        const auto gbA = mk2d(kDlW, kDlH, TextureFormat::RGBA8_UNORM, kIn);
                        const auto gbB = mk2d(kDlW, kDlH, TextureFormat::RGBA16_UINT, kIn);
                        const auto gbC = mk2d(kDlW, kDlH, TextureFormat::RGBA16_UINT, kIn);
                        const auto depthTex = mk2d(kDlW, kDlH, TextureFormat::R32_FLOAT, kIn);
                        const auto tileTex = mk2d(1u, 1u, TextureFormat::R32_UINT, kIn);
                        const auto pre0A = mk2d(1u, 1u, TextureFormat::RGBA16_FLOAT, kIn);
                        const auto shMask = mk2d(kDlW, kDlH, TextureFormat::RG8_UNORM, kIn);
                        const auto aoTex = mk2d(1u, 1u, TextureFormat::RGBA8_UNORM, kIn);
                        const auto hdrOut = mk2d(kDlW, kDlH, TextureFormat::RGBA32_FLOAT,
                                                 TextureUse::UnorderedAccess | TextureUse::CopySource);

                        std::array<uint8_t, kDlW * 4u> bytesA{};
                        bytesA.fill(255u);
                        const float invS2 = 0.70710678f;
                        const auto [upX, upY] = s->PackOct(0.0f, 1.0f, 0.0f);
                        const auto [westX, westY] = s->PackOct(-invS2, invS2, 0.0f);
                        const auto [eastX, eastY] = s->PackOct(invS2, invS2, 0.0f);
                        const uint16_t rmRough = uint16_t{200u} | (uint16_t{40u} << 8u);
                        const std::array<uint16_t, kDlW * 4u> wordsB{
                            upX, upY, 0u, rmRough,
                            upX, upY, 0u, rmRough,
                            westX, westY, 0u, rmRough,
                            eastX, eastY, 0u, rmRough};
                        const uint16_t validFlags = static_cast<uint16_t>(shaders::kTitanSurfaceValid << 4u);
                        const uint16_t fullSky = static_cast<uint16_t>(255u << 8u);
                        const std::array<uint16_t, kDlW * 4u> wordsC{
                            0u, validFlags, fullSky, 0u,
                            0u, validFlags, fullSky, 0u,
                            0u, validFlags, fullSky, 0u,
                            0u, validFlags, fullSky, 0u};
                        const std::array<float, kDlW> wordsDepth{0.02f, 0.02f, 0.02f, 0.02f};  // ~5 m Reverse-Z depth
                        const std::array<uint32_t, 1> wordsTile{shaders::kTitanTileStandardPbr};
                        const std::array<uint16_t, 4> wordsZero16{0u, 0u, 0u, 0u};
                        const std::array<uint8_t, kDlW * 2u> bytesShadow{
                            s->Px0Shadow, 255u,    // px 0: configurable tracked shadow
                            255u, 255u,            // px 1: tracked shadow = 1.0
                            s->WallShadow, 255u,   // px 2: configurable west-wall tracked shadow
                            s->WallShadow, 255u};  // px 3: configurable east-wall tracked shadow
                        const std::array<uint8_t, 4> bytesWhite{255u, 255u, 255u, 255u};

                        auto upload2d = [&](radray::RDGTextureHandle t, uint32_t w, uint32_t hh, auto dataArr) {
                            graph.UploadTexture(
                                t, {0u, 0u, 0u, 0u, w, hh},
                                radray::RDGTextureUploadSource::Generated(
                                    sizeof(dataArr), dataArr,
                                    +[](const decltype(dataArr)& v, radray::RDGUploadWriteContext& c) noexcept {
                                        if (c.Bytes.size() < sizeof(v)) return false;
                                        std::memcpy(c.Bytes.data(), &v, sizeof(v));
                                        return true;
                                    }));
                        };
                        upload2d(gbA, kDlW, kDlH, bytesA);
                        upload2d(gbB, kDlW, kDlH, wordsB);
                        upload2d(gbC, kDlW, kDlH, wordsC);
                        upload2d(depthTex, kDlW, kDlH, wordsDepth);
                        upload2d(tileTex, 1u, 1u, wordsTile);
                        upload2d(pre0A, 1u, 1u, wordsZero16);
                        upload2d(shMask, kDlW, kDlH, bytesShadow);
                        upload2d(aoTex, 1u, 1u, bytesWhite);

                        auto lp = s->Lp;
                        lp.ScreenWidth = kDlW;
                        lp.ScreenHeight = kDlH;
                        lp.Turbidity = atmoOut.Params.Turbidity;
                        lp.AerialMaxDistM = atmoOut.AerialMaxDistM;
                        lp.DimensionFlags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                        lp.PlanetRadiusKm = atmoOut.Params.PlanetRadiusKm;
                        lp.AtmosphereRadiusKm = atmoOut.Params.AtmosphereRadiusKm;
                        lp.CameraAltitudeKm = atmoOut.Params.CameraAltitudeKm;
                        lp.HasEnv = 1u;

                        const LuisaTextureInput aerialIn{
                            .Texture = atmoOut.AerialPerspective3D,
                            .View = {.Dim = TextureDimension::Dim3D,
                                     .Range = radray::gpu::SubresourceRange::AllSub(),
                                     .Usage = radray::gpu::TextureViewUsage::Resource}};
                        if (!AddLuisaComputePass(
                                graph, "Suite8.IsolatedDeferredLighting",
                                BindLuisaArgs(
                                    dlProg, lp,
                                    LuisaTextureInput{.Texture = gbA},
                                    LuisaTextureInput{.Texture = gbB},
                                    LuisaTextureInput{.Texture = gbC},
                                    LuisaTextureInput{.Texture = depthTex},
                                    LuisaTextureInput{.Texture = tileTex},
                                    LuisaTextureInput{.Texture = pre0A},
                                    LuisaTextureInput{.Texture = atmoOut.TransmittanceLut},
                                    LuisaTextureInput{.Texture = atmoOut.SkyViewLut},
                                    LuisaTextureInput{.Texture = atmoOut.TurquinLut},
                                    aerialIn,
                                    LuisaTextureInput{.Texture = shMask},
                                    LuisaTextureInput{.Texture = aoTex},
                                    LuisaTextureInput{.Texture = hdrOut}),
                                kDlW, kDlH, 1u)) {
                            return false;
                        }

                        const auto dst = graph.ImportBuffer(s->RbHdr, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                        struct HdrCpy {
                            radray::RDGTextureHandle Src;
                            radray::RDGBufferHandle Dst;
                            radray::gpu::Texture* Image{};
                        };
                        auto cp = graph.AddCopyPass(
                            "Suite8.CopyHdr", HdrCpy{hdrOut, dst},
                            +[](const HdrCpy& d, radray::RDGCopyPassContext& c) noexcept {
                                const auto t = c.ResolveBuffer(d.Dst);
                                auto& cmd = c.GetCommandBuffer();
                                cmd.CopyTextureToBuffer(t.Buffer.Get(), t.Offset, d.Image,
                                                        {0u, 1u, 0u, 1u, radray::gpu::TextureAspect::Color});
                                return cmd.IsValid();
                            },
                            +[](HdrCpy& d, radray::RDGPrepareContext& c) noexcept {
                                d.Image = &c.Resolve(d.Src);
                                return true;
                            });
                        cp.ReadTexture(hdrOut, {0u, 1u, 0u, 1u}).WriteBuffer(dst);
                        graph.MarkOutput(dst);
                        return true;
                    };

                    h->Scheduler->BeginFrame();
                    h->Pipeline->Active = &rp;
                    const auto run = h->Scheduler->RunFrame();
                    h->Scheduler->WaitIdle();
                    h->Pipeline->Active = nullptr;
                    if (run == radray::FrameRunResult::DeviceLost || !rp.Ok) return false;
                    if (!rbHdr->InvalidateMappedRange({0u, hdrPitch})) return false;
                    float rgba[kDlW * 4u]{};
                    std::memcpy(rgba, rbHdr->GetMappedData().Get(), sizeof(rgba));
                    for (uint32_t i = 0u; i < kDlW; ++i) {
                        outLuma[i] = 0.2126f * rgba[i * 4u + 0u] +
                                     0.7152f * rgba[i * 4u + 1u] +
                                     0.0722f * rgba[i * 4u + 2u];
                    }
                    return true;
                };

                // 8.6a: Fixed-atmosphere direct moon isolation (zero SkyViewLut / AerialPerspective confounding).
                {
                    shaders::TitanLightingParams baseLp{};
                    // Inverse of MakeBaseView projection (m0=1, m5=1, m11=-1, m14=0.1 -> inv: m0=1, m5=1, m14=-1, m11=10, m15=0).
                    baseLp.InvProj[0] = 1.0f;
                    baseLp.InvProj[5] = 1.0f;
                    baseLp.InvProj[11] = 10.0f;
                    baseLp.InvProj[14] = -1.0f;
                    baseLp.InvViewRot[0] = baseLp.InvViewRot[5] = baseLp.InvViewRot[10] = baseLp.InvViewRot[15] = 1.0f;
                    const float sunElev = 4.0f * 3.14159265f / 180.0f;
                    const float moonElev = 25.0f * 3.14159265f / 180.0f;
                    baseLp.SunDir[0] = 0.0f;
                    baseLp.SunDir[1] = std::sin(sunElev);
                    baseLp.SunDir[2] = std::cos(sunElev);
                    baseLp.SunIntensity = 20.0f;
                    baseLp.MoonDir[0] = 0.0f;
                    baseLp.MoonDir[1] = std::sin(moonElev);
                    baseLp.MoonDir[2] = -std::cos(moonElev);
                    baseLp.VsmLightRight[0] = 1.0f;
                    baseLp.VsmLightUp[1] = 1.0f;
                    baseLp.VsmOuterRadius = 288.0f;
                    baseLp.VsmZHalfExtent = 384.0f;
                    baseLp.VsmFlags = 1u | 2u | 8u;  // HasStatic360 | TrackingSun | Active

                    auto lpMoonOff = baseLp;
                    lpMoonOff.MoonIntensity = 0.0f;
                    auto lpMoonOn = baseLp;
                    lpMoonOn.MoonIntensity = 0.45f;

                    std::array<float, 4> hdrShadowOff{}, hdrShadowOn{}, hdrLitOff{}, hdrLitOn{};
                    CHECK(runIsolatedDeferredLighting(lpMoonOff, hdrShadowOff, 0u));
                    CHECK(runIsolatedDeferredLighting(lpMoonOn, hdrShadowOn, 0u));
                    CHECK(runIsolatedDeferredLighting(lpMoonOff, hdrLitOff, 255u));
                    CHECK(runIsolatedDeferredLighting(lpMoonOn, hdrLitOn, 255u));
                    const float moonDeltaShadow = hdrShadowOn[0] - hdrShadowOff[0];
                    const float moonDeltaLit = hdrLitOn[0] - hdrLitOff[0];
                    std::printf("world_depth_test: %s Suite8.6a isolated sunShadow=%.4f sunLit=%.4f moonDeltaShadow=%.5f moonDeltaLit=%.5f\n",
                                backendName, hdrShadowOff[0], hdrLitOff[0], moonDeltaShadow, moonDeltaLit);
                    // On the exact same pixel (identical V, N, distM, SkyViewLut, AerialPerspective), sun must be
                    // occluded when mask=0 while untracked direct moon contributes identically for mask=0 vs mask=1.
                    CHECK(hdrLitOff[0] > hdrShadowOff[0] * 3.0f);
                    CHECK(moonDeltaShadow > 0.01f);
                    CHECK(std::abs(moonDeltaShadow - moonDeltaLit) < 1e-4f);

                    // 8.9: Dawn/dusk celestial tracking switch continuity across sunDir.y = -0.02f, normalized by
                    // per-angle (mask=1 minus mask=0) direct celestial delta so moon hard-handoff jumps cannot hide.
                    auto lpZeroDirect = baseLp;
                    lpZeroDirect.SunIntensity = 0.0f;
                    lpZeroDirect.MoonIntensity = 0.0f;
                    std::array<float, 4> hdrAmbient{};
                    CHECK(runIsolatedDeferredLighting(lpZeroDirect, hdrAmbient, 0u, 0u));

                    const std::array<float, 7> kSweepSunY{-0.010f, -0.016f, -0.0195f, -0.0205f, -0.025f, -0.040f, -0.065f};
                    std::array<float, 7> westCurve{}, eastCurve{}, eastNormVis{};
                    for (size_t k = 0u; k < kSweepSunY.size(); ++k) {
                        const float sy = kSweepSunY[k];
                        const float sx = -std::sqrt(std::max(0.0f, 1.0f - sy * sy));
                        luciora_environment_desc envSweep{};
                        envSweep.struct_size = sizeof(envSweep);
                        envSweep.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                        envSweep.sun_direction[0] = sx;
                        envSweep.sun_direction[1] = sy;
                        envSweep.sun_direction[2] = 0.0f;
                        envSweep.moon_direction[0] = -sx;
                        envSweep.moon_direction[1] = -sy;
                        envSweep.moon_direction[2] = 0.0f;
                        float activeDir[3]{};
                        bool trSun = false;
                        bool trMoon = false;
                        CHECK(SelectTitanShadowLight(envSweep, activeDir, trSun, trMoon));
                        CHECK(trSun == (sy > -0.02f));
                        CHECK(trMoon == (sy <= -0.02f));

                        auto lpSweep = baseLp;
                        std::copy_n(envSweep.sun_direction, 3u, lpSweep.SunDir);
                        std::copy_n(envSweep.moon_direction, 3u, lpSweep.MoonDir);
                        lpSweep.SunIntensity = 20.0f;
                        lpSweep.MoonIntensity = 0.45f;
                        lpSweep.VsmFlags = 1u | (trSun ? 2u : 0u) | (trMoon ? 4u : 0u) | 8u;
                        std::array<float, 4> hdrShadow{}, hdrLit{};
                        CHECK(runIsolatedDeferredLighting(lpSweep, hdrShadow, 0u, 0u));
                        CHECK(runIsolatedDeferredLighting(lpSweep, hdrLit, 0u, 255u));
                        westCurve[k] = hdrShadow[2];
                        eastCurve[k] = hdrShadow[3];
                        const float fullEastDirect = hdrLit[3] - hdrAmbient[3];
                        CHECK(fullEastDirect > (k >= 2u ? 5e-4f : 1e-4f));
                        eastNormVis[k] = (hdrShadow[3] - hdrAmbient[3]) / fullEastDirect;
                    }
                    const float switchJumpWest = std::abs(westCurve[3] - westCurve[2]);
                    const float switchJumpEast = std::abs(eastCurve[3] - eastCurve[2]);
                    const float switchJumpEastNorm = std::abs(eastNormVis[3] - eastNormVis[2]);
                    std::printf("world_depth_test: %s Suite8.9 handoff jumpWest=%.6f jumpEast=%.6f eastNormJump=%.4f midVis=%.3f nightVis=%.4f\n",
                                backendName, switchJumpWest, switchJumpEast, switchJumpEastNorm, eastNormVis[5], eastNormVis[6]);
                    CHECK(switchJumpWest < 2e-4f);
                    CHECK(switchJumpEast < 2e-4f);
                    // Normalized [0, 1] direct-moon visibility rejects a 1.0->0.0 hard switch by 20x and verifies night occlusion.
                    CHECK(switchJumpEastNorm < 0.05f);
                    CHECK(eastNormVis[5] > 0.35f && eastNormVis[5] < 0.65f);
                    CHECK(eastNormVis[6] < 0.02f);
                }

                // 8.6b: End-to-end ABI-compliant twilight pipeline check.
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secGroundW{}, secGroundE{}, secTower{};
                const QuadSpec qGroundW{
                    .Pos = {{{-16.0f, 0.0f, -2.0f}, {0.0f, 0.0f, -2.0f}, {0.0f, 0.0f, -16.0f}, {-16.0f, 0.0f, -16.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qGroundE{
                    .Pos = {{{0.0f, 0.0f, -2.0f}, {16.0f, 0.0f, -2.0f}, {16.0f, 0.0f, -16.0f}, {0.0f, 0.0f, -16.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qTower{
                    .Pos = {{{-2.0f, 0.0f, 4.0f}, {-2.0f, 12.0f, 4.0f}, {2.0f, 12.0f, 4.0f}, {2.0f, 0.0f, 4.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                    .R = 200u,
                    .G = 200u,
                    .B = 200u,
                    .Alpha = 255u};
                CHECK(makeLitSection(bytes, 1u, {-16, 0, -16}, {&qGroundW, 1u}, 0u, 240u, secGroundW));
                CHECK(makeLitSection(bytes, 2u, {0, 0, -16}, {&qGroundE, 1u}, 0u, 240u, secGroundE));
                CHECK(makeLitSection(bytes, 3u, {-2, 0, 4}, {&qTower, 1u}, 0u, 240u, secTower));

                TitanWorldPipeline titanPipe;
                CHECK(titanPipe.Configure(R"({"autoExposure":false,"exposureEv":2.0,"bloomStrength":0.0})"));
                CHECK(h->UploadHeap(titanPipe, bytes));

                auto runTwilightFrame = [&](uint64_t epoch, bool moonEnabled, float& outShadowLuma, float& outLitLuma) -> bool {
                    luciora_world_view_desc view = MakeBaseView();
                    decomposeCamCoord(1.5, view.camera_block[1], view.camera_fraction[1]);
                    WorldFrameContext ctx{};
                    ctx.Block = &whiteTex;
                    ctx.Lightmap = &h->LightTex;
                    ctx.MainDepth = &h->DepthTex;
                    ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                    ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                    ctx.AtlasSamplerFormat = 0u;
                    ctx.AtlasSampling = {0u, 1u, 0.0f, 1u};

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
                    const luciora_terrain_section_desc allSecs[]{secGroundW, secGroundE, secTower};
                    const uint32_t visGround[]{1u, 2u};
                    const uint32_t updatedBytes = static_cast<uint32_t>(sizeof(allSecs));
                    const uint32_t visibleBytes = static_cast<uint32_t>(sizeof(visGround));
                    const uint32_t zero = 0u;
                    std::vector<radray::byte> deltaPayload;
                    AppendPod(deltaPayload, updatedBytes);
                    AppendPod(deltaPayload, visibleBytes);
                    AppendPod(deltaPayload, zero);
                    AppendPod(deltaPayload, zero);
                    AppendBytes(deltaPayload, allSecs, updatedBytes);
                    AppendBytes(deltaPayload, visGround, visibleBytes);

                    const float sunElev = 2.0f * 3.14159265f / 180.0f;
                    const float moonElev = 20.0f * 3.14159265f / 180.0f;
                    luciora_environment_desc envDesc{};
                    envDesc.struct_size = sizeof(envDesc);
                    envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                    envDesc.sun_direction[0] = 0.0f;
                    envDesc.sun_direction[1] = std::sin(sunElev);
                    envDesc.sun_direction[2] = std::cos(sunElev);
                    if (moonEnabled) {
                        envDesc.moon_direction[0] = 0.0f;
                        envDesc.moon_direction[1] = std::sin(moonElev);
                        envDesc.moon_direction[2] = -std::cos(moonElev);
                    }
                    envDesc.has_temporal_history = 1u;
                    std::vector<radray::byte> envPayload;
                    AppendPod(envPayload, envDesc);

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
                    appendChunk(4u, envPayload);
                    struct SceneEnvelope {
                        uint32_t Op, TotalSize;
                        uint64_t Epoch;
                        uint32_t Options, ChunkCount;
                        int64_t Now, Fade;
                    } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, 0u, 4u, 1000, 0};

                    std::vector<radray::byte> cmds;
                    struct PhaseCmd {
                        uint32_t Op, Size, Phase, Reserved;
                    } p{25u, sizeof(PhaseCmd), 1u, 0u};
                    AppendPod(cmds, p);
                    AppendPod(cmds, env);
                    cmds.insert(cmds.end(), sceneBody.begin(), sceneBody.end());

                    wire::Pass pass{};
                    pass.Opcode = 28u;
                    pass.Size = sizeof(wire::Pass) + 2u * sizeof(wire::Attachment);
                    pass.Colors = 1u;
                    pass.Depth = 1u;
                    pass.Area = {0, 0, kWidth, kHeight};
                    AppendPod(cmds, pass);
                    wire::Attachment colorAtt{};
                    colorAtt.View = {&h->ColorTex, 0u, 0u};
                    colorAtt.Clear = 1u;
                    colorAtt.Value = {{0.05f, 0.1f, 0.25f, 1.0f}};
                    AppendPod(cmds, colorAtt);
                    wire::Attachment depthAtt{};
                    depthAtt.View = {&h->DepthTex, 0u, 0u};
                    depthAtt.Clear = 1u;
                    depthAtt.Value = {{0.0f, 0.0f, 0.0f, 0.0f}};
                    AppendPod(cmds, depthAtt);
                    WorldDraw domain{};
                    domain.Opcode = 27u;
                    domain.Size = sizeof(WorldDraw);
                    domain.Domain = LUCIORA_WORLD_LIT;
                    domain.Layer = 1u;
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
                    d.Kind = 3u;
                    d.Count = 1u;
                    d.Instances = 1u;
                    d.Scissor = {0, 0, kWidth, kHeight};
                    d.Bindings = 2u;
                    AppendPod(cmds, d);
                    wire::Binding bAtlas{};
                    bAtlas.Resource = reinterpret_cast<uint64_t>(&whiteTex);
                    bAtlas.Kind = 5u;
                    bAtlas.Format = 0u;
                    bAtlas.Slot = 0u;
                    bAtlas.Routing = 0u;
                    bAtlas.Sampling = {0u, 1u, 0.0f, 1u};
                    AppendPod(cmds, bAtlas);
                    wire::Binding bLight{};
                    bLight.Resource = reinterpret_cast<uint64_t>(&h->LightTex);
                    bLight.Kind = 5u;
                    bLight.Format = 12u;
                    bLight.Slot = 1u;
                    bLight.Routing = 0u;
                    bLight.Sampling = {0u, 1u, 0.0f, 1u};
                    AppendPod(cmds, bLight);
                    struct EndPassCmd {
                        uint32_t Op, Size;
                    } endPass{13u, sizeof(EndPassCmd)};
                    AppendPod(cmds, endPass);
                    struct PhaseEnd {
                        uint32_t Op, Size, Phase, Reserved;
                    } pe{25u, sizeof(PhaseEnd), 2u, 0u};
                    AppendPod(cmds, pe);

                    FrameReadout ro{};
                    if (!h->ExecuteBatch(titanPipe, cmds, {}, true, false, UINT32_MAX, &ro)) return false;
                    auto lumaAt = [&](uint32_t px, uint32_t py) {
                        const size_t idx = (size_t{py} * kWidth + px) * 4u;
                        return (0.2126f * float(ro.Color[idx + 0u]) +
                                0.7152f * float(ro.Color[idx + 1u]) +
                                0.0722f * float(ro.Color[idx + 2u])) /
                               255.0f;
                    };
                    float sum = 0.0f;
                    uint32_t count = 0u;
                    for (uint32_t px = 28u; px <= 35u; ++px) {
                        sum += lumaAt(px, 22u);
                        ++count;
                    }
                    outShadowLuma = sum / float(count);
                    float litSum = 0.0f;
                    uint32_t litCount = 0u;
                    for (uint32_t px = 8u; px <= 12u; ++px) {
                        litSum += lumaAt(px, 22u);
                        ++litCount;
                    }
                    outLitLuma = litSum / float(litCount);
                    return true;
                };

                float moonOffLuma = 0.0f;
                float moonOffLitLuma = 0.0f;
                float moonOnLuma = 0.0f;
                float moonOnLitLuma = 0.0f;
                CHECK(runTwilightFrame(860u, false, moonOffLuma, moonOffLitLuma));
                CHECK(runTwilightFrame(861u, true, moonOnLuma, moonOnLitLuma));
                titanPipe.OnDeactivate();
                std::printf("world_depth_test: %s Suite8.6b twilight moonOff=%.4f (lit=%.4f) moonOn=%.4f delta=%.4f\n",
                            backendName, moonOffLuma, moonOffLitLuma, moonOnLuma, moonOnLuma - moonOffLuma);
                CHECK(moonOffLitLuma > moonOffLuma * 1.15f);
                CHECK(moonOnLuma > moonOffLuma + 0.005f);
            }

            // 8.7: Blocker search center tap + 128 m elevated outer penumbra (ISSUE-2) and 1/8 m low blocker
            // across Cascade 0 and Cascade 1 without 19.2 cm depth-bias swallowing (ISSUE-3).
            {
                // 8.7a: Thin 2/16 m (0.125 m) suspended rod umbra + 128 m high roof outer penumbra at +0.40 m.
                {
                    const float sunZen[3]{0.0f, 0.9998477f, 0.0174524f};
                    std::vector<uint8_t> bytes;
                    luciora_terrain_section_desc secGnd{}, secRod{}, secRoof{};
                    const QuadSpec qGnd{
                        .Pos = {{{-5.0f, 0.0f, -4.0f}, {5.0f, 0.0f, -4.0f}, {5.0f, 0.0f, -14.0f}, {-5.0f, 0.0f, -14.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qRod{
                        .Pos = {{{-2.0625f, 4.0f, -3.5f}, {-1.9375f, 4.0f, -3.5f}, {-1.9375f, 4.0f, -14.5f}, {-2.0625f, 4.0f, -14.5f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    const QuadSpec qRoof{
                        .Pos = {{{1.50f, 128.0f, 0.0f}, {6.50f, 128.0f, 0.0f}, {6.50f, 128.0f, -14.0f}, {1.50f, 128.0f, -14.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    CHECK(makeLitSection(bytes, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, secGnd));
                    CHECK(makeLitSection(bytes, 2u, {-3, 4, -15}, {&qRod, 1u}, 0u, 240u, secRod));
                    CHECK(makeLitSection(bytes, 3u, {1, 128, -14}, {&qRoof, 1u}, 0u, 240u, secRoof));
                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    const luciora_terrain_section_desc secs[]{secGnd, secRod, secRoof};
                    const uint32_t visGnd[]{1u};
                    const auto sceneBytes = makeS8SceneBytes(870u, 3.0f, sunZen, &pageBuf, secs, visGnd);
                    std::vector<uint8_t> rg;
                    S8ResolveExtra extra{};
                    CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                               true, rg, &extra));

                    bool valid87a = true;
                    auto sampleGnd = [&](float wx, float wz) -> float {
                        const float d = -wz;
                        const uint32_t px = static_cast<uint32_t>(std::clamp(((wx / d) * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                        const uint32_t py = static_cast<uint32_t>(std::clamp(((-3.0f / d) * 0.5f + 0.5f) * float(kS8H), 0.0f, float(kS8H - 1u)));
                        const size_t pIdx = size_t{py} * kS8W + px;
                        if (extra.SurfaceValid[pIdx] == 0u) valid87a = false;
                        return static_cast<float>(rg[pIdx * 2u]) / 255.0f;
                    };

                    float maxRodVis = 0.0f;
                    float maxOuterPenumbra = 0.0f;
                    float sumOuterPenumbra = 0.0f;
                    uint32_t rowSamples = 0u;
                    for (float wz = -6.5f; wz >= -11.5f; wz -= 0.5f) {
                        maxRodVis = std::max(maxRodVis, sampleGnd(-2.0f, wz));
                        const float outerV = sampleGnd(1.10f, wz);  // 0.40 m outside x=1.50 roof edge (penumbra radius = 0.592 m)
                        maxOuterPenumbra = std::max(maxOuterPenumbra, outerV);
                        sumOuterPenumbra += outerV;
                        ++rowSamples;
                    }
                    const float avgOuterPenumbra = sumOuterPenumbra / float(rowSamples);
                    const float roofUmbra = sampleGnd(2.40f, -9.0f);
                    const float roofOutsideLit = sampleGnd(0.40f, -9.0f);
                    std::printf("world_depth_test: %s Suite8.7a rodMaxVis=%.3f outer128m=(avg=%.3f max=%.3f) umbra=%.3f lit=%.3f\n",
                                backendName, maxRodVis, avgOuterPenumbra, maxOuterPenumbra, roofUmbra, roofOutsideLit);
                    CHECK(valid87a);
                    CHECK(maxRodVis < 0.35f);
                    CHECK(maxOuterPenumbra < 0.96f && avgOuterPenumbra > 0.55f && avgOuterPenumbra < 0.92f);
                    CHECK(roofUmbra == 0.0f && roofOutsideLit == 1.0f);

                    // 8.7a-ii: 64 m elevated 0.125 m thin rod off-center penumbra has zero ring-gap blind spots
                    // across IGN rotation angles (including pixel (95, 83) at x ~ -2.191 m, ~20% physical occlusion).
                    {
                        std::vector<uint8_t> bytes64;
                        luciora_terrain_section_desc secGnd64{}, secRod64{};
                        const QuadSpec qRod64{
                            .Pos = {{{-2.0625f, 64.0f, -2.5f}, {-1.9375f, 64.0f, -2.5f}, {-1.9375f, 64.0f, -15.5f}, {-2.0625f, 64.0f, -15.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        CHECK(makeLitSection(bytes64, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, secGnd64));
                        CHECK(makeLitSection(bytes64, 2u, {-3, 64, -16}, {&qRod64, 1u}, 0u, 240u, secRod64));
                        auto pageBuf64 = makePageBuf(bytes64);
                        CHECK(pageBuf64.Gpu);
                        const luciora_terrain_section_desc secs64[]{secGnd64, secRod64};
                        const auto sceneBytes64 = makeS8SceneBytes(8701u, 3.0f, sunZen, &pageBuf64, secs64, visGnd);
                        std::vector<uint8_t> rg64;
                        S8ResolveExtra extra64{};
                        CHECK(runShadowResolveCase(bytes64, &pageBuf64, sceneBytes64,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg64, &extra64));

                        const size_t px95_83 = size_t{83u} * kS8W + 95u;
                        CHECK(extra64.SurfaceValid[px95_83] != 0u);
                        const float vis95_83 = static_cast<float>(rg64[px95_83 * 2u]) / 255.0f;

                        float maxPen64 = 0.0f;
                        float sumPen64 = 0.0f;
                        uint32_t countPen64 = 0u;
                        for (uint32_t py = 74u; py <= 96u; ++py) {
                            const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                            const float d = -3.0f / ndcY;
                            const uint32_t px = static_cast<uint32_t>(std::clamp(((-2.191f / d) * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                            const size_t pIdx = size_t{py} * kS8W + px;
                            CHECK(extra64.SurfaceValid[pIdx] != 0u);
                            const float v = static_cast<float>(rg64[pIdx * 2u]) / 255.0f;
                            maxPen64 = std::max(maxPen64, v);
                            sumPen64 += v;
                            ++countPen64;
                        }
                        const float avgPen64 = sumPen64 / float(countPen64);
                        std::printf("world_depth_test: %s Suite8.7a-64m px(95,83)=%.3f penumbra=(avg=%.3f max=%.3f over %u rows)\n",
                                    backendName, vis95_83, avgPen64, maxPen64, countPen64);
                        CHECK(vis95_83 > 0.55f && vis95_83 < 0.95f);
                        CHECK(maxPen64 < 0.96f && avgPen64 > 0.65f && avgPen64 < 0.92f);
                    }

                    // 8.7a-iii: Near 4 m rod umbra alongside an unrelated 128 m roof at x = -1.375 m (0.612 m outside
                    // rod umbra pixel (102, 89) > 0.592 m solar cone) must never leak light into the near rod umbra.
                    {
                        std::vector<uint8_t> bytesAdj;
                        luciora_terrain_section_desc secGndAdj{}, secRodAdj{}, secRoofAdj{};
                        const QuadSpec qRoofAdj{
                            .Pos = {{{-1.375f, 128.0f, 0.0f}, {3.625f, 128.0f, 0.0f}, {3.625f, 128.0f, -14.0f}, {-1.375f, 128.0f, -14.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        CHECK(makeLitSection(bytesAdj, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, secGndAdj));
                        CHECK(makeLitSection(bytesAdj, 2u, {-3, 4, -15}, {&qRod, 1u}, 0u, 240u, secRodAdj));
                        CHECK(makeLitSection(bytesAdj, 3u, {-2, 128, -14}, {&qRoofAdj, 1u}, 0u, 240u, secRoofAdj));
                        auto pageBufAdj = makePageBuf(bytesAdj);
                        CHECK(pageBufAdj.Gpu);
                        const luciora_terrain_section_desc secsAdj[]{secGndAdj, secRodAdj, secRoofAdj};
                        const auto sceneBytesAdj = makeS8SceneBytes(8702u, 3.0f, sunZen, &pageBufAdj, secsAdj, visGnd);
                        std::vector<uint8_t> rgAdj;
                        S8ResolveExtra extraAdj{};
                        CHECK(runShadowResolveCase(bytesAdj, &pageBufAdj, sceneBytesAdj,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgAdj, &extraAdj));
                        const size_t px102_89 = size_t{89u} * kS8W + 102u;
                        CHECK(extraAdj.SurfaceValid[px102_89] != 0u);
                        const float vis102_89 = static_cast<float>(rgAdj[px102_89 * 2u]) / 255.0f;
                        std::printf("world_depth_test: %s Suite8.7a-cone px(102,89)=%.4f\n", backendName, vis102_89);
                        CHECK(vis102_89 < 0.05f);
                    }

                    // 8.7a-iv: 22 m elevated 0.125 m thin rod off-center penumbra (0.0486 m from edge inside 0.1018 m
                    // penumbra, pixel (99, 87), ~20.8% physical occlusion) has zero radial cone-gate blind spots.
                    {
                        std::vector<uint8_t> bytes22;
                        luciora_terrain_section_desc secGnd22{}, secRod22{};
                        const QuadSpec qRod22{
                            .Pos = {{{-2.0625f, 22.0f, -2.5f}, {-1.9375f, 22.0f, -2.5f}, {-1.9375f, 22.0f, -15.5f}, {-2.0625f, 22.0f, -15.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        CHECK(makeLitSection(bytes22, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, secGnd22));
                        CHECK(makeLitSection(bytes22, 2u, {-3, 22, -16}, {&qRod22, 1u}, 0u, 240u, secRod22));
                        auto pageBuf22 = makePageBuf(bytes22);
                        CHECK(pageBuf22.Gpu);
                        const luciora_terrain_section_desc secs22[]{secGnd22, secRod22};
                        const auto sceneBytes22 = makeS8SceneBytes(8703u, 3.0f, sunZen, &pageBuf22, secs22, visGnd);
                        std::vector<uint8_t> rg22;
                        S8ResolveExtra extra22{};
                        CHECK(runShadowResolveCase(bytes22, &pageBuf22, sceneBytes22,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg22, &extra22));

                        const size_t px99_87 = size_t{87u} * kS8W + 99u;
                        CHECK(extra22.SurfaceValid[px99_87] != 0u);
                        const float vis99_87 = static_cast<float>(rg22[px99_87 * 2u]) / 255.0f;

                        float maxPen22 = 0.0f;
                        float sumPen22 = 0.0f;
                        uint32_t countPen22 = 0u;
                        for (uint32_t py = 60u; py <= 118u; ++py) {
                            const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                            if (ndcY >= -0.05f) continue;
                            const float d = -3.0f / ndcY;
                            if (-d < -13.5f || -d > -4.5f) continue;
                            for (uint32_t px = 70u; px <= 115u; ++px) {
                                const float wx = (((float(px) + 0.5f) / float(kS8W)) * 2.0f - 1.0f) * d;
                                if (wx < -2.128f || wx > -2.070f) continue;
                                const size_t pIdx = size_t{py} * kS8W + px;
                                CHECK(extra22.SurfaceValid[pIdx] != 0u);
                                const float v = static_cast<float>(rg22[pIdx * 2u]) / 255.0f;
                                maxPen22 = std::max(maxPen22, v);
                                sumPen22 += v;
                                ++countPen22;
                            }
                        }
                        const float avgPen22 = sumPen22 / float(std::max(countPen22, 1u));
                        std::printf("world_depth_test: %s Suite8.7a-22m px(99,87)=%.3f penumbra=(avg=%.3f max=%.3f over %u px)\n",
                                    backendName, vis99_87, avgPen22, maxPen22, countPen22);
                        CHECK(vis99_87 > 0.55f && vis99_87 < 0.95f);
                        CHECK(countPen22 >= 30u && maxPen22 < 0.96f && avgPen22 > 0.55f && avgPen22 < 0.90f);
                    }

                    // 8.7a-v: Final PCF solar-cone filtering prevents an out-of-cone 4 m near plate (x <= 1.0 m)
                    // from polluting the outer penumbra of a 128 m far roof (x >= 1.50 m, including pixel (145, 80)).
                    {
                        std::vector<uint8_t> bytesPcf;
                        luciora_terrain_section_desc secGndPcf{}, secPlate4m{}, secRoofPcf{};
                        const QuadSpec qPlate4m{
                            .Pos = {{{-3.0f, 4.0f, -3.5f}, {1.0f, 4.0f, -3.5f}, {1.0f, 4.0f, -14.5f}, {-3.0f, 4.0f, -14.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        CHECK(makeLitSection(bytesPcf, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, secGndPcf));
                        CHECK(makeLitSection(bytesPcf, 2u, {-3, 4, -15}, {&qPlate4m, 1u}, 0u, 240u, secPlate4m));
                        CHECK(makeLitSection(bytesPcf, 3u, {1, 128, -14}, {&qRoof, 1u}, 0u, 240u, secRoofPcf));
                        auto pageBufPcf = makePageBuf(bytesPcf);
                        CHECK(pageBufPcf.Gpu);
                        const luciora_terrain_section_desc secsPcf[]{secGndPcf, secPlate4m, secRoofPcf};
                        const auto sceneBytesPcf = makeS8SceneBytes(8704u, 3.0f, sunZen, &pageBufPcf, secsPcf, visGnd);
                        std::vector<uint8_t> rgPcf;
                        S8ResolveExtra extraPcf{};
                        CHECK(runShadowResolveCase(bytesPcf, &pageBufPcf, sceneBytesPcf,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgPcf, &extraPcf));

                        const size_t px145_80 = size_t{80u} * kS8W + 145u;
                        CHECK(extra.SurfaceValid[px145_80] != 0u && extraPcf.SurfaceValid[px145_80] != 0u);
                        const float visBase145_80 = static_cast<float>(rg[px145_80 * 2u]) / 255.0f;
                        const float visWithPlate145_80 = static_cast<float>(rgPcf[px145_80 * 2u]) / 255.0f;

                        float maxPollutionDelta = 0.0f;
                        uint32_t checkedPcfStrip = 0u;
                        for (uint32_t py = 74u; py <= 96u; ++py) {
                            const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                            const float d = -3.0f / ndcY;
                            for (uint32_t px = 135u; px <= 175u; ++px) {
                                const float wx = (((float(px) + 0.5f) / float(kS8W)) * 2.0f - 1.0f) * d;
                                if (wx < 1.05f || wx > 1.45f) continue;
                                const size_t pIdx = size_t{py} * kS8W + px;
                                CHECK(extra.SurfaceValid[pIdx] != 0u && extraPcf.SurfaceValid[pIdx] != 0u);
                                const float vBase = static_cast<float>(rg[pIdx * 2u]) / 255.0f;
                                const float vPlate = static_cast<float>(rgPcf[pIdx * 2u]) / 255.0f;
                                maxPollutionDelta = std::max(maxPollutionDelta, std::abs(vPlate - vBase));
                                ++checkedPcfStrip;
                            }
                        }
                        // Control point directly under the 4 m near plate (x = 0.50 m, z = -9.0 m) must be pure umbra.
                        const uint32_t plateCtrlPx = static_cast<uint32_t>(((0.50f / 9.0f) * 0.5f + 0.5f) * float(kS8W));
                        const uint32_t plateCtrlPy = static_cast<uint32_t>(((-3.0f / 9.0f) * 0.5f + 0.5f) * float(kS8H));
                        const float plateUmbraVis = static_cast<float>(rgPcf[(size_t{plateCtrlPy} * kS8W + plateCtrlPx) * 2u]) / 255.0f;
                        std::printf("world_depth_test: %s Suite8.7a-pcfCone px(145,80)=(base=%.4f plate=%.4f) maxDelta=%.5f (%u px) plateUmbra=%.4f\n",
                                    backendName, visBase145_80, visWithPlate145_80, maxPollutionDelta, checkedPcfStrip, plateUmbraVis);
                        CHECK(visBase145_80 > 0.70f && visBase145_80 < 0.96f);
                        CHECK(std::abs(visWithPlate145_80 - visBase145_80) < 1e-4f);
                        CHECK(checkedPcfStrip >= 80u && maxPollutionDelta < 1e-4f);
                        CHECK(plateUmbraVis == 0.0f);
                    }

                    // 8.7a-vi: Dual-layer occlusion monotonicity when a 4 m near plate (x <= 1.4375 m) and 128 m
                    // far roof (x >= 1.50 m) simultaneously overlap the solar cone (including pixel (151, 79)).
                    // Adding an opaque foreground blocker must never brighten the far roof's penumbra.
                    {
                        std::vector<uint8_t> bytesDual;
                        luciora_terrain_section_desc secGndDual{}, secNearDual{}, secRoofDual{};
                        const QuadSpec qNearDual{
                            .Pos = {{{-3.0f, 4.0f, -3.5f}, {1.4375f, 4.0f, -3.5f}, {1.4375f, 4.0f, -14.5f}, {-3.0f, 4.0f, -14.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        CHECK(makeLitSection(bytesDual, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, secGndDual));
                        CHECK(makeLitSection(bytesDual, 2u, {-3, 4, -15}, {&qNearDual, 1u}, 0u, 240u, secNearDual));
                        CHECK(makeLitSection(bytesDual, 3u, {1, 128, -14}, {&qRoof, 1u}, 0u, 240u, secRoofDual));
                        auto pageBufDual = makePageBuf(bytesDual);
                        CHECK(pageBufDual.Gpu);
                        const luciora_terrain_section_desc secsDual[]{secGndDual, secNearDual, secRoofDual};
                        const auto sceneBytesDual = makeS8SceneBytes(8705u, 3.0f, sunZen, &pageBufDual, secsDual, visGnd);
                        std::vector<uint8_t> rgDual;
                        S8ResolveExtra extraDual{};
                        CHECK(runShadowResolveCase(bytesDual, &pageBufDual, sceneBytesDual,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgDual, &extraDual));

                        const size_t px151_79 = size_t{79u} * kS8W + 151u;
                        CHECK(extra.SurfaceValid[px151_79] != 0u && extraDual.SurfaceValid[px151_79] != 0u);
                        const float visRoof151_79 = static_cast<float>(rg[px151_79 * 2u]) / 255.0f;
                        const float visDual151_79 = static_cast<float>(rgDual[px151_79 * 2u]) / 255.0f;

                        const size_t px152_80 = size_t{80u} * kS8W + 152u;
                        CHECK(extra.SurfaceValid[px152_80] != 0u && extraDual.SurfaceValid[px152_80] != 0u);
                        const float visRoof152_80 = static_cast<float>(rg[px152_80 * 2u]) / 255.0f;
                        const float visDual152_80 = static_cast<float>(rgDual[px152_80 * 2u]) / 255.0f;

                        float maxBrightening = 0.0f;
                        float maxOutOfConeDarkening = 0.0f;
                        uint32_t checkedDualStrip = 0u;
                        uint32_t checkedOutOfConeInner = 0u;
                        for (uint32_t py = 74u; py <= 96u; ++py) {
                            const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                            const float d = -3.0f / ndcY;
                            for (uint32_t px = 135u; px <= 195u; ++px) {
                                const float wx = (((float(px) + 0.5f) / float(kS8W)) * 2.0f - 1.0f) * d;
                                if (wx < 0.95f || wx > 2.20f) continue;
                                const size_t pIdx = size_t{py} * kS8W + px;
                                CHECK(extra.SurfaceValid[pIdx] != 0u && extraDual.SurfaceValid[pIdx] != 0u);
                                const float vRoof = static_cast<float>(rg[pIdx * 2u]) / 255.0f;
                                const float vDual = static_cast<float>(rgDual[pIdx * 2u]) / 255.0f;
                                maxBrightening = std::max(maxBrightening, vDual - vRoof);
                                ++checkedDualStrip;
                                // For wx >= 1.48 m (> 1.4375 m + 0.0185 m near-plate solar cone + 1.5 texels),
                                // the 4 m near plate is completely outside the solar cone and must not darken the roof penumbra.
                                if (wx >= 1.48f) {
                                    maxOutOfConeDarkening = std::max(maxOutOfConeDarkening, vRoof - vDual);
                                    ++checkedOutOfConeInner;
                                }
                            }
                        }
                        std::printf("world_depth_test: %s Suite8.7a-dualMono px(151,79)=(%.4f->%.4f) px(152,80)=(%.4f->%.4f) maxBright=%.5f (%u px) maxDarkOut=%.5f (%u px)\n",
                                    backendName, visRoof151_79, visDual151_79, visRoof152_80, visDual152_80,
                                    maxBrightening, checkedDualStrip, maxOutOfConeDarkening, checkedOutOfConeInner);
                        CHECK(visRoof151_79 > 0.45f && visRoof151_79 < 0.65f);
                        CHECK(visDual151_79 > 0.35f && visDual151_79 <= visRoof151_79 + 1e-4f);
                        CHECK(visRoof152_80 > 0.40f && visRoof152_80 < 0.60f);
                        CHECK(std::abs(visDual152_80 - visRoof152_80) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(checkedDualStrip >= 200u && maxBrightening <= (1.0f / 255.0f + 1e-4f));
                        CHECK(checkedOutOfConeInner >= 150u && maxOutOfConeDarkening <= (1.0f / 255.0f + 1e-4f));
                    }

                    // 8.7a-viii: Deferred sector pullback prevents an out-of-cone 4 m narrow foreground plate
                    // (x in [1.3125, 1.50]) from consuming angular sectors and erasing a 100 m roof penumbra
                    // (including pixel (146, 82) at x ~ 1.220 m).
                    {
                        const QuadSpec qRoof100{
                            .Pos = {{{1.50f, 100.0f, 0.0f}, {6.50f, 100.0f, 0.0f}, {6.50f, 100.0f, -14.0f}, {1.50f, 100.0f, -14.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qNear16{
                            .Pos = {{{1.3125f, 4.0f, -3.5f}, {1.50f, 4.0f, -3.5f}, {1.50f, 4.0f, -14.5f}, {1.3125f, 4.0f, -14.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytesR100, bytesR100P;
                        luciora_terrain_section_desc sG0{}, sR0{}, sG1{}, sN1{}, sR1{};
                        CHECK(makeLitSection(bytesR100, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, sG0));
                        CHECK(makeLitSection(bytesR100, 2u, {1, 100, -14}, {&qRoof100, 1u}, 0u, 240u, sR0));
                        CHECK(makeLitSection(bytesR100P, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, sG1));
                        CHECK(makeLitSection(bytesR100P, 2u, {1, 4, -15}, {&qNear16, 1u}, 0u, 240u, sN1));
                        CHECK(makeLitSection(bytesR100P, 3u, {1, 100, -14}, {&qRoof100, 1u}, 0u, 240u, sR1));
                        auto pbR100 = makePageBuf(bytesR100);
                        auto pbR100P = makePageBuf(bytesR100P);
                        CHECK(pbR100.Gpu && pbR100P.Gpu);
                        const luciora_terrain_section_desc secsR100[]{sG0, sR0};
                        const luciora_terrain_section_desc secsR100P[]{sG1, sN1, sR1};
                        const auto scR100 = makeS8SceneBytes(8707u, 3.0f, sunZen, &pbR100, secsR100, visGnd);
                        const auto scR100P = makeS8SceneBytes(8708u, 3.0f, sunZen, &pbR100P, secsR100P, visGnd);
                        std::vector<uint8_t> rgR100, rgR100P;
                        S8ResolveExtra exR100{}, exR100P{};
                        CHECK(runShadowResolveCase(bytesR100, &pbR100, scR100,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgR100, &exR100));
                        CHECK(runShadowResolveCase(bytesR100P, &pbR100P, scR100P,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgR100P, &exR100P));

                        const size_t px146_82 = size_t{82u} * kS8W + 146u;
                        CHECK(exR100.SurfaceValid[px146_82] != 0u && exR100P.SurfaceValid[px146_82] != 0u);
                        const float vBase146_82 = static_cast<float>(rgR100[px146_82 * 2u]) / 255.0f;
                        const float vPlate146_82 = static_cast<float>(rgR100P[px146_82 * 2u]) / 255.0f;
                        float maxDelta16 = 0.0f;
                        uint32_t cnt16 = 0u;
                        for (uint32_t py = 74u; py <= 96u; ++py) {
                            const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                            const float d = -3.0f / ndcY;
                            for (uint32_t px = 135u; px <= 170u; ++px) {
                                const float wx = (((float(px) + 0.5f) / float(kS8W)) * 2.0f - 1.0f) * d;
                                if (wx < 1.05f || wx > 1.28f) continue;
                                const size_t pIdx = size_t{py} * kS8W + px;
                                CHECK(exR100.SurfaceValid[pIdx] != 0u && exR100P.SurfaceValid[pIdx] != 0u);
                                const float vb = static_cast<float>(rgR100[pIdx * 2u]) / 255.0f;
                                const float vp = static_cast<float>(rgR100P[pIdx * 2u]) / 255.0f;
                                maxDelta16 = std::max(maxDelta16, std::abs(vp - vb));
                                ++cnt16;
                            }
                        }
                        std::printf("world_depth_test: %s Suite8.7a-sectorPull px(146,82)=(%.4f->%.4f) maxDelta=%.5f (%u px)\n",
                                    backendName, vBase146_82, vPlate146_82, maxDelta16, cnt16);
                        CHECK(vBase146_82 > 0.70f && vBase146_82 < 0.92f);
                        CHECK(std::abs(vPlate146_82 - vBase146_82) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(cnt16 >= 50u && maxDelta16 <= (1.0f / 255.0f + 1e-4f));

                        // Higher-score invalid foreground plate (53 m at x in [1.3125, 1.50]) must not evict
                        // a lower-score valid far roof candidate (140 m at x >= 1.50) in the same sector (ISSUE-16).
                        const QuadSpec qRoof140{
                            .Pos = {{{1.50f, 140.0f, 0.0f}, {6.50f, 140.0f, 0.0f}, {6.50f, 140.0f, -14.0f}, {1.50f, 140.0f, -14.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qNear53{
                            .Pos = {{{1.3125f, 53.0f, -3.5f}, {1.50f, 53.0f, -3.5f}, {1.50f, 53.0f, -14.5f}, {1.3125f, 53.0f, -14.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytesR140, bytesR140P;
                        luciora_terrain_section_desc sG140_0{}, sR140_0{}, sG140_1{}, sN53_1{}, sR140_1{};
                        CHECK(makeLitSection(bytesR140, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, sG140_0));
                        CHECK(makeLitSection(bytesR140, 2u, {1, 140, -14}, {&qRoof140, 1u}, 0u, 240u, sR140_0));
                        CHECK(makeLitSection(bytesR140P, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, sG140_1));
                        CHECK(makeLitSection(bytesR140P, 2u, {1, 53, -15}, {&qNear53, 1u}, 0u, 240u, sN53_1));
                        CHECK(makeLitSection(bytesR140P, 3u, {1, 140, -14}, {&qRoof140, 1u}, 0u, 240u, sR140_1));
                        auto pbR140 = makePageBuf(bytesR140);
                        auto pbR140P = makePageBuf(bytesR140P);
                        CHECK(pbR140.Gpu && pbR140P.Gpu);
                        const luciora_terrain_section_desc secsR140[]{sG140_0, sR140_0};
                        const luciora_terrain_section_desc secsR140P[]{sG140_1, sN53_1, sR140_1};
                        const auto scR140 = makeS8SceneBytes(8720u, 3.0f, sunZen, &pbR140, secsR140, visGnd);
                        const auto scR140P = makeS8SceneBytes(8721u, 3.0f, sunZen, &pbR140P, secsR140P, visGnd);
                        std::vector<uint8_t> rgR140, rgR140P;
                        S8ResolveExtra exR140{}, exR140P{};
                        CHECK(runShadowResolveCase(bytesR140, &pbR140, scR140,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgR140, &exR140));
                        CHECK(runShadowResolveCase(bytesR140P, &pbR140P, scR140P,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgR140P, &exR140P));
                        const size_t px144_80 = size_t{80u} * kS8W + 144u;
                        CHECK(exR140.SurfaceValid[px144_80] != 0u && exR140P.SurfaceValid[px144_80] != 0u);
                        const float vBase144_80 = static_cast<float>(rgR140[px144_80 * 2u]) / 255.0f;
                        const float vPlate144_80 = static_cast<float>(rgR140P[px144_80 * 2u]) / 255.0f;

                        // When a 55 m narrow foreground plate actually hits on primary pullback (sectorPrimaryHit = 1),
                        // remaining pullback budget must still confirm the 140 m far roof envelope at pixel (144, 81) (ISSUE-16).
                        const QuadSpec qNear55{
                            .Pos = {{{1.3125f, 55.0f, -3.5f}, {1.50f, 55.0f, -3.5f}, {1.50f, 55.0f, -14.5f}, {1.3125f, 55.0f, -14.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytesR140P55;
                        luciora_terrain_section_desc sG140_2{}, sN55_2{}, sR140_2{};
                        CHECK(makeLitSection(bytesR140P55, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, sG140_2));
                        CHECK(makeLitSection(bytesR140P55, 2u, {1, 55, -15}, {&qNear55, 1u}, 0u, 240u, sN55_2));
                        CHECK(makeLitSection(bytesR140P55, 3u, {1, 140, -14}, {&qRoof140, 1u}, 0u, 240u, sR140_2));
                        auto pbR140P55 = makePageBuf(bytesR140P55);
                        CHECK(pbR140P55.Gpu);
                        const luciora_terrain_section_desc secsR140P55[]{sG140_2, sN55_2, sR140_2};
                        const auto scR140P55 = makeS8SceneBytes(8725u, 3.0f, sunZen, &pbR140P55, secsR140P55, visGnd);
                        std::vector<uint8_t> rgR140P55;
                        S8ResolveExtra exR140P55{};
                        CHECK(runShadowResolveCase(bytesR140P55, &pbR140P55, scR140P55,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgR140P55, &exR140P55));
                        const size_t px144_81 = size_t{81u} * kS8W + 144u;
                        CHECK(exR140.SurfaceValid[px144_81] != 0u && exR140P55.SurfaceValid[px144_81] != 0u);
                        const float vBase144_81 = static_cast<float>(rgR140[px144_81 * 2u]) / 255.0f;
                        const float vPlate55_144_81 = static_cast<float>(rgR140P55[px144_81 * 2u]) / 255.0f;
                        std::printf("world_depth_test: %s Suite8.7a-sectorAlt px(144,80)=(%.4f->%.4f) px(144,81)=(%.4f->%.4f)\n",
                                    backendName, vBase144_80, vPlate144_80, vBase144_81, vPlate55_144_81);
                        CHECK(vBase144_80 > 0.80f && vBase144_80 < 0.94f);
                        CHECK(std::abs(vPlate144_80 - vBase144_80) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(vBase144_81 > 0.80f && vBase144_81 < 0.94f);
                        CHECK(vPlate55_144_81 <= vBase144_81 + (1.0f / 255.0f + 1e-4f));
                        CHECK(std::abs(vPlate55_144_81 - vBase144_81) <= (1.0f / 255.0f + 1e-4f));
                    }

                    // 8.7a-ix: Three-layer blocker hierarchy (both near-in-cone + mid-out-of-cone and
                    // reversed mid-in-cone + near-out-of-cone, plus negative depth-jump rejection).
                    {
                        const QuadSpec qMid40{
                            .Pos = {{{-3.0f, 40.0f, -2.0f}, {-2.25f, 40.0f, -2.0f}, {-2.25f, 40.0f, -15.0f}, {-3.0f, 40.0f, -15.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qRoof19{
                            .Pos = {{{-1.625f, 128.0f, 0.0f}, {3.625f, 128.0f, 0.0f}, {3.625f, 128.0f, -14.0f}, {-1.625f, 128.0f, -14.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes3L;
                        luciora_terrain_section_desc sG3{}, sRod3{}, sMid3{}, sRoof3{};
                        CHECK(makeLitSection(bytes3L, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, sG3));
                        CHECK(makeLitSection(bytes3L, 2u, {-3, 4, -15}, {&qRod, 1u}, 0u, 240u, sRod3));
                        CHECK(makeLitSection(bytes3L, 3u, {-3, 40, -15}, {&qMid40, 1u}, 0u, 240u, sMid3));
                        CHECK(makeLitSection(bytes3L, 4u, {-2, 128, -14}, {&qRoof19, 1u}, 0u, 240u, sRoof3));
                        auto pb3L = makePageBuf(bytes3L);
                        CHECK(pb3L.Gpu);
                        const luciora_terrain_section_desc secs3L[]{sG3, sRod3, sMid3, sRoof3};
                        const auto sc3L = makeS8SceneBytes(8709u, 3.0f, sunZen, &pb3L, secs3L, visGnd);
                        std::vector<uint8_t> rg3L;
                        S8ResolveExtra ex3L{};
                        CHECK(runShadowResolveCase(bytes3L, &pb3L, sc3L,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg3L, &ex3L));
                        const size_t px102_89 = size_t{89u} * kS8W + 102u;
                        const size_t px94_78 = size_t{78u} * kS8W + 94u;
                        CHECK(ex3L.SurfaceValid[px102_89] != 0u && ex3L.SurfaceValid[px94_78] != 0u);
                        const float v3L_102_89 = static_cast<float>(rg3L[px102_89 * 2u]) / 255.0f;
                        const float v3L_94_78 = static_cast<float>(rg3L[px94_78 * 2u]) / 255.0f;

                        // Reversed hierarchy (ISSUE-19): 40 m umbra plate + out-of-cone 4 m plate (rReproj < rNear) + 128 m roof.
                        const QuadSpec qUmbra40{
                            .Pos = {{{-2.25f, 40.0f, -2.0f}, {-1.75f, 40.0f, -2.0f}, {-1.75f, 40.0f, -15.0f}, {-2.25f, 40.0f, -15.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qOut4{
                            .Pos = {{{-3.0f, 4.0f, -2.0f}, {-2.3125f, 4.0f, -2.0f}, {-2.3125f, 4.0f, -15.0f}, {-3.0f, 4.0f, -15.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes3LRev;
                        luciora_terrain_section_desc sGR{}, sOut4{}, sUmbra40{}, sRoofR{};
                        CHECK(makeLitSection(bytes3LRev, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, sGR));
                        CHECK(makeLitSection(bytes3LRev, 2u, {-3, 4, -15}, {&qOut4, 1u}, 0u, 240u, sOut4));
                        CHECK(makeLitSection(bytes3LRev, 3u, {-3, 40, -15}, {&qUmbra40, 1u}, 0u, 240u, sUmbra40));
                        CHECK(makeLitSection(bytes3LRev, 4u, {-2, 128, -14}, {&qRoof19, 1u}, 0u, 240u, sRoofR));
                        auto pb3LRev = makePageBuf(bytes3LRev);
                        CHECK(pb3LRev.Gpu);
                        const luciora_terrain_section_desc secs3LRev[]{sGR, sOut4, sUmbra40, sRoofR};
                        const auto sc3LRev = makeS8SceneBytes(8722u, 3.0f, sunZen, &pb3LRev, secs3LRev, visGnd);
                        std::vector<uint8_t> rg3LRev;
                        S8ResolveExtra ex3LRev{};
                        CHECK(runShadowResolveCase(bytes3LRev, &pb3LRev, sc3LRev,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg3LRev, &ex3LRev));
                        CHECK(ex3LRev.SurfaceValid[px102_89] != 0u && ex3LRev.SurfaceValid[px94_78] != 0u);
                        const float vRev_102_89 = static_cast<float>(rg3LRev[px102_89 * 2u]) / 255.0f;
                        const float vRev_94_78 = static_cast<float>(rg3LRev[px94_78 * 2u]) / 255.0f;

                        // Negative depth-jump rejection (ISSUE-17): out-of-cone 28 m plate must not accept reprojection onto 20 m narrow plate.
                        const QuadSpec qNarrow20{
                            .Pos = {{{1.25f, 20.0f, -3.5f}, {1.375f, 20.0f, -3.5f}, {1.375f, 20.0f, -14.5f}, {1.25f, 20.0f, -14.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qPlate28{
                            .Pos = {{{-3.0f, 28.0f, -3.5f}, {1.25f, 28.0f, -3.5f}, {1.25f, 28.0f, -14.5f}, {-3.0f, 28.0f, -14.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes17A, bytes17B;
                        luciora_terrain_section_desc sG17A{}, sN20A{}, sR17A{}, sG17B{}, sP28B{}, sN20B{}, sR17B{};
                        CHECK(makeLitSection(bytes17A, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, sG17A));
                        CHECK(makeLitSection(bytes17A, 2u, {1, 20, -15}, {&qNarrow20, 1u}, 0u, 240u, sN20A));
                        CHECK(makeLitSection(bytes17A, 3u, {1, 128, -14}, {&qRoof, 1u}, 0u, 240u, sR17A));
                        CHECK(makeLitSection(bytes17B, 1u, {-5, 0, -14}, {&qGnd, 1u}, 0u, 240u, sG17B));
                        CHECK(makeLitSection(bytes17B, 2u, {-3, 28, -15}, {&qPlate28, 1u}, 0u, 240u, sP28B));
                        CHECK(makeLitSection(bytes17B, 3u, {1, 20, -15}, {&qNarrow20, 1u}, 0u, 240u, sN20B));
                        CHECK(makeLitSection(bytes17B, 4u, {1, 128, -14}, {&qRoof, 1u}, 0u, 240u, sR17B));
                        auto pb17A = makePageBuf(bytes17A);
                        auto pb17B = makePageBuf(bytes17B);
                        CHECK(pb17A.Gpu && pb17B.Gpu);
                        const luciora_terrain_section_desc secs17A[]{sG17A, sN20A, sR17A};
                        const luciora_terrain_section_desc secs17B[]{sG17B, sP28B, sN20B, sR17B};
                        const auto sc17A = makeS8SceneBytes(8723u, 3.0f, sunZen, &pb17A, secs17A, visGnd);
                        const auto sc17B = makeS8SceneBytes(8724u, 3.0f, sunZen, &pb17B, secs17B, visGnd);
                        std::vector<uint8_t> rg17A, rg17B;
                        S8ResolveExtra ex17A{}, ex17B{};
                        CHECK(runShadowResolveCase(bytes17A, &pb17A, sc17A,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17A, &ex17A));
                        CHECK(runShadowResolveCase(bytes17B, &pb17B, sc17B,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17B, &ex17B));
                        const size_t px153_74 = size_t{74u} * kS8W + 153u;
                        CHECK(ex17A.SurfaceValid[px153_74] != 0u && ex17B.SurfaceValid[px153_74] != 0u);
                        const float v17Base = static_cast<float>(rg17A[px153_74 * 2u]) / 255.0f;
                        const float v17Plate28 = static_cast<float>(rg17B[px153_74 * 2u]) / 255.0f;

                        std::printf("world_depth_test: %s Suite8.7a-3layer fwd=(%.4f,%.4f) rev=(%.4f,%.4f) negJump(153,74)=(%.4f->%.4f)\n",
                                    backendName, v3L_102_89, v3L_94_78, vRev_102_89, vRev_94_78, v17Base, v17Plate28);
                        CHECK(v3L_102_89 < 0.05f && v3L_94_78 < 0.05f);
                        CHECK(vRev_102_89 < 0.05f && vRev_94_78 < 0.05f);
                        CHECK(v17Base > 0.50f && v17Base < 0.65f);
                        CHECK(std::abs(v17Plate28 - v17Base) <= (1.0f / 255.0f + 1e-4f));

                        // Detached 92 m grazing wall separation under 0.573 deg sunrise (far wall x = 100, z in [-6.375, -4]
                        // vs out-of-cone near wall x = 8, z in [-20, -6.4375] at pixel (116, 67)): Reverse-Z max-depth
                        // ray-projection check must reject cross-wall perpH drift without darkening 0.50 -> 0.25 (ISSUE-17).
                        const float invLen17G = 1.0f / std::sqrt(1.0f + 0.01f * 0.01f);
                        const float sun17G[3]{1.0f * invLen17G, 0.01f * invLen17G, 0.0f};
                        const QuadSpec qGnd17G{
                            .Pos = {{{-16.0f, 0.0f, -4.0f}, {0.0f, 0.0f, -4.0f}, {0.0f, 0.0f, -20.0f}, {-16.0f, 0.0f, -20.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 255u,
                            .G = 255u,
                            .B = 255u,
                            .Alpha = 255u};
                        const QuadSpec qFarW100{
                            .Pos = {{{100.0f, 0.0f, -4.0f}, {100.0f, 3.0f, -4.0f}, {100.0f, 3.0f, -6.375f}, {100.0f, 0.0f, -6.375f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qNearW8{
                            .Pos = {{{8.0f, 0.0f, -6.4375f}, {8.0f, 3.0f, -6.4375f}, {8.0f, 3.0f, -20.0f}, {8.0f, 0.0f, -20.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes17GFar, bytes17GBoth;
                        luciora_terrain_section_desc sG17GF{}, sW100F{}, sG17GB{}, sW100B{}, sW8B{};
                        CHECK(makeLitSection(bytes17GFar, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17GF));
                        CHECK(makeLitSection(bytes17GFar, 2u, {100, 0, -7}, {&qFarW100, 1u}, 0u, 240u, sW100F));
                        CHECK(makeLitSection(bytes17GBoth, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17GB));
                        CHECK(makeLitSection(bytes17GBoth, 2u, {100, 0, -7}, {&qFarW100, 1u}, 0u, 240u, sW100B));
                        CHECK(makeLitSection(bytes17GBoth, 3u, {8, 0, -20}, {&qNearW8, 1u}, 0u, 240u, sW8B));
                        auto pb17GFar = makePageBuf(bytes17GFar);
                        auto pb17GBoth = makePageBuf(bytes17GBoth);
                        CHECK(pb17GFar.Gpu && pb17GBoth.Gpu);
                        const luciora_terrain_section_desc secs17GFar[]{sG17GF, sW100F};
                        const luciora_terrain_section_desc secs17GBoth[]{sG17GB, sW100B, sW8B};
                        const auto sc17GFar = makeS8SceneBytes(8726u, 3.0f, sun17G, &pb17GFar, secs17GFar, visGnd);
                        const auto sc17GBoth = makeS8SceneBytes(8727u, 3.0f, sun17G, &pb17GBoth, secs17GBoth, visGnd);
                        std::vector<uint8_t> rg17GFar, rg17GBoth;
                        S8ResolveExtra ex17GFar{}, ex17GBoth{};
                        CHECK(runShadowResolveCase(bytes17GFar, &pb17GFar, sc17GFar,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17GFar, &ex17GFar));
                        CHECK(runShadowResolveCase(bytes17GBoth, &pb17GBoth, sc17GBoth,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17GBoth, &ex17GBoth));
                        const size_t px116_67 = size_t{67u} * kS8W + 116u;
                        CHECK(ex17GFar.SurfaceValid[px116_67] != 0u && ex17GBoth.SurfaceValid[px116_67] != 0u);
                        const float v17GFar = static_cast<float>(rg17GFar[px116_67 * 2u]) / 255.0f;
                        const float v17GBoth = static_cast<float>(rg17GBoth[px116_67 * 2u]) / 255.0f;

                        // Direct rNear hit max-depth ray-projection check (ISSUE-17): far wall x = 100, z in [-7.5, -4]
                        // plus out-of-cone near wall x = 7, z in [-20, -7.5] at pixel (110, 76) must reject rNear taps
                        // that hit the 100 m wall when their physical solar-cone projection falls in an empty rFar texel.
                        const QuadSpec qFarW100_75{
                            .Pos = {{{100.0f, 0.0f, -4.0f}, {100.0f, 3.0f, -4.0f}, {100.0f, 3.0f, -7.5f}, {100.0f, 0.0f, -7.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qNearW7_75{
                            .Pos = {{{7.0f, 0.0f, -7.5f}, {7.0f, 3.0f, -7.5f}, {7.0f, 3.0f, -20.0f}, {7.0f, 0.0f, -20.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes17NFar, bytes17NBoth;
                        luciora_terrain_section_desc sG17NF{}, sW100NF{}, sG17NB{}, sW100NB{}, sW7NB{};
                        CHECK(makeLitSection(bytes17NFar, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17NF));
                        CHECK(makeLitSection(bytes17NFar, 2u, {100, 0, -8}, {&qFarW100_75, 1u}, 0u, 240u, sW100NF));
                        CHECK(makeLitSection(bytes17NBoth, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17NB));
                        CHECK(makeLitSection(bytes17NBoth, 2u, {100, 0, -8}, {&qFarW100_75, 1u}, 0u, 240u, sW100NB));
                        CHECK(makeLitSection(bytes17NBoth, 3u, {7, 0, -20}, {&qNearW7_75, 1u}, 0u, 240u, sW7NB));
                        auto pb17NFar = makePageBuf(bytes17NFar);
                        auto pb17NBoth = makePageBuf(bytes17NBoth);
                        CHECK(pb17NFar.Gpu && pb17NBoth.Gpu);
                        const luciora_terrain_section_desc secs17NFar[]{sG17NF, sW100NF};
                        const luciora_terrain_section_desc secs17NBoth[]{sG17NB, sW100NB, sW7NB};
                        const auto sc17NFar = makeS8SceneBytes(8728u, 3.0f, sun17G, &pb17NFar, secs17NFar, visGnd);
                        const auto sc17NBoth = makeS8SceneBytes(8729u, 3.0f, sun17G, &pb17NBoth, secs17NBoth, visGnd);
                        std::vector<uint8_t> rg17NFar, rg17NBoth;
                        S8ResolveExtra ex17NFar{}, ex17NBoth{};
                        CHECK(runShadowResolveCase(bytes17NFar, &pb17NFar, sc17NFar,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17NFar, &ex17NFar));
                        CHECK(runShadowResolveCase(bytes17NBoth, &pb17NBoth, sc17NBoth,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17NBoth, &ex17NBoth));
                        const size_t px110_76 = size_t{76u} * kS8W + 110u;
                        CHECK(ex17NFar.SurfaceValid[px110_76] != 0u && ex17NBoth.SurfaceValid[px110_76] != 0u);
                        const float v17NFar = static_cast<float>(rg17NFar[px110_76 * 2u]) / 255.0f;
                        const float v17NBoth = static_cast<float>(rg17NBoth[px110_76 * 2u]) / 255.0f;

                        // Short-distance 7.5 m wall separation (far wall x = 31, z in [-5.5, -4] plus out-of-cone
                        // near wall x = 23.5, z in [-20, -5.5625] at pixel (107, 57)): max-depth contradiction must
                        // also gate the rRayNear <= rNearTap + 1.5*texelSize branch (0.3125 -> 0.3125, ISSUE-17).
                        const QuadSpec qFarW31{
                            .Pos = {{{31.0f, 0.0f, -4.0f}, {31.0f, 3.0f, -4.0f}, {31.0f, 3.0f, -5.5f}, {31.0f, 0.0f, -5.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qNearW23_5{
                            .Pos = {{{23.5f, 0.0f, -5.5625f}, {23.5f, 3.0f, -5.5625f}, {23.5f, 3.0f, -20.0f}, {23.5f, 0.0f, -20.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes17SFar, bytes17SBoth;
                        luciora_terrain_section_desc sG17SF{}, sW31SF{}, sG17SB{}, sW31SB{}, sW23SB{};
                        CHECK(makeLitSection(bytes17SFar, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17SF));
                        CHECK(makeLitSection(bytes17SFar, 2u, {31, 0, -6}, {&qFarW31, 1u}, 0u, 240u, sW31SF));
                        CHECK(makeLitSection(bytes17SBoth, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17SB));
                        CHECK(makeLitSection(bytes17SBoth, 2u, {31, 0, -6}, {&qFarW31, 1u}, 0u, 240u, sW31SB));
                        CHECK(makeLitSection(bytes17SBoth, 3u, {23, 0, -20}, {&qNearW23_5, 1u}, 0u, 240u, sW23SB));
                        auto pb17SFar = makePageBuf(bytes17SFar);
                        auto pb17SBoth = makePageBuf(bytes17SBoth);
                        CHECK(pb17SFar.Gpu && pb17SBoth.Gpu);
                        const luciora_terrain_section_desc secs17SFar[]{sG17SF, sW31SF};
                        const luciora_terrain_section_desc secs17SBoth[]{sG17SB, sW31SB, sW23SB};
                        const auto sc17SFar = makeS8SceneBytes(8730u, 3.0f, sun17G, &pb17SFar, secs17SFar, visGnd);
                        const auto sc17SBoth = makeS8SceneBytes(8731u, 3.0f, sun17G, &pb17SBoth, secs17SBoth, visGnd);
                        std::vector<uint8_t> rg17SFar, rg17SBoth;
                        S8ResolveExtra ex17SFar{}, ex17SBoth{};
                        CHECK(runShadowResolveCase(bytes17SFar, &pb17SFar, sc17SFar,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17SFar, &ex17SFar));
                        CHECK(runShadowResolveCase(bytes17SBoth, &pb17SBoth, sc17SBoth,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17SBoth, &ex17SBoth));
                        const size_t px107_57 = size_t{57u} * kS8W + 107u;
                        CHECK(ex17SFar.SurfaceValid[px107_57] != 0u && ex17SBoth.SurfaceValid[px107_57] != 0u);
                        const float v17SFar = static_cast<float>(rg17SFar[px107_57 * 2u]) / 255.0f;
                        const float v17SBoth = static_cast<float>(rg17SBoth[px107_57 * 2u]) / 255.0f;

                        // Sub-1.5-texel radius delta 5.0 m wall separation (far wall x = 28.5, z in [-5.5, -4] plus
                        // out-of-cone near wall x = 23.5, z in [-20, -5.5625] at pixel (107, 57)): rProj - rNear ~
                        // 0.02313 m < 1.5*texelSize (0.02344 m) must still reject rNear hits landing back inside an
                        // empty/behind-receiver rFar texel (0.25 -> 0.25, ISSUE-17).
                        const QuadSpec qFarW28_5{
                            .Pos = {{{28.5f, 0.0f, -4.0f}, {28.5f, 3.0f, -4.0f}, {28.5f, 3.0f, -5.5f}, {28.5f, 0.0f, -5.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes17M5Far, bytes17M5Both;
                        luciora_terrain_section_desc sG17M5F{}, sW28M5F{}, sG17M5B{}, sW28M5B{}, sW23M5B{};
                        CHECK(makeLitSection(bytes17M5Far, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17M5F));
                        CHECK(makeLitSection(bytes17M5Far, 2u, {28, 0, -6}, {&qFarW28_5, 1u}, 0u, 240u, sW28M5F));
                        CHECK(makeLitSection(bytes17M5Both, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17M5B));
                        CHECK(makeLitSection(bytes17M5Both, 2u, {28, 0, -6}, {&qFarW28_5, 1u}, 0u, 240u, sW28M5B));
                        CHECK(makeLitSection(bytes17M5Both, 3u, {23, 0, -20}, {&qNearW23_5, 1u}, 0u, 240u, sW23M5B));
                        auto pb17M5Far = makePageBuf(bytes17M5Far);
                        auto pb17M5Both = makePageBuf(bytes17M5Both);
                        CHECK(pb17M5Far.Gpu && pb17M5Both.Gpu);
                        const luciora_terrain_section_desc secs17M5Far[]{sG17M5F, sW28M5F};
                        const luciora_terrain_section_desc secs17M5Both[]{sG17M5B, sW28M5B, sW23M5B};
                        const auto sc17M5Far = makeS8SceneBytes(8732u, 3.0f, sun17G, &pb17M5Far, secs17M5Far, visGnd);
                        const auto sc17M5Both = makeS8SceneBytes(8733u, 3.0f, sun17G, &pb17M5Both, secs17M5Both, visGnd);
                        std::vector<uint8_t> rg17M5Far, rg17M5Both;
                        S8ResolveExtra ex17M5Far{}, ex17M5Both{};
                        CHECK(runShadowResolveCase(bytes17M5Far, &pb17M5Far, sc17M5Far,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17M5Far, &ex17M5Far));
                        CHECK(runShadowResolveCase(bytes17M5Both, &pb17M5Both, sc17M5Both,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17M5Both, &ex17M5Both));
                        CHECK(ex17M5Far.SurfaceValid[px107_57] != 0u && ex17M5Both.SurfaceValid[px107_57] != 0u);
                        const float v17M5Far = static_cast<float>(rg17M5Far[px107_57 * 2u]) / 255.0f;
                        const float v17M5Both = static_cast<float>(rg17M5Both[px107_57 * 2u]) / 255.0f;

                        // Extended horizontal ground x in [-16, 16] control for 5.0 m wall separation (ISSUE-17):
                        // rFar tap j = 11 hits positive-light-Z uphill receiver ground (dist1M ~ 7.919 m, !isBlocker1),
                        // and short-range max-depth contradiction must still reject rNear far-wall double-counting.
                        const QuadSpec qGnd17GR{
                            .Pos = {{{0.0f, 0.0f, -4.0f}, {16.0f, 0.0f, -4.0f}, {16.0f, 0.0f, -20.0f}, {0.0f, 0.0f, -20.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 255u,
                            .G = 255u,
                            .B = 255u,
                            .Alpha = 255u};
                        const uint32_t visGnd17Ext[]{1u, 2u};
                        std::vector<uint8_t> bytes17M5EFar, bytes17M5EBoth;
                        luciora_terrain_section_desc sG17M5EFL{}, sG17M5EFR{}, sW28M5EF{};
                        luciora_terrain_section_desc sG17M5EBL{}, sG17M5EBR{}, sW28M5EB{}, sW23M5EB{};
                        CHECK(makeLitSection(bytes17M5EFar, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17M5EFL));
                        CHECK(makeLitSection(bytes17M5EFar, 2u, {0, 0, -20}, {&qGnd17GR, 1u}, 0u, 240u, sG17M5EFR));
                        CHECK(makeLitSection(bytes17M5EFar, 3u, {28, 0, -6}, {&qFarW28_5, 1u}, 0u, 240u, sW28M5EF));
                        CHECK(makeLitSection(bytes17M5EBoth, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17M5EBL));
                        CHECK(makeLitSection(bytes17M5EBoth, 2u, {0, 0, -20}, {&qGnd17GR, 1u}, 0u, 240u, sG17M5EBR));
                        CHECK(makeLitSection(bytes17M5EBoth, 3u, {28, 0, -6}, {&qFarW28_5, 1u}, 0u, 240u, sW28M5EB));
                        CHECK(makeLitSection(bytes17M5EBoth, 4u, {23, 0, -20}, {&qNearW23_5, 1u}, 0u, 240u, sW23M5EB));
                        auto pb17M5EFar = makePageBuf(bytes17M5EFar);
                        auto pb17M5EBoth = makePageBuf(bytes17M5EBoth);
                        CHECK(pb17M5EFar.Gpu && pb17M5EBoth.Gpu);
                        const luciora_terrain_section_desc secs17M5EFar[]{sG17M5EFL, sG17M5EFR, sW28M5EF};
                        const luciora_terrain_section_desc secs17M5EBoth[]{sG17M5EBL, sG17M5EBR, sW28M5EB, sW23M5EB};
                        const auto sc17M5EFar = makeS8SceneBytes(8734u, 3.0f, sun17G, &pb17M5EFar, secs17M5EFar, visGnd17Ext);
                        const auto sc17M5EBoth = makeS8SceneBytes(8735u, 3.0f, sun17G, &pb17M5EBoth, secs17M5EBoth, visGnd17Ext);
                        std::vector<uint8_t> rg17M5EFar, rg17M5EBoth;
                        S8ResolveExtra ex17M5EFar{}, ex17M5EBoth{};
                        CHECK(runShadowResolveCase(bytes17M5EFar, &pb17M5EFar, sc17M5EFar,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17M5EFar, &ex17M5EFar));
                        CHECK(runShadowResolveCase(bytes17M5EBoth, &pb17M5EBoth, sc17M5EBoth,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17M5EBoth, &ex17M5EBoth));
                        CHECK(ex17M5EFar.SurfaceValid[px107_57] != 0u && ex17M5EBoth.SurfaceValid[px107_57] != 0u);
                        const float v17M5EFar = static_cast<float>(rg17M5EFar[px107_57 * 2u]) / 255.0f;
                        const float v17M5EBoth = static_cast<float>(rg17M5EBoth[px107_57 * 2u]) / 255.0f;

                        // Inward-reprojection short-distance shared-Z-boundary walls when hasNearLayer == false
                        // (far wall x = 9.5, z in [-7.5, -4] vs out-of-cone near wall x = 5.5 at pixel (94, 76) and
                        // x = 7.0 at pixel (106, 76), ISSUE-17): rFar tap hits the out-of-cone near wall and
                        // reprojects inward onto the far wall across the z = -7.5 gap; PackOct8 perpendicular
                        // tolerance + short-range max-depth contradiction must reject cross-wall merges (0.0625 -> 0.0625)
                        // while preserving penumbra monotonicity across the full edge strip.
                        const QuadSpec qFarW9_5{
                            .Pos = {{{9.5f, 0.0f, -4.0f}, {9.5f, 3.0f, -4.0f}, {9.5f, 3.0f, -7.5f}, {9.5f, 0.0f, -7.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qNearW5_5{
                            .Pos = {{{5.5f, 0.0f, -7.5f}, {5.5f, 3.0f, -7.5f}, {5.5f, 3.0f, -20.0f}, {5.5f, 0.0f, -20.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes17RFar, bytes17R4Both, bytes17R25Both;
                        luciora_terrain_section_desc sG17RF{}, sW95RF{};
                        luciora_terrain_section_desc sG17R4B{}, sW95R4B{}, sW55R4B{};
                        luciora_terrain_section_desc sG17R25B{}, sW95R25B{}, sW70R25B{};
                        CHECK(makeLitSection(bytes17RFar, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17RF));
                        CHECK(makeLitSection(bytes17RFar, 2u, {9, 0, -8}, {&qFarW9_5, 1u}, 0u, 240u, sW95RF));
                        CHECK(makeLitSection(bytes17R4Both, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17R4B));
                        CHECK(makeLitSection(bytes17R4Both, 2u, {9, 0, -8}, {&qFarW9_5, 1u}, 0u, 240u, sW95R4B));
                        CHECK(makeLitSection(bytes17R4Both, 3u, {5, 0, -20}, {&qNearW5_5, 1u}, 0u, 240u, sW55R4B));
                        CHECK(makeLitSection(bytes17R25Both, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17R25B));
                        CHECK(makeLitSection(bytes17R25Both, 2u, {9, 0, -8}, {&qFarW9_5, 1u}, 0u, 240u, sW95R25B));
                        CHECK(makeLitSection(bytes17R25Both, 3u, {7, 0, -20}, {&qNearW7_75, 1u}, 0u, 240u, sW70R25B));
                        auto pb17RFar = makePageBuf(bytes17RFar);
                        auto pb17R4Both = makePageBuf(bytes17R4Both);
                        auto pb17R25Both = makePageBuf(bytes17R25Both);
                        CHECK(pb17RFar.Gpu && pb17R4Both.Gpu && pb17R25Both.Gpu);
                        const luciora_terrain_section_desc secs17RFar[]{sG17RF, sW95RF};
                        const luciora_terrain_section_desc secs17R4Both[]{sG17R4B, sW95R4B, sW55R4B};
                        const luciora_terrain_section_desc secs17R25Both[]{sG17R25B, sW95R25B, sW70R25B};
                        const auto sc17RFar = makeS8SceneBytes(8736u, 3.0f, sun17G, &pb17RFar, secs17RFar, visGnd);
                        const auto sc17R4Both = makeS8SceneBytes(8737u, 3.0f, sun17G, &pb17R4Both, secs17R4Both, visGnd);
                        const auto sc17R25Both = makeS8SceneBytes(8738u, 3.0f, sun17G, &pb17R25Both, secs17R25Both, visGnd);
                        std::vector<uint8_t> rg17RFar, rg17R4Both, rg17R25Both;
                        S8ResolveExtra ex17RFar{}, ex17R4Both{}, ex17R25Both{};
                        CHECK(runShadowResolveCase(bytes17RFar, &pb17RFar, sc17RFar,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17RFar, &ex17RFar));
                        CHECK(runShadowResolveCase(bytes17R4Both, &pb17R4Both, sc17R4Both,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17R4Both, &ex17R4Both));
                        CHECK(runShadowResolveCase(bytes17R25Both, &pb17R25Both, sc17R25Both,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17R25Both, &ex17R25Both));
                        const size_t px94_76 = size_t{76u} * kS8W + 94u;
                        const size_t px106_76 = size_t{76u} * kS8W + 106u;
                        CHECK(ex17RFar.SurfaceValid[px94_76] != 0u && ex17R4Both.SurfaceValid[px94_76] != 0u);
                        CHECK(ex17RFar.SurfaceValid[px106_76] != 0u && ex17R25Both.SurfaceValid[px106_76] != 0u);
                        const float v17R4Far = static_cast<float>(rg17RFar[px94_76 * 2u]) / 255.0f;
                        const float v17R4Both = static_cast<float>(rg17R4Both[px94_76 * 2u]) / 255.0f;
                        const float v17R25Far = static_cast<float>(rg17RFar[px106_76 * 2u]) / 255.0f;
                        const float v17R25Both = static_cast<float>(rg17R25Both[px106_76 * 2u]) / 255.0f;
                        constexpr float kC0TexelM = 2.0f / float(shaders::kTitanVsmPageTexels);
                        constexpr float kSunHalfTan = 0.0046251555f;
                        auto evalReprojStripStats = [](const S8ResolveExtra& exF,
                                                       const std::vector<uint8_t>& rgF,
                                                       const S8ResolveExtra& exB4,
                                                       const std::vector<uint8_t>& rgB4,
                                                       const S8ResolveExtra& exB25,
                                                       const std::vector<uint8_t>& rgB25,
                                                       float sunX,
                                                       float& outMaxB4Bright,
                                                       float& outMaxB25Bright,
                                                       float& outMaxOut4Abs,
                                                       float& outMaxOut25Abs,
                                                       uint32_t& outStripCnt,
                                                       uint32_t& outOut4Cnt,
                                                       uint32_t& outOut25Cnt) {
                            outMaxB4Bright = 0.0f;
                            outMaxB25Bright = 0.0f;
                            outMaxOut4Abs = 0.0f;
                            outMaxOut25Abs = 0.0f;
                            outStripCnt = 0u;
                            outOut4Cnt = 0u;
                            outOut25Cnt = 0u;
                            for (uint32_t py = 72u; py <= 80u; ++py) {
                                const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                                const float hitD = -3.0f / ndcY;
                                const float hitZ = -hitD;
                                for (uint32_t px = 88u; px <= 120u; ++px) {
                                    const size_t pIdx = size_t{py} * kS8W + px;
                                    if (exF.SurfaceValid[pIdx] == 0u ||
                                        exB4.SurfaceValid[pIdx] == 0u ||
                                        exB25.SurfaceValid[pIdx] == 0u) {
                                        continue;
                                    }
                                    const float ndcX = ((float(px) + 0.5f) / float(kS8W)) * 2.0f - 1.0f;
                                    const float hitX = ndcX * hitD;
                                    const float vFar = static_cast<float>(rgF[pIdx * 2u]) / 255.0f;
                                    const float vB4 = static_cast<float>(rgB4[pIdx * 2u]) / 255.0f;
                                    const float vB25 = static_cast<float>(rgB25[pIdx * 2u]) / 255.0f;
                                    outMaxB4Bright = std::max(outMaxB4Bright, vB4 - vFar);
                                    outMaxB25Bright = std::max(outMaxB25Bright, vB25 - vFar);
                                    ++outStripCnt;
                                    const float dist4M = (5.5f - hitX) / sunX;
                                    const float dist25M = (7.0f - hitX) / sunX;
                                    const float acc4M = std::max(dist4M * kSunHalfTan, 0.65f * kC0TexelM) + 0.5f * kC0TexelM;
                                    const float acc25M = std::max(dist25M * kSunHalfTan, 0.65f * kC0TexelM) + 0.5f * kC0TexelM;
                                    if (hitZ - (-7.5f) > acc4M + 1e-4f) {
                                        outMaxOut4Abs = std::max(outMaxOut4Abs, std::abs(vB4 - vFar));
                                        ++outOut4Cnt;
                                    }
                                    if (hitZ - (-7.5f) > acc25M + 1e-4f) {
                                        outMaxOut25Abs = std::max(outMaxOut25Abs, std::abs(vB25 - vFar));
                                        ++outOut25Cnt;
                                    }
                                }
                            }
                        };
                        float max17R4Bright = 0.0f;
                        float max17R25Bright = 0.0f;
                        float max17R4OutAbs = 0.0f;
                        float max17R25OutAbs = 0.0f;
                        uint32_t cnt17RStrip = 0u;
                        uint32_t cnt17R4Out = 0u;
                        uint32_t cnt17R25Out = 0u;
                        evalReprojStripStats(ex17RFar, rg17RFar, ex17R4Both, rg17R4Both, ex17R25Both, rg17R25Both,
                                             sun17G[0], max17R4Bright, max17R25Bright, max17R4OutAbs, max17R25OutAbs,
                                             cnt17RStrip, cnt17R4Out, cnt17R25Out);

                        // Lower solar elevation normalize(400, 2, 0) (~0.286 deg) on the same 4.0 m and 2.5 m
                        // shared-Z-boundary walls at pixel (103, 76) (ISSUE-17): both walls lie within the
                        // PackOct8 perpendicular height band, so detachedForeground must reject cross-wall
                        // inward reprojection against the depth-concentrated confirmed solar-cone blocker
                        // (0.0625 -> 0.0625) and keep bidirectional visibility delta zero outside the cone.
                        const float invLen17Low = 1.0f / std::sqrt(400.0f * 400.0f + 2.0f * 2.0f);
                        const float sun17Low[3]{400.0f * invLen17Low, 2.0f * invLen17Low, 0.0f};
                        const auto sc17RLFar = makeS8SceneBytes(8739u, 3.0f, sun17Low, &pb17RFar, secs17RFar, visGnd);
                        const auto sc17RL4Both = makeS8SceneBytes(8740u, 3.0f, sun17Low, &pb17R4Both, secs17R4Both, visGnd);
                        const auto sc17RL25Both = makeS8SceneBytes(8741u, 3.0f, sun17Low, &pb17R25Both, secs17R25Both, visGnd);
                        std::vector<uint8_t> rg17RLFar, rg17RL4Both, rg17RL25Both;
                        S8ResolveExtra ex17RLFar{}, ex17RL4Both{}, ex17RL25Both{};
                        CHECK(runShadowResolveCase(bytes17RFar, &pb17RFar, sc17RLFar,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17RLFar, &ex17RLFar));
                        CHECK(runShadowResolveCase(bytes17R4Both, &pb17R4Both, sc17RL4Both,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17RL4Both, &ex17RL4Both));
                        CHECK(runShadowResolveCase(bytes17R25Both, &pb17R25Both, sc17RL25Both,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17RL25Both, &ex17RL25Both));
                        const size_t px103_76 = size_t{76u} * kS8W + 103u;
                        CHECK(ex17RLFar.SurfaceValid[px103_76] != 0u &&
                              ex17RL4Both.SurfaceValid[px103_76] != 0u &&
                              ex17RL25Both.SurfaceValid[px103_76] != 0u);
                        const float v17RLFar = static_cast<float>(rg17RLFar[px103_76 * 2u]) / 255.0f;
                        const float v17RL4Both = static_cast<float>(rg17RL4Both[px103_76 * 2u]) / 255.0f;
                        const float v17RL25Both = static_cast<float>(rg17RL25Both[px103_76 * 2u]) / 255.0f;
                        float max17RL4Bright = 0.0f;
                        float max17RL25Bright = 0.0f;
                        float max17RL4OutAbs = 0.0f;
                        float max17RL25OutAbs = 0.0f;
                        uint32_t cnt17RLStrip = 0u;
                        uint32_t cnt17RL4Out = 0u;
                        uint32_t cnt17RL25Out = 0u;
                        evalReprojStripStats(ex17RLFar, rg17RLFar, ex17RL4Both, rg17RL4Both, ex17RL25Both, rg17RL25Both,
                                             sun17Low[0], max17RL4Bright, max17RL25Bright, max17RL4OutAbs, max17RL25OutAbs,
                                             cnt17RLStrip, cnt17RL4Out, cnt17RL25Out);

                        // Tilted far-wall variants x = 9.5 + 2*(z + 7.5) and x = 9.5 - 2*(z + 7.5) (z in [-7.5, -4])
                        // under sun17Low at pixel (103, 76) (ISSUE-17): global confirmed blocker spread (~0.188 m)
                        // exceeds the local 2-texel step bound (~0.112 m), so detachedForeground must compare global
                        // blocker spread against maxSearchJumpZM rather than local maxJumpRefZM (0.0625 -> 0.0625)
                        // and keep bidirectional visibility delta zero across all cone-exterior strip pixels.
                        const QuadSpec qFarWTiltPos{
                            .Pos = {{{16.5f, 0.0f, -4.0f}, {16.5f, 3.0f, -4.0f}, {9.5f, 3.0f, -7.5f}, {9.5f, 0.0f, -7.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qFarWTiltNeg{
                            .Pos = {{{2.5f, 0.0f, -4.0f}, {2.5f, 3.0f, -4.0f}, {9.5f, 3.0f, -7.5f}, {9.5f, 0.0f, -7.5f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes17RTPFar, bytes17RTP4Both, bytes17RTP25Both;
                        luciora_terrain_section_desc sG17RTPF{}, sWTPRTPF{};
                        luciora_terrain_section_desc sG17RTP4B{}, sWTPRTP4B{}, sW55RTP4B{};
                        luciora_terrain_section_desc sG17RTP25B{}, sWTPRTP25B{}, sW70RTP25B{};
                        CHECK(makeLitSection(bytes17RTPFar, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17RTPF));
                        CHECK(makeLitSection(bytes17RTPFar, 2u, {9, 0, -8}, {&qFarWTiltPos, 1u}, 0u, 240u, sWTPRTPF));
                        CHECK(makeLitSection(bytes17RTP4Both, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17RTP4B));
                        CHECK(makeLitSection(bytes17RTP4Both, 2u, {9, 0, -8}, {&qFarWTiltPos, 1u}, 0u, 240u, sWTPRTP4B));
                        CHECK(makeLitSection(bytes17RTP4Both, 3u, {5, 0, -20}, {&qNearW5_5, 1u}, 0u, 240u, sW55RTP4B));
                        CHECK(makeLitSection(bytes17RTP25Both, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17RTP25B));
                        CHECK(makeLitSection(bytes17RTP25Both, 2u, {9, 0, -8}, {&qFarWTiltPos, 1u}, 0u, 240u, sWTPRTP25B));
                        CHECK(makeLitSection(bytes17RTP25Both, 3u, {7, 0, -20}, {&qNearW7_75, 1u}, 0u, 240u, sW70RTP25B));
                        auto pb17RTPFar = makePageBuf(bytes17RTPFar);
                        auto pb17RTP4Both = makePageBuf(bytes17RTP4Both);
                        auto pb17RTP25Both = makePageBuf(bytes17RTP25Both);
                        CHECK(pb17RTPFar.Gpu && pb17RTP4Both.Gpu && pb17RTP25Both.Gpu);
                        const luciora_terrain_section_desc secs17RTPFar[]{sG17RTPF, sWTPRTPF};
                        const luciora_terrain_section_desc secs17RTP4Both[]{sG17RTP4B, sWTPRTP4B, sW55RTP4B};
                        const luciora_terrain_section_desc secs17RTP25Both[]{sG17RTP25B, sWTPRTP25B, sW70RTP25B};
                        const auto sc17RTPFar = makeS8SceneBytes(8742u, 3.0f, sun17Low, &pb17RTPFar, secs17RTPFar, visGnd);
                        const auto sc17RTP4Both = makeS8SceneBytes(8743u, 3.0f, sun17Low, &pb17RTP4Both, secs17RTP4Both, visGnd);
                        const auto sc17RTP25Both = makeS8SceneBytes(8744u, 3.0f, sun17Low, &pb17RTP25Both, secs17RTP25Both, visGnd);
                        std::vector<uint8_t> rg17RTPFar, rg17RTP4Both, rg17RTP25Both;
                        S8ResolveExtra ex17RTPFar{}, ex17RTP4Both{}, ex17RTP25Both{};
                        CHECK(runShadowResolveCase(bytes17RTPFar, &pb17RTPFar, sc17RTPFar,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17RTPFar, &ex17RTPFar));
                        CHECK(runShadowResolveCase(bytes17RTP4Both, &pb17RTP4Both, sc17RTP4Both,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17RTP4Both, &ex17RTP4Both));
                        CHECK(runShadowResolveCase(bytes17RTP25Both, &pb17RTP25Both, sc17RTP25Both,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17RTP25Both, &ex17RTP25Both));
                        CHECK(ex17RTPFar.SurfaceValid[px103_76] != 0u &&
                              ex17RTP4Both.SurfaceValid[px103_76] != 0u &&
                              ex17RTP25Both.SurfaceValid[px103_76] != 0u);
                        const float v17RTPFar = static_cast<float>(rg17RTPFar[px103_76 * 2u]) / 255.0f;
                        const float v17RTP4Both = static_cast<float>(rg17RTP4Both[px103_76 * 2u]) / 255.0f;
                        const float v17RTP25Both = static_cast<float>(rg17RTP25Both[px103_76 * 2u]) / 255.0f;
                        float max17RTP4Bright = 0.0f;
                        float max17RTP25Bright = 0.0f;
                        float max17RTP4OutAbs = 0.0f;
                        float max17RTP25OutAbs = 0.0f;
                        uint32_t cnt17RTPStrip = 0u;
                        uint32_t cnt17RTP4Out = 0u;
                        uint32_t cnt17RTP25Out = 0u;
                        evalReprojStripStats(ex17RTPFar, rg17RTPFar, ex17RTP4Both, rg17RTP4Both, ex17RTP25Both, rg17RTP25Both,
                                             sun17Low[0], max17RTP4Bright, max17RTP25Bright, max17RTP4OutAbs, max17RTP25OutAbs,
                                             cnt17RTPStrip, cnt17RTP4Out, cnt17RTP25Out);

                        std::vector<uint8_t> bytes17RTNFar, bytes17RTN4Both, bytes17RTN25Both;
                        luciora_terrain_section_desc sG17RTNF{}, sWTNRTNF{};
                        luciora_terrain_section_desc sG17RTN4B{}, sWTNRTN4B{}, sW55RTN4B{};
                        luciora_terrain_section_desc sG17RTN25B{}, sWTNRTN25B{}, sW70RTN25B{};
                        CHECK(makeLitSection(bytes17RTNFar, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17RTNF));
                        CHECK(makeLitSection(bytes17RTNFar, 2u, {2, 0, -8}, {&qFarWTiltNeg, 1u}, 0u, 240u, sWTNRTNF));
                        CHECK(makeLitSection(bytes17RTN4Both, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17RTN4B));
                        CHECK(makeLitSection(bytes17RTN4Both, 2u, {2, 0, -8}, {&qFarWTiltNeg, 1u}, 0u, 240u, sWTNRTN4B));
                        CHECK(makeLitSection(bytes17RTN4Both, 3u, {5, 0, -20}, {&qNearW5_5, 1u}, 0u, 240u, sW55RTN4B));
                        CHECK(makeLitSection(bytes17RTN25Both, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17RTN25B));
                        CHECK(makeLitSection(bytes17RTN25Both, 2u, {2, 0, -8}, {&qFarWTiltNeg, 1u}, 0u, 240u, sWTNRTN25B));
                        CHECK(makeLitSection(bytes17RTN25Both, 3u, {7, 0, -20}, {&qNearW7_75, 1u}, 0u, 240u, sW70RTN25B));
                        auto pb17RTNFar = makePageBuf(bytes17RTNFar);
                        auto pb17RTN4Both = makePageBuf(bytes17RTN4Both);
                        auto pb17RTN25Both = makePageBuf(bytes17RTN25Both);
                        CHECK(pb17RTNFar.Gpu && pb17RTN4Both.Gpu && pb17RTN25Both.Gpu);
                        const luciora_terrain_section_desc secs17RTNFar[]{sG17RTNF, sWTNRTNF};
                        const luciora_terrain_section_desc secs17RTN4Both[]{sG17RTN4B, sWTNRTN4B, sW55RTN4B};
                        const luciora_terrain_section_desc secs17RTN25Both[]{sG17RTN25B, sWTNRTN25B, sW70RTN25B};
                        const auto sc17RTNFar = makeS8SceneBytes(8745u, 3.0f, sun17Low, &pb17RTNFar, secs17RTNFar, visGnd);
                        const auto sc17RTN4Both = makeS8SceneBytes(8746u, 3.0f, sun17Low, &pb17RTN4Both, secs17RTN4Both, visGnd);
                        const auto sc17RTN25Both = makeS8SceneBytes(8747u, 3.0f, sun17Low, &pb17RTN25Both, secs17RTN25Both, visGnd);
                        std::vector<uint8_t> rg17RTNFar, rg17RTN4Both, rg17RTN25Both;
                        S8ResolveExtra ex17RTNFar{}, ex17RTN4Both{}, ex17RTN25Both{};
                        CHECK(runShadowResolveCase(bytes17RTNFar, &pb17RTNFar, sc17RTNFar,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17RTNFar, &ex17RTNFar));
                        CHECK(runShadowResolveCase(bytes17RTN4Both, &pb17RTN4Both, sc17RTN4Both,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17RTN4Both, &ex17RTN4Both));
                        CHECK(runShadowResolveCase(bytes17RTN25Both, &pb17RTN25Both, sc17RTN25Both,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17RTN25Both, &ex17RTN25Both));
                        CHECK(ex17RTNFar.SurfaceValid[px103_76] != 0u &&
                              ex17RTN4Both.SurfaceValid[px103_76] != 0u &&
                              ex17RTN25Both.SurfaceValid[px103_76] != 0u);
                        const float v17RTNFar = static_cast<float>(rg17RTNFar[px103_76 * 2u]) / 255.0f;
                        const float v17RTN4Both = static_cast<float>(rg17RTN4Both[px103_76 * 2u]) / 255.0f;
                        const float v17RTN25Both = static_cast<float>(rg17RTN25Both[px103_76 * 2u]) / 255.0f;
                        float max17RTN4Bright = 0.0f;
                        float max17RTN25Bright = 0.0f;
                        float max17RTN4OutAbs = 0.0f;
                        float max17RTN25OutAbs = 0.0f;
                        uint32_t cnt17RTNStrip = 0u;
                        uint32_t cnt17RTN4Out = 0u;
                        uint32_t cnt17RTN25Out = 0u;
                        evalReprojStripStats(ex17RTNFar, rg17RTNFar, ex17RTN4Both, rg17RTN4Both, ex17RTN25Both, rg17RTN25Both,
                                             sun17Low[0], max17RTN4Bright, max17RTN25Bright, max17RTN4OutAbs, max17RTN25OutAbs,
                                             cnt17RTNStrip, cnt17RTN4Out, cnt17RTN25Out);

                        // Single continuous 75 m tilted far walls x = 75 + 3.75*(z + 6.125) and x = 82.96875 - 3.75*(z + 6.125)
                        // (z in [-6.125, -4]) paired with out-of-cone near wall x = 70.5 (z in [-20, -6.125]) under sun17Low
                        // at pixel (55, 61) (ISSUE-17): confirmed cone depth spread (~2.70 m) triggers hasNearLayer = true
                        // (rFar - rNear > 0.75 * texelSize), so singleLayerDetached must decouple radial sampling spread from
                        // 1st-order single-surface blocker continuity (0.0625 -> 0.0625).
                        const QuadSpec qFarWTilt75Pos{
                            .Pos = {{{82.96875f, 0.0f, -4.0f}, {82.96875f, 3.0f, -4.0f}, {75.0f, 3.0f, -6.125f}, {75.0f, 0.0f, -6.125f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qFarWTilt75Neg{
                            .Pos = {{{75.0f, 0.0f, -4.0f}, {75.0f, 3.0f, -4.0f}, {82.96875f, 3.0f, -6.125f}, {82.96875f, 0.0f, -6.125f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        const QuadSpec qNearW70_5{
                            .Pos = {{{70.5f, 0.0f, -6.125f}, {70.5f, 3.0f, -6.125f}, {70.5f, 3.0f, -20.0f}, {70.5f, 0.0f, -20.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        std::vector<uint8_t> bytes17T75PFar, bytes17T75PBoth, bytes17T75NFar, bytes17T75NBoth;
                        luciora_terrain_section_desc sG17T75PF{}, sW17T75PF{};
                        luciora_terrain_section_desc sG17T75PB{}, sW17T75PB{}, sN17T75PB{};
                        luciora_terrain_section_desc sG17T75NF{}, sW17T75NF{};
                        luciora_terrain_section_desc sG17T75NB{}, sW17T75NB{}, sN17T75NB{};
                        CHECK(makeLitSection(bytes17T75PFar, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17T75PF));
                        CHECK(makeLitSection(bytes17T75PFar, 2u, {75, 0, -7}, {&qFarWTilt75Pos, 1u}, 0u, 240u, sW17T75PF));
                        CHECK(makeLitSection(bytes17T75PBoth, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17T75PB));
                        CHECK(makeLitSection(bytes17T75PBoth, 2u, {75, 0, -7}, {&qFarWTilt75Pos, 1u}, 0u, 240u, sW17T75PB));
                        CHECK(makeLitSection(bytes17T75PBoth, 3u, {70, 0, -20}, {&qNearW70_5, 1u}, 0u, 240u, sN17T75PB));
                        CHECK(makeLitSection(bytes17T75NFar, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17T75NF));
                        CHECK(makeLitSection(bytes17T75NFar, 2u, {75, 0, -7}, {&qFarWTilt75Neg, 1u}, 0u, 240u, sW17T75NF));
                        CHECK(makeLitSection(bytes17T75NBoth, 1u, {-16, 0, -20}, {&qGnd17G, 1u}, 0u, 240u, sG17T75NB));
                        CHECK(makeLitSection(bytes17T75NBoth, 2u, {75, 0, -7}, {&qFarWTilt75Neg, 1u}, 0u, 240u, sW17T75NB));
                        CHECK(makeLitSection(bytes17T75NBoth, 3u, {70, 0, -20}, {&qNearW70_5, 1u}, 0u, 240u, sN17T75NB));
                        auto pb17T75PFar = makePageBuf(bytes17T75PFar);
                        auto pb17T75PBoth = makePageBuf(bytes17T75PBoth);
                        auto pb17T75NFar = makePageBuf(bytes17T75NFar);
                        auto pb17T75NBoth = makePageBuf(bytes17T75NBoth);
                        CHECK(pb17T75PFar.Gpu && pb17T75PBoth.Gpu && pb17T75NFar.Gpu && pb17T75NBoth.Gpu);
                        const luciora_terrain_section_desc secs17T75PFar[]{sG17T75PF, sW17T75PF};
                        const luciora_terrain_section_desc secs17T75PBoth[]{sG17T75PB, sW17T75PB, sN17T75PB};
                        const luciora_terrain_section_desc secs17T75NFar[]{sG17T75NF, sW17T75NF};
                        const luciora_terrain_section_desc secs17T75NBoth[]{sG17T75NB, sW17T75NB, sN17T75NB};
                        const auto sc17T75PFar = makeS8SceneBytes(8748u, 3.0f, sun17Low, &pb17T75PFar, secs17T75PFar, visGnd);
                        const auto sc17T75PBoth = makeS8SceneBytes(8749u, 3.0f, sun17Low, &pb17T75PBoth, secs17T75PBoth, visGnd);
                        const auto sc17T75NFar = makeS8SceneBytes(8750u, 3.0f, sun17Low, &pb17T75NFar, secs17T75NFar, visGnd);
                        const auto sc17T75NBoth = makeS8SceneBytes(8751u, 3.0f, sun17Low, &pb17T75NBoth, secs17T75NBoth, visGnd);
                        std::vector<uint8_t> rg17T75PFar, rg17T75PBoth, rg17T75NFar, rg17T75NBoth;
                        S8ResolveExtra ex17T75PFar{}, ex17T75PBoth{}, ex17T75NFar{}, ex17T75NBoth{};
                        CHECK(runShadowResolveCase(bytes17T75PFar, &pb17T75PFar, sc17T75PFar,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17T75PFar, &ex17T75PFar));
                        CHECK(runShadowResolveCase(bytes17T75PBoth, &pb17T75PBoth, sc17T75PBoth,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17T75PBoth, &ex17T75PBoth));
                        CHECK(runShadowResolveCase(bytes17T75NFar, &pb17T75NFar, sc17T75NFar,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17T75NFar, &ex17T75NFar));
                        CHECK(runShadowResolveCase(bytes17T75NBoth, &pb17T75NBoth, sc17T75NBoth,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rg17T75NBoth, &ex17T75NBoth));
                        const size_t px55_61 = size_t{61u} * kS8W + 55u;
                        CHECK(ex17T75PFar.SurfaceValid[px55_61] != 0u &&
                              ex17T75PBoth.SurfaceValid[px55_61] != 0u &&
                              ex17T75NFar.SurfaceValid[px55_61] != 0u &&
                              ex17T75NBoth.SurfaceValid[px55_61] != 0u);
                        const float v17T75PFar = static_cast<float>(rg17T75PFar[px55_61 * 2u]) / 255.0f;
                        const float v17T75PBoth = static_cast<float>(rg17T75PBoth[px55_61 * 2u]) / 255.0f;
                        const float v17T75NFar = static_cast<float>(rg17T75NFar[px55_61 * 2u]) / 255.0f;
                        const float v17T75NBoth = static_cast<float>(rg17T75NBoth[px55_61 * 2u]) / 255.0f;
                        float max17T75PBright = 0.0f;
                        float max17T75NBright = 0.0f;
                        float max17T75POutAbs = 0.0f;
                        float max17T75NOutAbs = 0.0f;
                        uint32_t cnt17T75Strip = 0u;
                        uint32_t cnt17T75POut = 0u;
                        uint32_t cnt17T75NOut = 0u;
                        for (uint32_t py = 58u; py <= 65u; ++py) {
                            const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                            const float hitD = -3.0f / ndcY;
                            const float hitZ = -hitD;
                            for (uint32_t px = 48u; px <= 67u; ++px) {
                                const size_t pIdx = size_t{py} * kS8W + px;
                                if (ex17T75PFar.SurfaceValid[pIdx] == 0u ||
                                    ex17T75PBoth.SurfaceValid[pIdx] == 0u ||
                                    ex17T75NFar.SurfaceValid[pIdx] == 0u ||
                                    ex17T75NBoth.SurfaceValid[pIdx] == 0u) {
                                    continue;
                                }
                                const float ndcX = ((float(px) + 0.5f) / float(kS8W)) * 2.0f - 1.0f;
                                const float hitX = ndcX * hitD;
                                const float vPF = static_cast<float>(rg17T75PFar[pIdx * 2u]) / 255.0f;
                                const float vPB = static_cast<float>(rg17T75PBoth[pIdx * 2u]) / 255.0f;
                                const float vNF = static_cast<float>(rg17T75NFar[pIdx * 2u]) / 255.0f;
                                const float vNB = static_cast<float>(rg17T75NBoth[pIdx * 2u]) / 255.0f;
                                max17T75PBright = std::max(max17T75PBright, vPB - vPF);
                                max17T75NBright = std::max(max17T75NBright, vNB - vNF);
                                ++cnt17T75Strip;
                                const float dist70M = (70.5f - hitX) / sun17Low[0];
                                const float acc70M = std::max(dist70M * kSunHalfTan, 0.65f * kC0TexelM) + 0.5f * kC0TexelM;
                                if (hitZ - (-6.125f) > acc70M + 1e-4f) {
                                    max17T75NOutAbs = std::max(max17T75NOutAbs, std::abs(vNB - vNF));
                                    ++cnt17T75NOut;
                                    if (py <= 60u || px >= 55u) {
                                        max17T75POutAbs = std::max(max17T75POutAbs, std::abs(vPB - vPF));
                                        ++cnt17T75POut;
                                    }
                                }
                            }
                        }

                        std::printf("world_depth_test: %s Suite8.7a-walls92m px(116,67)=(%.4f->%.4f) walls93m px(110,76)=(%.4f->%.4f) walls7m5 px(107,57)=(%.4f->%.4f) walls5m px(107,57)=(%.4f->%.4f) walls5mExt px(107,57)=(%.4f->%.4f) walls4mReproj px(94,76)=(%.4f->%.4f) walls2m5Reproj px(106,76)=(%.4f->%.4f) lowSun4m/2m5 px(103,76)=(%.4f->%.4f,%.4f) tiltPos px(103,76)=(%.4f->%.4f,%.4f) tiltNeg px(103,76)=(%.4f->%.4f,%.4f) tilt75Pos/Neg px(55,61)=(%.4f->%.4f / %.4f->%.4f) maxBright=(%.5f,%.5f/%.5f,%.5f/%.5f,%.5f/%.5f,%.5f %u px; 75m:%.5f,%.5f %u px) outAbs=(%.5f,%.5f %u/%u; %.5f,%.5f %u/%u; +2:%.5f,%.5f; -2:%.5f,%.5f; 75m:%.5f %u, %.5f %u)\n",
                                    backendName, v17GFar, v17GBoth, v17NFar, v17NBoth, v17SFar, v17SBoth, v17M5Far, v17M5Both,
                                    v17M5EFar, v17M5EBoth, v17R4Far, v17R4Both, v17R25Far, v17R25Both,
                                    v17RLFar, v17RL4Both, v17RL25Both,
                                    v17RTPFar, v17RTP4Both, v17RTP25Both,
                                    v17RTNFar, v17RTN4Both, v17RTN25Both,
                                    v17T75PFar, v17T75PBoth, v17T75NFar, v17T75NBoth,
                                    max17R4Bright, max17R25Bright, max17RL4Bright, max17RL25Bright,
                                    max17RTP4Bright, max17RTP25Bright, max17RTN4Bright, max17RTN25Bright, cnt17RStrip,
                                    max17T75PBright, max17T75NBright, cnt17T75Strip,
                                    max17R4OutAbs, max17R25OutAbs, cnt17R4Out, cnt17R25Out,
                                    max17RL4OutAbs, max17RL25OutAbs, cnt17RL4Out, cnt17RL25Out,
                                    max17RTP4OutAbs, max17RTP25OutAbs,
                                    max17RTN4OutAbs, max17RTN25OutAbs,
                                    max17T75POutAbs, cnt17T75POut, max17T75NOutAbs, cnt17T75NOut);
                        CHECK(v17GFar > 0.40f && v17GFar < 0.60f);
                        CHECK(std::abs(v17GBoth - v17GFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v17NFar > 0.40f && v17NFar < 0.60f);
                        CHECK(std::abs(v17NBoth - v17NFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v17SFar > 0.24f && v17SFar < 0.39f);
                        CHECK(std::abs(v17SBoth - v17SFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v17M5Far > 0.18f && v17M5Far < 0.32f);
                        CHECK(std::abs(v17M5Both - v17M5Far) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v17M5EFar > 0.18f && v17M5EFar < 0.32f);
                        CHECK(std::abs(v17M5EBoth - v17M5EFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v17R4Far > 0.03f && v17R4Far < 0.12f);
                        CHECK(std::abs(v17R4Both - v17R4Far) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v17R25Far > 0.03f && v17R25Far < 0.12f);
                        CHECK(std::abs(v17R25Both - v17R25Far) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v17RLFar > 0.03f && v17RLFar < 0.12f);
                        CHECK(std::abs(v17RL4Both - v17RLFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(std::abs(v17RL25Both - v17RLFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v17RTPFar > 0.03f && v17RTPFar < 0.12f);
                        CHECK(std::abs(v17RTP4Both - v17RTPFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(std::abs(v17RTP25Both - v17RTPFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v17RTNFar > 0.03f && v17RTNFar < 0.12f);
                        CHECK(std::abs(v17RTN4Both - v17RTNFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(std::abs(v17RTN25Both - v17RTNFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v17T75PFar > 0.03f && v17T75PFar < 0.12f);
                        CHECK(std::abs(v17T75PBoth - v17T75PFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(v17T75NFar > 0.03f && v17T75NFar < 0.12f);
                        CHECK(std::abs(v17T75NBoth - v17T75NFar) <= (1.0f / 255.0f + 1e-4f));
                        CHECK(cnt17RStrip >= 250u && cnt17RLStrip == cnt17RStrip &&
                              cnt17RTPStrip == cnt17RStrip && cnt17RTNStrip == cnt17RStrip &&
                              cnt17T75Strip >= 150u &&
                              max17R4Bright <= (1.0f / 255.0f + 1e-4f) &&
                              max17R25Bright <= (1.0f / 255.0f + 1e-4f) &&
                              max17RL4Bright <= (1.0f / 255.0f + 1e-4f) &&
                              max17RL25Bright <= (1.0f / 255.0f + 1e-4f) &&
                              max17RTP4Bright <= (1.0f / 255.0f + 1e-4f) &&
                              max17RTP25Bright <= (1.0f / 255.0f + 1e-4f) &&
                              max17RTN4Bright <= (1.0f / 255.0f + 1e-4f) &&
                              max17RTN25Bright <= (1.0f / 255.0f + 1e-4f) &&
                              max17T75PBright <= (1.0f / 255.0f + 1e-4f) &&
                              max17T75NBright <= (1.0f / 255.0f + 1e-4f));
                        CHECK(cnt17R4Out >= 150u && cnt17R25Out >= 130u &&
                              cnt17RL4Out >= 150u && cnt17RL25Out >= 130u &&
                              cnt17RTP4Out == cnt17RL4Out && cnt17RTP25Out == cnt17RL25Out &&
                              cnt17RTN4Out == cnt17RL4Out && cnt17RTN25Out == cnt17RL25Out &&
                              cnt17T75POut >= 70u && cnt17T75NOut >= 75u &&
                              max17R4OutAbs <= (1.0f / 255.0f + 1e-4f) &&
                              max17R25OutAbs <= (1.0f / 255.0f + 1e-4f) &&
                              max17RL4OutAbs <= (1.0f / 255.0f + 1e-4f) &&
                              max17RL25OutAbs <= (1.0f / 255.0f + 1e-4f) &&
                              max17RTP4OutAbs <= (1.0f / 255.0f + 1e-4f) &&
                              max17RTP25OutAbs <= (1.0f / 255.0f + 1e-4f) &&
                              max17RTN4OutAbs <= (1.0f / 255.0f + 1e-4f) &&
                              max17RTN25OutAbs <= (1.0f / 255.0f + 1e-4f) &&
                              max17T75POutAbs <= (1.0f / 255.0f + 1e-4f) &&
                              max17T75NOutAbs <= (1.0f / 255.0f + 1e-4f));
                    }

                    // 8.7a-vii: Cascade 1 high-elevation 312 m wide roof outer penumbra (1.443 m physical solar cone
                    // > old 0.860 m C1 search cap, including pixel (131, 110) at 0.900 m from x = 1.50 m edge).
                    {
                        const float sunNoon[3]{0.0f, 1.0f, 0.0f};
                        std::vector<uint8_t> bytesC1;
                        luciora_terrain_section_desc secGndC1L{}, secGndC1R{}, secRoof312{};
                        const QuadSpec qGndC1L{
                            .Pos = {{{-16.0f, 0.0f, -16.0f}, {0.0f, 0.0f, -16.0f}, {0.0f, 0.0f, -28.0f}, {-16.0f, 0.0f, -28.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 255u,
                            .G = 255u,
                            .B = 255u,
                            .Alpha = 255u};
                        const QuadSpec qGndC1R{
                            .Pos = {{{0.0f, 0.0f, -16.0f}, {16.0f, 0.0f, -16.0f}, {16.0f, 0.0f, -28.0f}, {0.0f, 0.0f, -28.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 255u,
                            .G = 255u,
                            .B = 255u,
                            .Alpha = 255u};
                        const QuadSpec qRoof312{
                            .Pos = {{{1.5f, 312.0f, -16.0f}, {6.5f, 312.0f, -16.0f}, {6.5f, 312.0f, -28.0f}, {1.5f, 312.0f, -28.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        CHECK(makeLitSection(bytesC1, 1u, {-16, 0, -28}, {&qGndC1L, 1u}, 0u, 240u, secGndC1L));
                        CHECK(makeLitSection(bytesC1, 2u, {0, 0, -28}, {&qGndC1R, 1u}, 0u, 240u, secGndC1R));
                        CHECK(makeLitSection(bytesC1, 3u, {1, 312, -28}, {&qRoof312, 1u}, 0u, 240u, secRoof312));
                        auto pageBufC1 = makePageBuf(bytesC1);
                        CHECK(pageBufC1.Gpu);
                        const luciora_terrain_section_desc secsC1[]{secGndC1L, secGndC1R, secRoof312};
                        const uint32_t visGndC1[]{1u, 2u};
                        const auto sceneBytesC1 = makeS8SceneBytes(8706u, 3.0f, sunNoon, &pageBufC1, secsC1, visGndC1);
                        std::vector<uint8_t> rgC1;
                        S8ResolveExtra extraC1{};
                        CHECK(runShadowResolveCase(bytesC1, &pageBufC1, sceneBytesC1,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgC1, &extraC1));

                        const size_t px131_110 = size_t{110u} * kS8W + 131u;
                        CHECK(extraC1.SurfaceValid[px131_110] != 0u);
                        const float vis131_110 = static_cast<float>(rgC1[px131_110 * 2u]) / 255.0f;

                        float sumC1Pen = 0.0f;
                        float maxC1Pen = 0.0f;
                        uint32_t cntC1Pen = 0u;
                        for (uint32_t py = 106u; py <= 113u; ++py) {
                            const float ndcY = ((float(py) + 0.5f) / float(kS8H)) * 2.0f - 1.0f;
                            const float d = -3.0f / ndcY;
                            const uint32_t px = static_cast<uint32_t>(std::clamp(((0.60f / d) * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                            const size_t pIdx = size_t{py} * kS8W + px;
                            CHECK(extraC1.SurfaceValid[pIdx] != 0u);
                            const float v = static_cast<float>(rgC1[pIdx * 2u]) / 255.0f;
                            sumC1Pen += v;
                            maxC1Pen = std::max(maxC1Pen, v);
                            ++cntC1Pen;
                        }
                        const float avgC1Pen = sumC1Pen / float(std::max(cntC1Pen, 1u));
                        const uint32_t umbraPx = static_cast<uint32_t>(((3.50f / 21.9429f) * 0.5f + 0.5f) * float(kS8W));
                        const uint32_t litPx = static_cast<uint32_t>(((-1.50f / 21.9429f) * 0.5f + 0.5f) * float(kS8W));
                        const float c1Umbra = static_cast<float>(rgC1[(size_t{110u} * kS8W + umbraPx) * 2u]) / 255.0f;
                        const float c1Lit = static_cast<float>(rgC1[(size_t{110u} * kS8W + litPx) * 2u]) / 255.0f;
                        std::printf("world_depth_test: %s Suite8.7a-C1-312m px(131,110)=%.4f pen=(avg=%.3f max=%.3f) umbra=%.3f lit=%.3f\n",
                                    backendName, vis131_110, avgC1Pen, maxC1Pen, c1Umbra, c1Lit);
                        CHECK(vis131_110 > 0.65f && vis131_110 < 0.95f);
                        CHECK(cntC1Pen >= 6u && avgC1Pen > 0.65f && avgC1Pen < 0.93f && maxC1Pen < 0.96f);
                        CHECK(c1Umbra == 0.0f && c1Lit == 1.0f);
                    }
                }

                // 8.7b: Identical 1/8 m (0.125 m) horizontal snow-layer ledge casts crisp VSM umbras across
                // Cascade 0, Cascade 0/1 blend zone, and Cascade 1 (including pixel (127, 107)).
                {
                    const float s = 0.70710678f;
                    const float sunSide[3]{s, s, 0.0f};
                    std::vector<uint8_t> bytes;
                    luciora_terrain_section_desc secG0{}, secSnow0{}, secGB{}, secSnowB{}, secG1{}, secSnow1{};
                    const QuadSpec qG0{
                        .Pos = {{{-4.0f, 0.0f, -5.0f}, {4.0f, 0.0f, -5.0f}, {4.0f, 0.0f, -12.0f}, {-4.0f, 0.0f, -12.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qSnow0{
                        .Pos = {{{0.0f, 0.125f, -5.0f}, {2.0f, 0.125f, -5.0f}, {2.0f, 0.125f, -12.0f}, {0.0f, 0.125f, -12.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 240u,
                        .G = 240u,
                        .B = 240u,
                        .Alpha = 255u};
                    const QuadSpec qGB{
                        .Pos = {{{-6.0f, 0.0f, -12.0f}, {6.0f, 0.0f, -12.0f}, {6.0f, 0.0f, -20.0f}, {-6.0f, 0.0f, -20.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qSnowB{
                        .Pos = {{{0.0f, 0.125f, -12.0f}, {2.0f, 0.125f, -12.0f}, {2.0f, 0.125f, -20.0f}, {0.0f, 0.125f, -20.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 240u,
                        .G = 240u,
                        .B = 240u,
                        .Alpha = 255u};
                    const QuadSpec qG1{
                        .Pos = {{{-6.0f, 0.0f, -20.0f}, {6.0f, 0.0f, -20.0f}, {6.0f, 0.0f, -28.0f}, {-6.0f, 0.0f, -28.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qSnow1{
                        .Pos = {{{0.0f, 0.125f, -20.0f}, {2.0f, 0.125f, -20.0f}, {2.0f, 0.125f, -28.0f}, {0.0f, 0.125f, -28.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 240u,
                        .G = 240u,
                        .B = 240u,
                        .Alpha = 255u};
                    CHECK(makeLitSection(bytes, 1u, {-4, 0, -12}, {&qG0, 1u}, 0u, 240u, secG0));
                    CHECK(makeLitSection(bytes, 2u, {0, 0, -12}, {&qSnow0, 1u}, 0u, 240u, secSnow0));
                    CHECK(makeLitSection(bytes, 3u, {-6, 0, -20}, {&qGB, 1u}, 0u, 240u, secGB));
                    CHECK(makeLitSection(bytes, 4u, {0, 0, -20}, {&qSnowB, 1u}, 0u, 240u, secSnowB));
                    CHECK(makeLitSection(bytes, 5u, {-6, 0, -28}, {&qG1, 1u}, 0u, 240u, secG1));
                    CHECK(makeLitSection(bytes, 6u, {0, 0, -28}, {&qSnow1, 1u}, 0u, 240u, secSnow1));
                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    const luciora_terrain_section_desc secs[]{secG0, secSnow0, secGB, secSnowB, secG1, secSnow1};
                    const uint32_t visGnd[]{1u, 3u, 5u};
                    const auto sceneBytes = makeS8SceneBytes(871u, 4.0f, sunSide, &pageBuf, secs, visGnd);
                    std::vector<uint8_t> rg;
                    S8ResolveExtra extra{};
                    CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                               true, rg, &extra));
                    bool valid87b = true;
                    auto sampleAt = [&](float wx, float wz) -> float {
                        const float d = -wz;
                        const uint32_t px = static_cast<uint32_t>(std::clamp(((wx / d) * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                        const uint32_t py = static_cast<uint32_t>(std::clamp(((-4.0f / d) * 0.5f + 0.5f) * float(kS8H), 0.0f, float(kS8H - 1u)));
                        const size_t pIdx = size_t{py} * kS8W + px;
                        if (extra.SurfaceValid[pIdx] == 0u) valid87b = false;
                        return static_cast<float>(rg[pIdx * 2u]) / 255.0f;
                    };
                    const size_t px127_107 = size_t{107u} * kS8W + 127u;
                    CHECK(extra.SurfaceValid[px127_107] != 0u);
                    const float snowPx127_107 = static_cast<float>(rg[px127_107 * 2u]) / 255.0f;
                    const float snowC0 = sampleAt(-0.05f, -8.0f);
                    const float litC0 = sampleAt(-1.50f, -8.0f);
                    const float snowBlend = sampleAt(-0.06f, -15.2f);
                    const float litBlend = sampleAt(-2.50f, -15.2f);
                    const float snowC1 = sampleAt(-0.06f, -24.5f);
                    const float litC1 = sampleAt(-3.50f, -24.5f);
                    std::printf("world_depth_test: %s Suite8.7b 1/8m snow C0=%.3f blend=%.3f C1=%.3f px(127,107)=%.3f\n",
                                backendName, snowC0, snowBlend, snowC1, snowPx127_107);
                    CHECK(valid87b);
                    CHECK(snowC0 < 0.15f && litC0 == 1.0f);
                    CHECK(snowBlend < 0.25f && litBlend == 1.0f);
                    CHECK(snowC1 < 0.20f && snowPx127_107 < 0.25f && litC1 == 1.0f);

                    // 8.7b-ii: Overhanging 0.125 m thin slab (x in [-10, -8], y = 0.125 m) under 45 deg light
                    // must never misclassify receiver-ground PCF taps as occluded when centerTexCenter hits the slab
                    // (pixel (84, 106) at x ~ -8.093 m stays ~0.50 rather than collapsing to 0.00; sunlit strip x > -7.90 stays 1.0).
                    {
                        std::vector<uint8_t> bytesSlab;
                        luciora_terrain_section_desc sGW{}, sGE{}, sSlab{};
                        const QuadSpec qGW{
                            .Pos = {{{-12.0f, 0.0f, -20.0f}, {0.0f, 0.0f, -20.0f}, {0.0f, 0.0f, -28.0f}, {-12.0f, 0.0f, -28.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 255u,
                            .G = 255u,
                            .B = 255u,
                            .Alpha = 255u};
                        const QuadSpec qGE{
                            .Pos = {{{0.0f, 0.0f, -20.0f}, {6.0f, 0.0f, -20.0f}, {6.0f, 0.0f, -28.0f}, {0.0f, 0.0f, -28.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 255u,
                            .G = 255u,
                            .B = 255u,
                            .Alpha = 255u};
                        const QuadSpec qSlab{
                            .Pos = {{{-10.0f, 0.125f, -20.0f}, {-8.0f, 0.125f, -20.0f}, {-8.0f, 0.125f, -28.0f}, {-10.0f, 0.125f, -28.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                            .R = 240u,
                            .G = 240u,
                            .B = 240u,
                            .Alpha = 255u};
                        CHECK(makeLitSection(bytesSlab, 1u, {-12, 0, -28}, {&qGW, 1u}, 0u, 240u, sGW));
                        CHECK(makeLitSection(bytesSlab, 2u, {0, 0, -28}, {&qGE, 1u}, 0u, 240u, sGE));
                        CHECK(makeLitSection(bytesSlab, 3u, {-10, 0, -28}, {&qSlab, 1u}, 0u, 240u, sSlab));
                        auto pbSlab = makePageBuf(bytesSlab);
                        CHECK(pbSlab.Gpu);
                        const luciora_terrain_section_desc secsSlab[]{sGW, sGE, sSlab};
                        const uint32_t visSlabGnd[]{1u, 2u};
                        const auto scSlab = makeS8SceneBytes(8711u, 4.0f, sunSide, &pbSlab, secsSlab, visSlabGnd);
                        std::vector<uint8_t> rgSlab;
                        S8ResolveExtra exSlab{};
                        CHECK(runShadowResolveCase(bytesSlab, &pbSlab, scSlab,
                                                   {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                                   true, rgSlab, &exSlab));
                        const size_t px84_106 = size_t{106u} * kS8W + 84u;
                        CHECK(exSlab.SurfaceValid[px84_106] != 0u);
                        const float v84_106 = static_cast<float>(rgSlab[px84_106 * 2u]) / 255.0f;
                        float minSunlitRight = 1.0f;
                        for (uint32_t px = 86u; px <= 105u; ++px) {
                            const size_t pIdx = size_t{106u} * kS8W + px;
                            CHECK(exSlab.SurfaceValid[pIdx] != 0u);
                            minSunlitRight = std::min(minSunlitRight, float(rgSlab[pIdx * 2u]) / 255.0f);
                        }
                        const float slabInnerUmbra = static_cast<float>(rgSlab[(size_t{106u} * kS8W + 79u) * 2u]) / 255.0f;
                        std::printf("world_depth_test: %s Suite8.7b-thinSlab px(84,106)=%.4f sunlitRightMin=%.4f innerUmbra=%.4f\n",
                                    backendName, v84_106, minSunlitRight, slabInnerUmbra);
                        CHECK(v84_106 > 0.35f && v84_106 < 0.70f);
                        CHECK(minSunlitRight == 1.0f && slabInnerUmbra < 0.15f);
                    }
                }
            }

            // 8.8: Outermost VSM cascade smooth continuous fade across page snaps (ISSUE-4) and backlit foliage (ISSUE-5).
            {
                // 8.8a: Two-cascade VSM (outer radius = 48 m) fades umbra smoothly over [0.90, 1.00] of safeOuterXY
                // and stays continuous (< 2% change) when a 2 mm camera step snaps CascadeOriginSnap by a full 6 m page.
                {
                    const float sunZen[3]{0.0f, 0.9998477f, 0.0174524f};
                    std::vector<uint8_t> bytes;
                    luciora_terrain_section_desc sG0{}, sG1{}, sG2{}, sB0{}, sB1{};
                    const QuadSpec qG0{
                        .Pos = {{{-4.0f, 0.0f, -20.0f}, {4.0f, 0.0f, -20.0f}, {4.0f, 0.0f, -34.0f}, {-4.0f, 0.0f, -34.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qG1{
                        .Pos = {{{-4.0f, 0.0f, -34.0f}, {4.0f, 0.0f, -34.0f}, {4.0f, 0.0f, -48.0f}, {-4.0f, 0.0f, -48.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qG2{
                        .Pos = {{{-4.0f, 0.0f, -48.0f}, {4.0f, 0.0f, -48.0f}, {4.0f, 0.0f, -60.0f}, {-4.0f, 0.0f, -60.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qB0{
                        .Pos = {{{-3.0f, 26.0f, -30.0f}, {3.0f, 26.0f, -30.0f}, {3.0f, 26.0f, -45.0f}, {-3.0f, 26.0f, -45.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    const QuadSpec qB1{
                        .Pos = {{{-3.0f, 26.0f, -45.0f}, {3.0f, 26.0f, -45.0f}, {3.0f, 26.0f, -58.0f}, {-3.0f, 26.0f, -58.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    CHECK(makeLitSection(bytes, 1u, {-4, 0, -34}, {&qG0, 1u}, 0u, 240u, sG0));
                    CHECK(makeLitSection(bytes, 2u, {-4, 0, -48}, {&qG1, 1u}, 0u, 240u, sG1));
                    CHECK(makeLitSection(bytes, 3u, {-4, 0, -60}, {&qG2, 1u}, 0u, 240u, sG2));
                    CHECK(makeLitSection(bytes, 4u, {-3, 26, -45}, {&qB0, 1u}, 0u, 240u, sB0));
                    CHECK(makeLitSection(bytes, 5u, {-3, 26, -58}, {&qB1, 1u}, 0u, 240u, sB1));
                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    const luciora_terrain_section_desc secs[]{sG0, sG1, sG2, sB0, sB1};
                    const uint32_t visG[]{1u, 2u, 3u};

                    VisibleScene persistScene;
                    TitanVsm persistVsm;
                    const auto sceneBytes0 = makeS8SceneBytesAt(880u, {0.0, 24.0, 0.0}, sunZen, &pageBuf, secs, visG);
                    std::vector<uint8_t> rg;
                    S8ResolveExtra extra{};
                    extra.CascadeCount = 2u;
                    extra.PersistentScene = &persistScene;
                    extra.PersistentVsm = &persistVsm;
                    CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes0,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                               true, rg, &extra));
                    bool valid88a = true;
                    auto sampleZAtCamZ = [&](const std::vector<uint8_t>& rgBuf,
                                             const S8ResolveExtra& ex,
                                             float camZ,
                                             float wz) -> float {
                        const float d = camZ - wz;
                        const uint32_t px = kS8W / 2u;
                        const uint32_t py = static_cast<uint32_t>(std::clamp(((-24.0f / d) * 0.5f + 0.5f) * float(kS8H), 0.0f, float(kS8H - 1u)));
                        const size_t pIdx = size_t{py} * kS8W + px;
                        if (ex.SurfaceValid[pIdx] == 0u) valid88a = false;
                        return static_cast<float>(rgBuf[pIdx * 2u]) / 255.0f;
                    };
                    const auto& vp = extra.VsmParams;
                    const float safeOuterXY = vp.CascadeBounds[6] * (447.0f / 512.0f);
                    // Map wz < 0 (in front of camera at camZ = 0) to exact continuous camera-relative normDist.
                    auto zAtNormDist = [&](float normD) {
                        const float dirSign = (vp.LightUp[2] >= 0.0f) ? -1.0f : 1.0f;
                        const float targetCamLy = dirSign * normD * safeOuterXY;
                        const float camRelY = -24.0f;
                        return (targetCamLy - camRelY * vp.LightUp[1]) / vp.LightUp[2];
                    };
                    const float visInner = sampleZAtCamZ(rg, extra, 0.0f, zAtNormDist(0.82f));
                    const float visMidFade = sampleZAtCamZ(rg, extra, 0.0f, zAtNormDist(0.935f));
                    const float visNearEdge = sampleZAtCamZ(rg, extra, 0.0f, zAtNormDist(0.985f));
                    const float visOutside = sampleZAtCamZ(rg, extra, 0.0f, zAtNormDist(1.06f));

                    // Step camera 2 mm across the 6 m C1 page snap boundary (camZ = 6.000 -> 6.002, anchorZ = 0).
                    const auto scenePreSnap = makeS8SceneBytesAt(880u, {0.0, 24.0, 6.000}, sunZen, &pageBuf, {}, visG);
                    const auto scenePostSnap = makeS8SceneBytesAt(880u, {0.0, 24.0, 6.002}, sunZen, &pageBuf, {}, visG);
                    std::vector<uint8_t> rgPre, rgPost;
                    S8ResolveExtra exPre{}, exPost{};
                    exPre.CascadeCount = 2u;
                    exPre.PersistentScene = &persistScene;
                    exPre.PersistentVsm = &persistVsm;
                    exPost.CascadeCount = 2u;
                    exPost.PersistentScene = &persistScene;
                    exPost.PersistentVsm = &persistVsm;
                    CHECK(runShadowResolveCase(bytes, &pageBuf, scenePreSnap,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                               true, rgPre, &exPre));
                    CHECK(runShadowResolveCase(bytes, &pageBuf, scenePostSnap,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                               true, rgPost, &exPost));
                    CHECK(exPost.VsmParams.CascadeOriginSnap[5] == exPre.VsmParams.CascadeOriginSnap[5] + 1);

                    const float preUmbra = sampleZAtCamZ(rgPre, exPre, 6.000f, -31.0f);
                    const float postUmbra = sampleZAtCamZ(rgPost, exPost, 6.002f, -31.0f);
                    const float preMid = sampleZAtCamZ(rgPre, exPre, 6.000f, -34.0f);
                    const float postMid = sampleZAtCamZ(rgPost, exPost, 6.002f, -34.0f);
                    const float preFar = sampleZAtCamZ(rgPre, exPre, 6.000f, -41.9f);
                    const float postFar = sampleZAtCamZ(rgPost, exPost, 6.002f, -41.9f);
                    std::printf("world_depth_test: %s Suite8.8a outerFade inner=%.3f mid=%.3f nearEdge=%.3f outside=%.3f | snap(%d->%d) umbra=(%.3f,%.3f) mid=(%.3f,%.3f) far=(%.3f,%.3f)\n",
                                backendName, visInner, visMidFade, visNearEdge, visOutside,
                                exPre.VsmParams.CascadeOriginSnap[5], exPost.VsmParams.CascadeOriginSnap[5],
                                preUmbra, postUmbra, preMid, postMid, preFar, postFar);
                    CHECK(valid88a);
                    CHECK(visInner == 0.0f);
                    CHECK(visMidFade > 0.15f && visMidFade < 0.65f);
                    CHECK(visNearEdge > visMidFade + 0.20f && visNearEdge < 1.0f);
                    CHECK(visOutside == 1.0f);
                    CHECK(preUmbra == 0.0f && postUmbra == 0.0f);
                    CHECK(preMid > 0.25f && preMid < 0.70f && std::abs(postMid - preMid) < 0.03f);
                    CHECK(preFar == 1.0f && postFar == 1.0f);
                }

                // 8.8b: Backlit double-sided cross-plant foliage (rawNL < 0) avoids self-shadowing across C0 & C2
                // while retaining real external blocker shadows.
                {
                    const float invLen = 1.0f / std::sqrt(1.25f);
                    const float s = 0.70710678f;
                    const float sunBack[3]{s * invLen, 0.5f * invLen, -s * invLen};
                    std::vector<uint8_t> bytes;
                    luciora_terrain_section_desc sPlantC0{}, sPlantC2{}, sPlantOcc{}, sWall{};
                    const QuadSpec qPlantC0{
                        .Pos = {{{-2.8f, 0.0f, -8.8f}, {-1.2f, 0.0f, -7.2f}, {-1.2f, 2.2f, -7.2f}, {-2.8f, 2.2f, -8.8f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 120u,
                        .G = 200u,
                        .B = 90u,
                        .Alpha = 255u};
                    const QuadSpec qPlantC2{
                        .Pos = {{{-3.0f, -1.0f, -63.0f}, {3.0f, -1.0f, -57.0f}, {3.0f, 5.0f, -57.0f}, {-3.0f, 5.0f, -63.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 120u,
                        .G = 200u,
                        .B = 90u,
                        .Alpha = 255u};
                    const QuadSpec qPlantOcc{
                        .Pos = {{{1.7f, 0.0f, -8.8f}, {3.3f, 0.0f, -7.2f}, {3.3f, 2.2f, -7.2f}, {1.7f, 2.2f, -8.8f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 120u,
                        .G = 200u,
                        .B = 90u,
                        .Alpha = 255u};
                    const QuadSpec qWall{
                        .Pos = {{{3.5f, -1.0f, -12.5f}, {7.5f, -1.0f, -8.5f}, {7.5f, 5.5f, -8.5f}, {3.5f, 5.5f, -12.5f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    CHECK(makeLitSection(bytes, 1u, {-3, 0, -9}, {&qPlantC0, 1u}, 0u, 240u, sPlantC0));
                    CHECK(makeLitSection(bytes, 2u, {-3, -1, -63}, {&qPlantC2, 1u}, 0u, 240u, sPlantC2));
                    CHECK(makeLitSection(bytes, 3u, {1, 0, -9}, {&qPlantOcc, 1u}, 0u, 240u, sPlantOcc));
                    CHECK(makeLitSection(bytes, 4u, {3, -1, -13}, {&qWall, 1u}, 0u, 240u, sWall));
                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    const luciora_terrain_section_desc secs[]{sPlantC0, sPlantC2, sPlantOcc, sWall};
                    const uint32_t visPlants[]{1u, 2u, 3u};
                    const auto sceneBytes = makeS8SceneBytes(881u, 2.0f, sunBack, &pageBuf, secs, visPlants);
                    std::vector<uint8_t> rg;
                    S8ResolveExtra extra{};
                    extra.Archetype = LUCIORA_ARCHETYPE_FOLIAGE_CROSS;
                    extra.Subsurface = 0.65f;
                    extra.UpwardWeight = 0.85f;
                    CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                               true, rg, &extra));
                    bool valid88b = true;
                    auto sample3d = [&](float wx, float wy, float wz) -> float {
                        const float d = -wz;
                        const uint32_t px = static_cast<uint32_t>(std::clamp(((wx / d) * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                        const uint32_t py = static_cast<uint32_t>(std::clamp((((wy - 2.0f) / d) * 0.5f + 0.5f) * float(kS8H), 0.0f, float(kS8H - 1u)));
                        const size_t pIdx = size_t{py} * kS8W + px;
                        if (extra.SurfaceValid[pIdx] == 0u) valid88b = false;
                        return static_cast<float>(rg[pIdx * 2u]) / 255.0f;
                    };
                    const float visC0 = sample3d(-2.0f, 1.0f, -8.0f);
                    const float visC2 = sample3d(0.0f, 2.0f, -60.0f);
                    const float visOcc = sample3d(2.5f, 1.0f, -8.0f);
                    std::printf("world_depth_test: %s Suite8.8b backlit foliage C0=%.3f C2=%.3f occluded=%.3f\n",
                                backendName, visC0, visC2, visOcc);
                    CHECK(valid88b);
                    CHECK(visC0 > 0.95f);
                    CHECK(visC2 > 0.95f);
                    CHECK(visOcc < 0.15f);
                }
            }
        }

        // ---------------------------------------------------------------------
        // Suite 9: [CP-5] Dual-Cascade Toroidal 2D Height Clipmap & Distant
        // Mountain Horizon Shadows (512 m+)
        // ---------------------------------------------------------------------
        {
            constexpr uint32_t kS9W = 256u;
            constexpr uint32_t kS9H = 256u;
            const uint64_t rgPitchAlign = std::lcm(uint64_t(4u), std::max<uint64_t>(4u, h->Pipeline->Luisa().Caps().TextureDataPitchAlignment));
            const uint32_t rgRowBytes = kS9W * 2u;  // RG8_UNORM
            const uint32_t rgPitch = static_cast<uint32_t>((uint64_t{rgRowBytes} + rgPitchAlign - 1u) / rgPitchAlign * rgPitchAlign);
            const uint64_t rgReadbackBytes = uint64_t{rgPitch} * kS9H;

            auto& device = h->DeviceCtx->GetDevice();
            auto rbShadow = device
                                .CreateBuffer({.Size = rgReadbackBytes,
                                               .Memory = radray::gpu::MemoryType::HostReadBack,
                                               .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                .Release();
            CHECK(rbShadow);

            constexpr uint32_t kWhiteDim = 16u;
            std::vector<uint8_t> whitePixels(size_t{kWhiteDim} * kWhiteDim * 4u, 255u);
            luciora_gpu_texture whiteTex{};
            whiteTex.Owner = h->FakeOwner;
            whiteTex.Live = true;
            whiteTex.Desc = {
                .Dim = radray::gpu::TextureDimension::Dim2D,
                .Width = kWhiteDim,
                .Height = kWhiteDim,
                .ArrayLayers = 1u,
                .MipLevels = 1u,
                .Format = radray::gpu::TextureFormat::RGBA8_UNORM,
                .Usage = radray::gpu::TextureUse::Resource | radray::gpu::TextureUse::CopyDestination};
            whiteTex.Texture = radray::GpuTexture::Create(device, whiteTex.Desc).Release();
            CHECK(whiteTex.Texture);

            auto makeS9Section = [](std::vector<uint8_t>& heapBytes,
                                    uint32_t sectionId,
                                    std::array<int32_t, 3> origin,
                                    std::span<const QuadSpec> quads,
                                    luciora_terrain_section_desc& outSection,
                                    luciora_terrain_layer layerKind = LUCIORA_SOLID) -> bool {
                const uint32_t faceCount = static_cast<uint32_t>(quads.size());
                const uint64_t rawBytes = uint64_t{faceCount} * (kVanillaRawHeaderBytes + kVanillaRawBakedQuadBytes);
                std::vector<uint8_t> raw(rawBytes, 0u);
                const uint32_t lm16 = uint32_t{0u} | (uint32_t{240u} << 8u);
                const uint32_t lm32 = lm16 | (lm16 << 16u);
                for (uint32_t i = 0u; i < faceCount; ++i) {
                    const auto& q = quads[i];
                    const size_t hBase = size_t{i} * kVanillaRawHeaderBytes;
                    WriteU32(raw, hBase + 0u, 7u | (7u << 8u) | (7u << 16u));
                    WriteU32(raw, hBase + 4u, uint32_t(q.Alpha) | (uint32_t(q.R) << 8u) | (uint32_t(q.G) << 16u) | (uint32_t(q.B) << 24u));
                    WriteU32(raw, hBase + 8u, 0xFFFFFFFFu);
                    WriteU32(raw, hBase + 12u, lm32);
                    WriteU32(raw, hBase + 16u, lm32);
                    WriteU32(raw, hBase + 20u, i);
                    const size_t qBase = size_t{faceCount} * kVanillaRawHeaderBytes + size_t{i} * kVanillaRawBakedQuadBytes;
                    for (uint32_t c = 0u; c < 4u; ++c) {
                        const size_t vBase = qBase + size_t{c} * 32u;
                        WriteF32(raw, vBase + 0u, q.Pos[c][0] - float(origin[0]));
                        WriteF32(raw, vBase + 4u, q.Pos[c][1] - float(origin[1]));
                        WriteF32(raw, vBase + 8u, q.Pos[c][2] - float(origin[2]));
                        WriteF32(raw, vBase + 12u, q.Uv[c][0]);
                        WriteF32(raw, vBase + 16u, q.Uv[c][1]);
                        WriteU32(raw, vBase + 20u, 0xFFFFFFFFu);
                    }
                }
                while ((heapBytes.size() % 16u) != 0u) heapBytes.push_back(0u);
                const uint64_t byteOffset = heapBytes.size();
                uint64_t packedBytes = 0u;
                if (!MeasureTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, layerKind, raw.size(), faceCount, packedBytes)) {
                    return false;
                }
                std::vector<uint8_t> packed(packedBytes, 0u);
                luciora_gpu_pack_terrain_result res{};
                if (!PackTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, layerKind, LUCIORA_GPU_PACK_NONE,
                                      raw.data(), raw.size(), faceCount, packed.data(), packed.size(), res)) {
                    return false;
                }
                heapBytes.insert(heapBytes.end(), packed.begin(), packed.begin() + static_cast<ptrdiff_t>(res.packed_bytes));
                outSection = {};
                outSection.struct_size = sizeof(outSection);
                outSection.section_id = sectionId;
                outSection.origin[0] = origin[0];
                outSection.origin[1] = origin[1];
                outSection.origin[2] = origin[2];
                outSection.layer_count = 1u;
                auto& layer = outSection.layers[0];
                layer.struct_size = sizeof(layer);
                layer.heap_resource_id = 1u;
                layer.layer = layerKind;
                layer.format = static_cast<luciora_terrain_format>(res.format);
                layer.face_count = faceCount;
                layer.index_count = faceCount * 6u;
                layer.byte_offset = byteOffset;
                layer.byte_size = res.packed_bytes;
                layer.face_texel_offset = static_cast<uint32_t>(byteOffset / 16u);
                layer.baked_texel_offset = static_cast<uint32_t>((byteOffset + uint64_t{faceCount} * (kTitanHotQuadBytes + kTitanColdQuadBytes)) / 16u);
                for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) layer.buckets[b] = res.buckets[b];
                for (int a = 0; a < 3; ++a) {
                    outSection.min_xyz[a] = res.bounds[a];
                    outSection.max_xyz[a] = res.bounds[a + 3];
                }
                return true;
            };

            auto makeFlatQuad = [](float x0, float x1, float z0, float z1, float y, uint8_t shade = 255u) {
                return QuadSpec{
                    .Pos = {{{x0, y, z1}, {x1, y, z1}, {x1, y, z0}, {x0, y, z0}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = shade,
                    .G = shade,
                    .B = shade,
                    .Alpha = 255u};
            };

            auto makePageBuf = [&](const std::vector<uint8_t>& bytes) {
                luciora_gpu_buffer buf{};
                buf.Owner = h->FakeOwner;
                buf.Live = true;
                buf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
                buf.Size = std::max<uint64_t>(256u, (bytes.size() + 15u) & ~uint64_t{15u});
                buf.Gpu = radray::GpuBuffer::Create(
                              device,
                              {.Size = buf.Size,
                               .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                              .Release();
                return buf;
            };

            auto makeS9SceneBytes = [&](uint64_t epoch,
                                        std::array<int32_t, 3> camBlock,
                                        std::array<float, 3> camFrac,
                                        const float (&sunDir)[3],
                                        luciora_gpu_buffer* pageBufPtr,
                                        std::span<const luciora_terrain_section_desc> updates,
                                        std::span<const uint32_t> removed,
                                        std::span<const uint32_t> visible) {
                luciora_world_view_desc view = MakeBaseView();
                std::copy_n(camBlock.data(), 3u, view.camera_block);
                std::copy_n(camFrac.data(), 3u, view.camera_fraction);

                WorldFrameContext ctx{};
                ctx.Block = &whiteTex;
                ctx.Lightmap = &h->LightTex;
                ctx.MainDepth = &h->DepthTex;
                ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                ctx.AtlasSamplerFormat = 0u;
                ctx.AtlasSampling = {0u, 1u, 0.0f, 1u};

                std::vector<radray::byte> corePayload;
                AppendPod(corePayload, view);
                Pad8(corePayload);
                AppendPod(corePayload, ctx);

                struct ResEntry {
                    uint64_t Id;
                    luciora_gpu_buffer* Buf;
                };
                std::vector<radray::byte> resPayload;
                AppendPod(resPayload, ResEntry{1u, pageBufPtr});

                const uint32_t updatedBytes = static_cast<uint32_t>(updates.size() * sizeof(luciora_terrain_section_desc));
                const uint32_t visibleBytes = static_cast<uint32_t>(visible.size() * sizeof(uint32_t));
                const uint32_t removedBytes = static_cast<uint32_t>(removed.size() * sizeof(uint32_t));
                const uint32_t zero = 0u;
                std::vector<radray::byte> deltaPayload;
                AppendPod(deltaPayload, updatedBytes);
                AppendPod(deltaPayload, visibleBytes);
                AppendPod(deltaPayload, removedBytes);
                AppendPod(deltaPayload, zero);
                if (updatedBytes) AppendBytes(deltaPayload, updates.data(), updatedBytes);
                if (visibleBytes) AppendBytes(deltaPayload, visible.data(), visibleBytes);
                if (removedBytes) AppendBytes(deltaPayload, removed.data(), removedBytes);

                luciora_environment_desc envDesc{};
                envDesc.struct_size = sizeof(envDesc);
                envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                std::copy_n(sunDir, 3u, envDesc.sun_direction);
                envDesc.has_temporal_history = 1u;
                std::vector<radray::byte> envPayload;
                AppendPod(envPayload, envDesc);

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
                appendChunk(4u, envPayload);

                struct SceneEnvelope {
                    uint32_t Op, TotalSize;
                    uint64_t Epoch;
                    uint32_t Options, ChunkCount;
                    int64_t Now, Fade;
                } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, 0u, 4u, 1000, 0};
                std::vector<radray::byte> out;
                AppendPod(out, env);
                out.insert(out.end(), sceneBody.begin(), sceneBody.end());
                return out;
            };

            struct S9Context {
                TitanHeightmap Heightmap;
                TitanVsm Vsm;
                VisibleScene Scene;
                radray::IntrusivePtr<radray::GpuBuffer> IdxResident;
                uint64_t IdxUploaded{};
            };

            auto runHorizonStep = [&](S9Context& ctx,
                                      const std::vector<uint8_t>& pageBytes,
                                      luciora_gpu_buffer* pageBufPtr,
                                      const std::vector<radray::byte>& sceneBytes,
                                      bool uploadAssets,
                                      bool useVsm,
                                      std::vector<uint8_t>& outRg) -> bool {
                struct S9State {
                    TestHarness* Harness{};
                    S9Context* Ctx{};
                    WorldRenderer World{};
                    std::span<const uint8_t> PageBytes;
                    std::span<const uint8_t> WhitePixels;
                    std::span<const radray::byte> SceneBytes;
                    luciora_gpu_buffer* PageBuf{};
                    luciora_gpu_texture* WhiteTex{};
                    bool UploadAssets{};
                    bool UseVsm{};
                    uint32_t RgPitch{};
                    radray::gpu::Buffer* RbShadow{};
                } state{
                    h.get(), &ctx, {}, pageBytes, whitePixels, sceneBytes, pageBufPtr, &whiteTex, uploadAssets, useVsm, rgPitch, rbShadow.get()};

                TestFramePipeline::RunParams rp{};
                rp.HookData = &state;
                rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                    auto* st = static_cast<S9State*>(ud);
                    auto& memory = slot.GetMemoryResource();
                    auto& luisa = st->Harness->Pipeline->Luisa();
                    auto& dev = st->Harness->DeviceCtx->GetDevice();

                    FrameTextureImports imports{graph, slot, luisa.Caps()};
                    if (st->UploadAssets) {
                        const auto pageHandle = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                        graph.UploadBuffer(pageHandle, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));
                        graph.MarkOutput(pageHandle);
                        const auto texHandle = imports.Import(st->WhiteTex, true);
                        graph.UploadTexture(texHandle, {0u, 0u, 0u, 0u, kWhiteDim, kWhiteDim},
                                            radray::RDGTextureUploadSource::BorrowedBytes(std::as_bytes(st->WhitePixels)));
                        graph.MarkOutput(texHandle);
                    }
                    const auto texHandle = imports.Import(st->WhiteTex, true);

                    auto& world = st->World;
                    if (!world.Capture(memory, st->SceneBytes, st->Ctx->Scene, st->Harness->FakeOwner, luisa)) return false;
                    world.RequireQuads(64u);
                    if (!world.ImportIndices(graph, dev, st->Ctx->IdxResident, st->Ctx->IdxUploaded)) return false;
                    if (!world.UploadBindless(graph)) return false;

                    std::pmr::vector<VisibleLayer> visLayers(&memory);
                    for (const auto& l : world.Layers()) visLayers.push_back(l);
                    std::pmr::vector<shaders::TitanClusterInstanceData> visClusters(&memory);
                    if (!world.PackResidentClusters(memory, visLayers, false, visClusters) || visClusters.empty()) return false;
                    auto visArray = FrameArray<shaders::TitanClusterInstanceData>(memory, visClusters.size());
                    for (size_t i = 0u; i < visClusters.size(); ++i) {
                        visArray[i] = visClusters[i];
                        visArray[i].ClusterIdPlusOne = static_cast<uint32_t>(i + 1u);
                    }
                    const auto clusterBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = visArray.size_bytes(),
                         .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                         .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                        radray::RDGUploadSource::BorrowedBytes(std::as_bytes(visArray)));

                    using radray::gpu::TextureDimension;
                    using radray::gpu::TextureFormat;
                    using radray::gpu::TextureUse;
                    const auto kSurf = TextureUse::RenderTarget | TextureUse::Resource | TextureUse::UnorderedAccess;
                    const auto makeTex = [&](uint32_t w, uint32_t hh, TextureFormat fmt, radray::gpu::TextureUses u) {
                        return graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                    .Width = w,
                                                    .Height = hh,
                                                    .DepthOrArraySize = 1u,
                                                    .MipLevels = 1u,
                                                    .SampleCount = 1u,
                                                    .Format = fmt,
                                                    .Usage = u});
                    };
                    const auto visBuffer = makeTex(kS9W, kS9H, TextureFormat::R32_UINT, kSurf);
                    const auto mainDepth = makeTex(kS9W, kS9H, TextureFormat::D32_FLOAT, TextureUse::DepthStencilWrite | TextureUse::Resource);
                    const auto gbufferA = makeTex(kS9W, kS9H, TextureFormat::RGBA8_UNORM, kSurf);
                    const auto gbufferB = makeTex(kS9W, kS9H, TextureFormat::RGBA16_UINT, kSurf);
                    const auto gbufferC = makeTex(kS9W, kS9H, TextureFormat::RGBA16_UINT, kSurf);
                    const auto velocity = makeTex(kS9W, kS9H, TextureFormat::RG16_FLOAT, kSurf);
                    const auto reactive = makeTex(kS9W, kS9H, TextureFormat::R8_UNORM, kSurf);
                    const auto tileMask = makeTex((kS9W + 7u) / 8u, (kS9H + 7u) / 8u, TextureFormat::R32_UINT,
                                                  TextureUse::Resource | TextureUse::UnorderedAccess);
                    graph.AddClearColor(visBuffer, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                    graph.AddClearDepthStencil(mainDepth, {0.0f, 0u}, true, false);
                    graph.AddClearColor(gbufferA, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                    graph.AddClearColor(gbufferB, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                    graph.AddClearColor(gbufferC, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                    graph.AddClearColor(velocity, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});
                    graph.AddClearColor(reactive, {}, radray::RDGAttachmentSlice{0u, 0u, 1u});

                    luciora_material_desc defMat{};
                    defMat.struct_size = sizeof(defMat);
                    defMat.roughness = 0.85f;
                    defMat.reflectance = 0.5f;
                    alignas(16) std::array<uint8_t, 64> matBytes{};
                    std::memcpy(matBytes.data(), &defMat, sizeof(defMat));
                    const auto matBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = matBytes.size(),
                         .Usage = radray::gpu::BufferUse::Resource,
                         .Alignment = sizeof(shaders::TitanMaterialWord)},
                        radray::RDGUploadSource::Generated(
                            matBytes.size(), matBytes, +[](const std::array<uint8_t, 64>& v, radray::RDGUploadWriteContext& ctx) noexcept {
                                std::memcpy(ctx.Bytes.data(), v.data(), v.size());
                                return true;
                            }));

                    auto visProg = luisa.Acquire(shaders::TitanVisBufferSolidShaderDesc());
                    auto resolveProg = luisa.Acquire(shaders::TitanVisBufferResolveShaderDesc(0u));
                    auto tileProg = luisa.Acquire(shaders::TitanTileClassifyShaderDesc());
                    if (!visProg || !resolveProg || !tileProg) return false;

                    {
                        shaders::TitanVisBufferParams vp{};
                        const auto& v = world.View();
                        std::copy_n(v.projection, 16u, vp.Projection);
                        std::copy_n(v.view_rotation, 16u, vp.Rotation);
                        std::copy_n(v.camera_block, 3u, vp.Camera);
                        std::copy_n(v.camera_fraction, 3u, vp.Fraction);
                        struct VisPassData {
                            WorldRenderer* World{};
                            LuisaRasterProgram<shaders::TitanVisBufferSolidSignature> Prog;
                            LuisaGlobalAllocation Globals;
                            radray::RDGBufferHandle Clusters;
                            radray::RDGBufferHandle Indices;
                            uint32_t Count{};
                            shaders::TitanVisBufferParams Params{};
                            radray::gpu::GraphicsPipelineState* Pso{};
                            LuisaPreparedBinding Prepared{};
                            radray::gpu::IndexBufferView IndexView{};
                            radray::gpu::VertexBufferBinding Vbv{};
                        };
                        const auto globals = AllocateLuisaGlobalBuffer(graph, *visProg.Object(), 1u);
                        auto pass = graph.AddRasterPass(
                            "Suite9.Vis",
                            VisPassData{&world, visProg, globals, clusterBuf, world.Indices(),
                                        static_cast<uint32_t>(visArray.size()), vp},
                            +[](radray::RDGRasterPassBuilder& builder, VisPassData& d) {
                                using radray::gpu::BufferSyncState;
                                builder.ReadBuffer(d.Clusters, BufferSyncState::Vertex());
                                builder.ReadBuffer(d.Indices, BufferSyncState::Index());
                                if (d.Globals.IsValid()) builder.ReadBuffer(d.Globals.Buffer, BufferSyncState::ShaderRead());
                                if (d.World->BindlessSlotTable().IsValid()) builder.ReadBuffer(d.World->BindlessSlotTable(), BufferSyncState::ShaderRead());
                                if (d.World->BindlessBufferMeta().IsValid()) builder.ReadBuffer(d.World->BindlessBufferMeta(), BufferSyncState::ShaderRead());
                                for (const auto& ph : d.World->TerrainPageHandles()) builder.ReadBuffer(ph, BufferSyncState::ShaderRead());
                            },
                            +[](const VisPassData& d, radray::RDGRasterPassContext& c) noexcept {
                                auto& enc = c.GetEncoder();
                                enc.SetViewport({0.0f, 0.0f, float(kS9W), float(kS9H), 0.0f, 1.0f});
                                enc.SetScissor({0, 0, kS9W, kS9H});
                                enc.BindGraphicsPipelineState(d.Pso);
                                if (!BindPreparedLuisa(enc, d.Prepared)) return false;
                                enc.BindIndexBuffer(d.IndexView);
                                enc.BindVertexBuffers({&d.Vbv, 1u});
                                enc.DrawIndexed(6u, d.Count, 0u, 0, 0u);
                                return enc.IsValid();
                            },
                            +[](VisPassData& d, radray::RDGPrepareContext& c) noexcept {
                                LuisaGraphicsKey key{};
                                key.Primitive.Cull = radray::gpu::CullMode::None;
                                key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(TextureFormat::R32_UINT));
                                key.DepthStencil = radray::gpu::DepthStencilState{
                                    .Format = TextureFormat::D32_FLOAT,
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
                                d.IndexView = FrameIndexView(c.ResolveBuffer(d.Indices));
                                d.Vbv = {0u, FrameVertexView(c.ResolveBuffer(d.Clusters))};
                                return true;
                            });
                        pass.SetRenderArea({0, 0, kS9W, kS9H});
                        pass.WriteColor(0u, visBuffer, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
                        pass.SetDepthStencil(mainDepth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                             radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                                             radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0.0f, 0u});
                    }

                    const auto& view = world.View();
                    shaders::TitanVisResolveParams rp{};
                    std::copy_n(view.projection, 16u, rp.Projection);
                    std::copy_n(view.view_rotation, 16u, rp.ViewRotation);
                    std::copy_n(view.projection, 16u, rp.UnjitteredProjection);
                    std::copy_n(view.projection, 16u, rp.PrevUnjitteredProjection);
                    std::copy_n(view.view_rotation, 16u, rp.PrevViewRotation);
                    std::copy_n(view.camera_block, 3u, rp.CameraBlock);
                    std::copy_n(view.camera_fraction, 3u, rp.CameraFraction);
                    rp.ScreenWidth = kS9W;
                    rp.ScreenHeight = kS9H;
                    rp.MaterialCount = 1u;
                    rp.AtlasPixelSize[0] = 1.0f / float(kWhiteDim);
                    rp.AtlasPixelSize[1] = 1.0f / float(kWhiteDim);
                    const LuisaBindlessInput pagesInput{
                        .SlotTable = world.BindlessSlotTable(),
                        .BufferMetadata = world.BindlessBufferMeta(),
                        .SlotCount = world.TerrainPageCount(),
                        .Buffers = world.TerrainPageHandles()};
                    if (!AddLuisaComputePass(
                            graph, "Suite9.VisResolve",
                            BindLuisaArgs(resolveProg, rp,
                                          LuisaTextureInput{.Texture = visBuffer},
                                          pagesInput,
                                          LuisaBufferInput{.Buffer = clusterBuf},
                                          LuisaBufferInput{.Buffer = matBuf},
                                          LuisaTextureInput{.Texture = texHandle},
                                          LuisaTextureInput{.Texture = texHandle},
                                          LuisaTextureInput{.Texture = texHandle},
                                          LuisaTextureInput{.Texture = gbufferA},
                                          LuisaTextureInput{.Texture = gbufferB},
                                          LuisaTextureInput{.Texture = gbufferC},
                                          LuisaTextureInput{.Texture = velocity},
                                          LuisaTextureInput{.Texture = reactive}),
                            kS9W, kS9H, 1u)) {
                        return false;
                    }

                    const radray::RDGTextureViewDescriptor depthSrv{
                        .Dim = TextureDimension::Dim2D,
                        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = radray::gpu::TextureAspect::Depth},
                        .Usage = radray::gpu::TextureViewUsage::Resource};
                    const shaders::TitanTileClassifyParams tp{kS9W, kS9H, {0u, 0u}};
                    if (!AddLuisaComputePass(
                            graph, "Suite9.TileClassify",
                            BindLuisaArgs(tileProg, tp,
                                          LuisaTextureInput{.Texture = gbufferC},
                                          LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                                          LuisaTextureInput{.Texture = tileMask}),
                            kS9W, kS9H, 1u)) {
                        return false;
                    }

                    WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};
                    CompiledWorldFrame frame{};
                    frame.Scene = &world;

                    TitanHeightmapOutputs hmapOut{};
                    if (!st->Ctx->Heightmap.Build(
                            wg, frame, TitanHeightmapSettings{.AllowReadback = true}, hmapOut)) {
                        return false;
                    }
                    if (!hmapOut.Active) return false;
                    st->Ctx->Heightmap.CommitState();

                    TitanVsmOutputs vsmOut{};
                    if (st->UseVsm) {
                        if (!st->Ctx->Vsm.BuildForRigids(
                                wg, frame, {}, mainDepth, kS9W, kS9H,
                                TitanVsmSettings{.CascadeCount = 4u, .AllowReadback = true}, vsmOut)) {
                            return false;
                        }
                        if (!vsmOut.Active) return false;
                        st->Ctx->Vsm.CommitState();
                    }

                    const TitanShadowResolveSettings resolveCfg{
                        .EnableVsm = st->UseVsm,
                        .EnablePcss = true,
                        .EnableContactShadows = false,
                        .EnableHorizonShadows = true,
                        .AllowReadback = true};
                    radray::RDGTextureHandle shadowMask{};
                    if (!st->Ctx->Vsm.ResolveScreenShadows(
                            wg, frame, vsmOut, gbufferB, gbufferC, mainDepth, tileMask,
                            kS9W, kS9H, resolveCfg, shadowMask, hmapOut)) {
                        return false;
                    }

                    const auto dst = graph.ImportBuffer(st->RbShadow, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                    struct Cpy {
                        radray::RDGTextureHandle Src;
                        radray::RDGBufferHandle Dst;
                        radray::gpu::Texture* Image{};
                    };
                    auto cp = graph.AddCopyPass(
                        "Suite9.CopyShadow", Cpy{shadowMask, dst},
                        +[](const Cpy& d, radray::RDGCopyPassContext& c) noexcept {
                            const auto t = c.ResolveBuffer(d.Dst);
                            auto& cmd = c.GetCommandBuffer();
                            cmd.CopyTextureToBuffer(t.Buffer.Get(), t.Offset, d.Image,
                                                    {0u, 1u, 0u, 1u, radray::gpu::TextureAspect::Color});
                            return cmd.IsValid();
                        },
                        +[](Cpy& d, radray::RDGPrepareContext& c) noexcept {
                            d.Image = &c.Resolve(d.Src);
                            return true;
                        });
                    cp.ReadTexture(shadowMask, {0u, 1u, 0u, 1u}).WriteBuffer(dst);
                    graph.MarkOutput(dst);
                    return true;
                };

                h->Scheduler->BeginFrame();
                h->Pipeline->Active = &rp;
                const auto run = h->Scheduler->RunFrame();
                h->Scheduler->WaitIdle();
                h->Pipeline->Active = nullptr;
                CHECK(run != radray::FrameRunResult::DeviceLost && rp.Ok);
                CHECK(rbShadow->InvalidateMappedRange({0u, rgReadbackBytes}));
                outRg.assign(size_t{kS9W} * kS9H * 2u, 0u);
                const auto* src = static_cast<const uint8_t*>(rbShadow->GetMappedData().Get());
                for (uint32_t y = 0u; y < kS9H; ++y) {
                    std::memcpy(outRg.data() + size_t{y} * rgRowBytes, src + size_t{y} * rgPitch, rgRowBytes);
                }
                return true;
            };

            auto sampleWorldVis = [](const std::vector<uint8_t>& rg,
                                     std::array<float, 3> camPos,
                                     float wx, float wy, float wz) {
                const float d = -(wz - camPos[2]);
                const float ndcX = (wx - camPos[0]) / d;
                const float ndcY = (wy - camPos[1]) / d;
                const uint32_t px = static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kS9W), 0.0f, float(kS9W - 1u)));
                const uint32_t py = static_cast<uint32_t>(std::clamp((ndcY * 0.5f + 0.5f) * float(kS9H), 0.0f, float(kS9H - 1u)));
                return static_cast<float>(rg[(size_t{py} * kS9W + px) * 2u]) / 255.0f;
            };

            // 9.1: 420 m distant mountain peak + 0.53 deg soft horizon crest + 35 m lower hill,
            // plus stationary 0-cell update, 320 m standalone check, and end-to-end TitanWorldPipeline.
            {
                const float elev8 = 8.0f * 3.14159265f / 180.0f;
                const float sun8[3]{0.0f, std::sin(elev8), -std::cos(elev8)};
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc sGround0{}, sGround1{}, sGround2{}, sGround3{};
                luciora_terrain_section_desc sPeak0{}, sPeak1{}, sCrest0{}, sCrest1{}, sHill0{}, sHill1{};
                const auto qG0 = makeFlatQuad(-32.0f, -16.0f, -28.0f, -12.0f, 0.0f);
                const auto qG1 = makeFlatQuad(-16.0f, 0.0f, -28.0f, -12.0f, 0.0f);
                const auto qG2 = makeFlatQuad(0.0f, 16.0f, -28.0f, -12.0f, 0.0f);
                const auto qG3 = makeFlatQuad(16.0f, 32.0f, -28.0f, -12.0f, 0.0f);
                CHECK(makeS9Section(bytes, 1u, {-32, 0, -28}, {&qG0, 1u}, sGround0));
                CHECK(makeS9Section(bytes, 2u, {-16, 0, -28}, {&qG1, 1u}, sGround1));
                CHECK(makeS9Section(bytes, 3u, {0, 0, -28}, {&qG2, 1u}, sGround2));
                CHECK(makeS9Section(bytes, 4u, {16, 0, -28}, {&qG3, 1u}, sGround3));

                // 32 m deep ridges at z in [-496, -464] (distance 444..476 m from z = -20; strictly beyond
                // VSM's snapped rear slab zOrigin - ZHalfExtent = -64 - 384 = -448 m, yet inside Level 1 [-510, +510)).
                const auto qPeak0 = makeFlatQuad(-20.0f, -8.0f, -480.0f, -464.0f, 85.0f, 180u);
                const auto qPeak1 = makeFlatQuad(-20.0f, -8.0f, -496.0f, -480.0f, 85.0f, 180u);
                const auto qCrest0 = makeFlatQuad(-4.0f, 4.0f, -480.0f, -464.0f, 65.2f, 180u);
                const auto qCrest1 = makeFlatQuad(-4.0f, 4.0f, -496.0f, -480.0f, 65.2f, 180u);
                const auto qHill0 = makeFlatQuad(8.0f, 20.0f, -480.0f, -464.0f, 35.0f, 180u);
                const auto qHill1 = makeFlatQuad(8.0f, 20.0f, -496.0f, -480.0f, 35.0f, 180u);
                CHECK(makeS9Section(bytes, 5u, {-20, 72, -480}, {&qPeak0, 1u}, sPeak0));
                CHECK(makeS9Section(bytes, 6u, {-20, 72, -496}, {&qPeak1, 1u}, sPeak1));
                CHECK(makeS9Section(bytes, 7u, {-4, 56, -480}, {&qCrest0, 1u}, sCrest0));
                CHECK(makeS9Section(bytes, 8u, {-4, 56, -496}, {&qCrest1, 1u}, sCrest1));
                CHECK(makeS9Section(bytes, 9u, {8, 24, -480}, {&qHill0, 1u}, sHill0));
                CHECK(makeS9Section(bytes, 10u, {8, 24, -496}, {&qHill1, 1u}, sHill1));

                auto pageBuf = makePageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc allSecs[]{
                    sGround0, sGround1, sGround2, sGround3,
                    sPeak0, sPeak1, sCrest0, sCrest1, sHill0, sHill1};
                const uint32_t visGround[]{1u, 2u, 3u, 4u};

                S9Context ctx{};
                std::vector<uint8_t> rg0, rg1;
                const auto f0Bytes = makeS9SceneBytes(910u, {0, 0, 0}, {0.0f, 6.0f, 0.0f}, sun8, &pageBuf, allSecs, {}, visGround);
                CHECK(runHorizonStep(ctx, bytes, &pageBuf, f0Bytes, true, true, rg0));
                CHECK(ctx.Heightmap.WasUpdatedThisFrame());
                CHECK(ctx.Heightmap.LastUpdatedCells() == shaders::kTitanHmapTotalCells);

                const std::array<float, 3> camPos{0.0f, 6.0f, 0.0f};
                const float peakVis = sampleWorldVis(rg0, camPos, -14.0f, 0.0f, -20.0f);
                const float hillVis = sampleWorldVis(rg0, camPos, 14.0f, 0.0f, -20.0f);
                float crestSum = 0.0f;
                uint32_t crestCount = 0u;
                uint32_t crestSoftCount = 0u;
                for (float wx = -1.5f; wx <= 1.5f; wx += 0.25f) {
                    for (float wz = -21.0f; wz <= -19.0f; wz += 0.5f) {
                        const float v = sampleWorldVis(rg0, camPos, wx, 0.0f, wz);
                        crestSum += v;
                        if (v > 0.15f && v < 0.85f) ++crestSoftCount;
                        ++crestCount;
                    }
                }
                const float crestMean = crestSum / float(crestCount);
                std::printf("world_depth_test: %s Suite9.1 460m peakVis=%.3f crestMean=%.3f(soft=%u/%u) hillVis=%.3f\n",
                            backendName, peakVis, crestMean, crestSoftCount, crestCount, hillVis);
                CHECK(peakVis < 0.10f);
                CHECK(hillVis > 0.95f);
                CHECK(crestMean > 0.15f && crestMean < 0.85f);
                CHECK(crestSoftCount > 0u);

                // Stationary Frame 2: zero heightmap updates, identical shadow mask.
                const auto f1Bytes = makeS9SceneBytes(910u, {0, 0, 0}, {0.0f, 6.0f, 0.0f}, sun8, &pageBuf, {}, {}, visGround);
                CHECK(runHorizonStep(ctx, bytes, &pageBuf, f1Bytes, false, true, rg1));
                CHECK(!ctx.Heightmap.WasUpdatedThisFrame());
                CHECK(ctx.Heightmap.LastUpdatedCells() == 0u);
                CHECK(rg1 == rg0);

                // 320 m mountain standalone horizon check (VSM disabled -> tStart = 16 m).
                {
                    std::vector<uint8_t> bytes320;
                    luciora_terrain_section_desc g0{}, g1{}, g2{}, g3{};
                    CHECK(makeS9Section(bytes320, 1u, {-32, 0, -28}, {&qG0, 1u}, g0));
                    CHECK(makeS9Section(bytes320, 2u, {-16, 0, -28}, {&qG1, 1u}, g1));
                    CHECK(makeS9Section(bytes320, 3u, {0, 0, -28}, {&qG2, 1u}, g2));
                    CHECK(makeS9Section(bytes320, 4u, {16, 0, -28}, {&qG3, 1u}, g3));
                    // 96 m wide ridge spanning z in [-400, -304] (distance 284..380 m from z = -20).
                    std::vector<luciora_terrain_section_desc> secs320{g0, g1, g2, g3};
                    for (int32_t zi = 0; zi < 6; ++zi) {
                        const float z0 = -320.0f - float(zi) * 16.0f;
                        const auto qp = makeFlatQuad(-20.0f, -8.0f, z0, z0 + 16.0f, 75.0f, 180u);
                        const auto qh = makeFlatQuad(8.0f, 20.0f, z0, z0 + 16.0f, 25.0f, 180u);
                        luciora_terrain_section_desc sp{}, sh{};
                        CHECK(makeS9Section(bytes320, uint32_t(10 + zi), {-20, 64, static_cast<int32_t>(z0)}, {&qp, 1u}, sp));
                        CHECK(makeS9Section(bytes320, uint32_t(20 + zi), {8, 16, static_cast<int32_t>(z0)}, {&qh, 1u}, sh));
                        secs320.push_back(sp);
                        secs320.push_back(sh);
                    }
                    auto page320 = makePageBuf(bytes320);
                    CHECK(page320.Gpu);
                    S9Context ctx320{};
                    std::vector<uint8_t> rg320;
                    const auto s320Bytes = makeS9SceneBytes(911u, {0, 0, 0}, {0.0f, 6.0f, 0.0f}, sun8, &page320, secs320, {}, visGround);
                    CHECK(runHorizonStep(ctx320, bytes320, &page320, s320Bytes, true, false, rg320));
                    const float p320Vis = sampleWorldVis(rg320, camPos, -14.0f, 0.0f, -20.0f);
                    const float h320Vis = sampleWorldVis(rg320, camPos, 14.0f, 0.0f, -20.0f);
                    std::printf("world_depth_test: %s Suite9.1b 320m standalone peakVis=%.3f hillVis=%.3f\n",
                                backendName, p320Vis, h320Vis);
                    CHECK(p320Vis < 0.10f);
                    CHECK(h320Vis > 0.95f);
                }

                // End-to-end TitanWorldPipeline::SetupGraph Mirror luminance behind 420 m peak vs 35 m hill.
                {
                    TitanWorldPipeline titanPipe;
                    CHECK(titanPipe.Configure(R"({"autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    CHECK(h->UploadHeap(titanPipe, bytes));
                    {
                        std::vector<radray::byte> cmds;
                        std::vector<radray::byte> uploadData;
                        AppendBytes(uploadData, whitePixels.data(), whitePixels.size());
                        struct WireUploadCmd {
                            uint32_t Op, Size;
                            luciora_gpu_texture* Id;
                            uint32_t Mip, Layer, X, Y, W, H;
                            uint32_t Pitch, Reserved;
                            uint64_t Offset;
                        } wcmd{4u, sizeof(WireUploadCmd), &whiteTex, 0u, 0u, 0u, 0u, kWhiteDim, kWhiteDim, kWhiteDim * 4u, 0u, 0u};
                        AppendPod(cmds, wcmd);
                        CHECK(h->ExecuteBatch(titanPipe, cmds, uploadData, false, false, UINT32_MAX, nullptr));
                    }

                    std::vector<radray::byte> cmds;
                    struct PhaseCmd {
                        uint32_t Op, Size, Phase, Reserved;
                    } p{25u, sizeof(PhaseCmd), 1u, 0u};
                    AppendPod(cmds, p);
                    auto pipeSceneBytes = makeS9SceneBytes(912u, {0, 0, 0}, {0.0f, 6.0f, 0.0f}, sun8, &h->HeapBuf, allSecs, {}, visGround);
                    cmds.insert(cmds.end(), pipeSceneBytes.begin(), pipeSceneBytes.end());

                    wire::Pass pass{};
                    pass.Opcode = 28u;
                    pass.Size = sizeof(wire::Pass) + 2u * sizeof(wire::Attachment);
                    pass.Colors = 1u;
                    pass.Depth = 1u;
                    pass.Area = {0, 0, kWidth, kHeight};
                    AppendPod(cmds, pass);
                    wire::Attachment colorAtt{};
                    colorAtt.View = {&h->ColorTex, 0u, 0u};
                    colorAtt.Clear = 1u;
                    colorAtt.Value = {{0.05f, 0.1f, 0.25f, 1.0f}};
                    AppendPod(cmds, colorAtt);
                    wire::Attachment depthAtt{};
                    depthAtt.View = {&h->DepthTex, 0u, 0u};
                    depthAtt.Clear = 1u;
                    depthAtt.Value = {{0.0f, 0.0f, 0.0f, 0.0f}};
                    AppendPod(cmds, depthAtt);
                    WorldDraw domain{};
                    domain.Opcode = 27u;
                    domain.Size = sizeof(WorldDraw);
                    domain.Domain = LUCIORA_WORLD_LIT;
                    domain.Layer = 1u;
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
                    d.Kind = 3u;
                    d.Count = 1u;
                    d.Instances = 1u;
                    d.Scissor = {0, 0, kWidth, kHeight};
                    d.Bindings = 2u;
                    AppendPod(cmds, d);
                    wire::Binding bAtlas{};
                    bAtlas.Resource = reinterpret_cast<uint64_t>(&whiteTex);
                    bAtlas.Kind = 5u;
                    bAtlas.Format = 0u;
                    bAtlas.Slot = 0u;
                    bAtlas.Routing = 0u;
                    bAtlas.Sampling = {0u, 1u, 0.0f, 1u};
                    AppendPod(cmds, bAtlas);
                    wire::Binding bLight{};
                    bLight.Resource = reinterpret_cast<uint64_t>(&h->LightTex);
                    bLight.Kind = 5u;
                    bLight.Format = 12u;
                    bLight.Slot = 1u;
                    bLight.Routing = 0u;
                    bLight.Sampling = {0u, 1u, 0.0f, 1u};
                    AppendPod(cmds, bLight);
                    struct EndPassCmd {
                        uint32_t Op, Size;
                    } endPass{13u, sizeof(EndPassCmd)};
                    AppendPod(cmds, endPass);
                    struct PhaseEnd {
                        uint32_t Op, Size, Phase, Reserved;
                    } pe{25u, sizeof(PhaseEnd), 2u, 0u};
                    AppendPod(cmds, pe);

                    FrameReadout ro{};
                    CHECK(h->ExecuteBatch(titanPipe, cmds, {}, true, false, UINT32_MAX, &ro));
                    titanPipe.OnDeactivate();
                    auto sampleMirrorLuma = [&](float wx, float wz) {
                        const float dd = -wz;
                        const float ndcX = wx / dd;
                        const float ndcY = -6.0f / dd;
                        const uint32_t px = static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kWidth), 0.0f, float(kWidth - 1u)));
                        const uint32_t py = static_cast<uint32_t>(std::clamp((ndcY * 0.5f + 0.5f) * float(kHeight), 0.0f, float(kHeight - 1u)));
                        const size_t idx = (size_t{py} * kWidth + px) * 4u;
                        return (0.2126f * float(ro.Color[idx + 0u]) +
                                0.7152f * float(ro.Color[idx + 1u]) +
                                0.0722f * float(ro.Color[idx + 2u])) /
                               255.0f;
                    };
                    const float peakLuma = sampleMirrorLuma(-14.0f, -20.0f);
                    const float hillLuma = sampleMirrorLuma(14.0f, -20.0f);
                    std::printf("world_depth_test: %s Suite9.1c Mirror peakLuma=%.4f hillLuma=%.4f delta=%.4f\n",
                                backendName, peakLuma, hillLuma, hillLuma - peakLuma);
                    CHECK(hillLuma > peakLuma + 0.05f);
                }
            }

            // 9.2: Toroidal camera scroll (+32 blocks) + mountain peak section removal.
            {
                const float elev8 = 8.0f * 3.14159265f / 180.0f;
                const float sun8[3]{0.0f, std::sin(elev8), -std::cos(elev8)};
                std::vector<uint8_t> bytes;
                std::vector<luciora_terrain_section_desc> secs;
                std::vector<uint32_t> visGround;
                for (int32_t xi = 0; xi < 5; ++xi) {
                    const float x0 = -32.0f + float(xi) * 16.0f;
                    const auto qg = makeFlatQuad(x0, x0 + 16.0f, -28.0f, -12.0f, 0.0f);
                    luciora_terrain_section_desc sg{};
                    const uint32_t id = uint32_t(1 + xi);
                    CHECK(makeS9Section(bytes, id, {static_cast<int32_t>(x0), 0, -28}, {&qg, 1u}, sg));
                    secs.push_back(sg);
                    visGround.push_back(id);
                }
                const auto qPeakB0 = makeFlatQuad(12.0f, 28.0f, -480.0f, -464.0f, 85.0f, 180u);
                const auto qPeakB1 = makeFlatQuad(12.0f, 28.0f, -496.0f, -480.0f, 85.0f, 180u);
                luciora_terrain_section_desc sPeakB0{}, sPeakB1{};
                CHECK(makeS9Section(bytes, 10u, {12, 72, -480}, {&qPeakB0, 1u}, sPeakB0));
                CHECK(makeS9Section(bytes, 11u, {12, 72, -496}, {&qPeakB1, 1u}, sPeakB1));
                secs.push_back(sPeakB0);
                secs.push_back(sPeakB1);

                auto pageBuf = makePageBuf(bytes);
                CHECK(pageBuf.Gpu);
                S9Context ctx{};
                std::vector<uint8_t> rg;

                // Frame 0: initial build at (0, 6, 0).
                CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                     makeS9SceneBytes(920u, {0, 0, 0}, {0.0f, 6.0f, 0.0f}, sun8, &pageBuf, secs, {}, visGround),
                                     true, true, rg));
                CHECK(ctx.Heightmap.LastUpdatedCells() == shaders::kTitanHmapTotalCells);

                // Frame 1: stationary -> 0 updated cells.
                CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                     makeS9SceneBytes(920u, {0, 0, 0}, {0.0f, 6.0f, 0.0f}, sun8, &pageBuf, {}, {}, visGround),
                                     false, true, rg));
                CHECK(!ctx.Heightmap.WasUpdatedThisFrame() && ctx.Heightmap.LastUpdatedCells() == 0u);

                // Frame 2: scroll +32 blocks in X -> partial toroidal strip update.
                CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                     makeS9SceneBytes(920u, {32, 0, 0}, {0.0f, 6.0f, 0.0f}, sun8, &pageBuf, {}, {}, visGround),
                                     false, true, rg));
                const uint32_t scrollCells = ctx.Heightmap.LastUpdatedCells();
                CHECK(ctx.Heightmap.WasUpdatedThisFrame() && scrollCells > 0u && scrollCells < shaders::kTitanHmapTotalCells);
                const float scrollShadowVis = sampleWorldVis(rg, {32.0f, 6.0f, 0.0f}, 20.0f, 0.0f, -20.0f);
                const float scrollLitVis = sampleWorldVis(rg, {32.0f, 6.0f, 0.0f}, 40.0f, 0.0f, -20.0f);
                CHECK(scrollShadowVis < 0.10f);
                CHECK(scrollLitVis > 0.95f);

                // Frame 3: remove mountain peak sections (10, 11) -> dirty-column clear restores visibility to 1.0.
                const uint32_t removePeak[]{10u, 11u};
                CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                     makeS9SceneBytes(920u, {32, 0, 0}, {0.0f, 6.0f, 0.0f}, sun8, &pageBuf, {}, removePeak, visGround),
                                     false, true, rg));
                const uint32_t removeCells = ctx.Heightmap.LastUpdatedCells();
                const float afterRemoveVis = sampleWorldVis(rg, {32.0f, 6.0f, 0.0f}, 20.0f, 0.0f, -20.0f);
                std::printf("world_depth_test: %s Suite9.2 scrollCells=%u shadow=%.3f lit=%.3f removeCells=%u afterRemove=%.3f\n",
                            backendName, scrollCells, scrollShadowVis, scrollLitVis, removeCells, afterRemoveVis);
                CHECK(ctx.Heightmap.WasUpdatedThisFrame() && removeCells > 0u && removeCells < 2048u);
                CHECK(afterRemoveVis > 0.95f);
            }

            // 9.3: Near-field arch / roof (y = 12 at z = -10) must NOT falsely self-shadow courtyard floor (y = 0).
            {
                const float elev25 = 25.0f * 3.14159265f / 180.0f;
                const float sun25[3]{std::cos(elev25), std::sin(elev25), 0.0f};
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc sFloorL{}, sFloorR{}, sRoof{};
                const auto qFL = makeFlatQuad(-16.0f, 0.0f, -16.0f, -4.0f, 0.0f);
                const auto qFR = makeFlatQuad(0.0f, 16.0f, -16.0f, -4.0f, 0.0f);
                const auto qRoof = makeFlatQuad(-4.0f, 4.0f, -12.0f, -8.0f, 12.0f, 180u);
                CHECK(makeS9Section(bytes, 1u, {-16, 0, -16}, {&qFL, 1u}, sFloorL));
                CHECK(makeS9Section(bytes, 2u, {0, 0, -16}, {&qFR, 1u}, sFloorR));
                CHECK(makeS9Section(bytes, 3u, {-4, 0, -12}, {&qRoof, 1u}, sRoof));

                auto pageBuf = makePageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc allSecs[]{sFloorL, sFloorR, sRoof};
                const uint32_t visFloor[]{1u, 2u};
                const auto sceneBytes = makeS9SceneBytes(930u, {0, 0, 0}, {0.0f, 2.5f, 0.0f}, sun25, &pageBuf, allSecs, {}, visFloor);

                S9Context ctxVsm{}, ctxNoVsm{};
                std::vector<uint8_t> rgVsm, rgNoVsm;
                CHECK(runHorizonStep(ctxVsm, bytes, &pageBuf, sceneBytes, true, true, rgVsm));
                CHECK(runHorizonStep(ctxNoVsm, bytes, &pageBuf, sceneBytes, false, false, rgNoVsm));
                const float underArchVsm = sampleWorldVis(rgVsm, {0.0f, 2.5f, 0.0f}, 0.0f, 0.0f, -10.0f);
                const float underArchNoVsm = sampleWorldVis(rgNoVsm, {0.0f, 2.5f, 0.0f}, 0.0f, 0.0f, -10.0f);
                std::printf("world_depth_test: %s Suite9.3 near-arch underArchVsm=%.3f underArchNoVsm=%.3f\n",
                            backendName, underArchVsm, underArchNoVsm);
                CHECK(underArchVsm == 1.0f);
                CHECK(underArchNoVsm == 1.0f);
            }

            // 9.4: [P1-1] Level 1 half-cell neighbor preservation (both positive and negative X).
            // Removing sections at Origin=(16,0,-480/-496) and (-14,0,-480/-496) clears Level 1
            // cells 7 ([14,16)) and -8 ([-16,-14)); narrow 85 m pillars strictly inside [14.1,14.9]
            // and [-15.9,-15.1] must be re-collected and keep casting full 0.000 horizon shadows.
            {
                const float elev8 = 8.0f * 3.14159265f / 180.0f;
                const float sun8[3]{0.0f, std::sin(elev8), -std::cos(elev8)};
                std::vector<uint8_t> bytes;
                std::vector<luciora_terrain_section_desc> secs;
                std::vector<uint32_t> visGround;
                for (int32_t xi = 0; xi < 4; ++xi) {
                    const float x0 = -32.0f + float(xi) * 16.0f;
                    const auto qg = makeFlatQuad(x0, x0 + 16.0f, -28.0f, -12.0f, 0.0f);
                    luciora_terrain_section_desc sg{};
                    const uint32_t id = uint32_t(1 + xi);
                    CHECK(makeS9Section(bytes, id, {static_cast<int32_t>(x0), 0, -28}, {&qg, 1u}, sg));
                    secs.push_back(sg);
                    visGround.push_back(id);
                }
                const auto qPosPillar0 = makeFlatQuad(14.1f, 14.9f, -480.0f, -464.0f, 85.0f, 180u);
                const auto qPosPillar1 = makeFlatQuad(14.1f, 14.9f, -496.0f, -480.0f, 85.0f, 180u);
                const auto qPosAdj0 = makeFlatQuad(16.0f, 32.0f, -480.0f, -464.0f, 10.0f, 160u);
                const auto qPosAdj1 = makeFlatQuad(16.0f, 32.0f, -496.0f, -480.0f, 10.0f, 160u);
                const auto qNegPillar0 = makeFlatQuad(-15.9f, -15.1f, -480.0f, -464.0f, 85.0f, 180u);
                const auto qNegPillar1 = makeFlatQuad(-15.9f, -15.1f, -496.0f, -480.0f, 85.0f, 180u);
                const auto qNegAdj0 = makeFlatQuad(-14.0f, 2.0f, -480.0f, -464.0f, 10.0f, 160u);
                const auto qNegAdj1 = makeFlatQuad(-14.0f, 2.0f, -496.0f, -480.0f, 10.0f, 160u);
                luciora_terrain_section_desc sPP0{}, sPP1{}, sPA0{}, sPA1{}, sNP0{}, sNP1{}, sNA0{}, sNA1{};
                CHECK(makeS9Section(bytes, 10u, {14, 72, -480}, {&qPosPillar0, 1u}, sPP0));
                CHECK(makeS9Section(bytes, 11u, {14, 72, -496}, {&qPosPillar1, 1u}, sPP1));
                CHECK(makeS9Section(bytes, 12u, {16, 0, -480}, {&qPosAdj0, 1u}, sPA0));
                CHECK(makeS9Section(bytes, 13u, {16, 0, -496}, {&qPosAdj1, 1u}, sPA1));
                CHECK(makeS9Section(bytes, 20u, {-16, 72, -480}, {&qNegPillar0, 1u}, sNP0));
                CHECK(makeS9Section(bytes, 21u, {-16, 72, -496}, {&qNegPillar1, 1u}, sNP1));
                CHECK(makeS9Section(bytes, 22u, {-14, 0, -480}, {&qNegAdj0, 1u}, sNA0));
                CHECK(makeS9Section(bytes, 23u, {-14, 0, -496}, {&qNegAdj1, 1u}, sNA1));
                secs.insert(secs.end(), {sPP0, sPP1, sPA0, sPA1, sNP0, sNP1, sNA0, sNA1});

                auto pageBuf = makePageBuf(bytes);
                CHECK(pageBuf.Gpu);
                S9Context ctx{};
                std::vector<uint8_t> rg0, rg1;
                const std::array<float, 3> camPos{0.0f, 6.0f, 0.0f};
                CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                     makeS9SceneBytes(940u, {0, 0, 0}, {0.0f, 6.0f, 0.0f}, sun8, &pageBuf, secs, {}, visGround),
                                     true, true, rg0));
                const float posF0 = sampleWorldVis(rg0, camPos, 14.5f, 0.0f, -20.0f);
                const float negF0 = sampleWorldVis(rg0, camPos, -15.5f, 0.0f, -20.0f);
                CHECK(posF0 == 0.0f && negF0 == 0.0f);

                const uint32_t removeNeighbors[]{12u, 13u, 22u, 23u};
                CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                     makeS9SceneBytes(940u, {0, 0, 0}, {0.0f, 6.0f, 0.0f}, sun8, &pageBuf, {}, removeNeighbors, visGround),
                                     false, true, rg1));
                const float posF1 = sampleWorldVis(rg1, camPos, 14.5f, 0.0f, -20.0f);
                const float negF1 = sampleWorldVis(rg1, camPos, -15.5f, 0.0f, -20.0f);
                std::printf("world_depth_test: %s Suite9.4 L1-neighbor posF0=%.3f posF1=%.3f negF0=%.3f negF1=%.3f\n",
                            backendName, posF0, posF1, negF0, negF1);
                CHECK(ctx.Heightmap.WasUpdatedThisFrame() && ctx.Heightmap.LastUpdatedCells() > 0u);
                CHECK(posF1 == 0.0f && negF1 == 0.0f);
            }

            // 9.5: Distant LUCIORA_CUTOUT canopy partial transmittance (0.15 floor) vs LUCIORA_SOLID umbra,
            // plus graceful no-light standalone horizon resolve ([P2-1]).
            {
                const float elev8 = 8.0f * 3.14159265f / 180.0f;
                const float sun8[3]{0.0f, std::sin(elev8), -std::cos(elev8)};
                std::vector<uint8_t> bytes;
                std::vector<luciora_terrain_section_desc> secs;
                std::vector<uint32_t> visGround;
                for (int32_t xi = 0; xi < 4; ++xi) {
                    const float x0 = -32.0f + float(xi) * 16.0f;
                    const auto qg = makeFlatQuad(x0, x0 + 16.0f, -28.0f, -12.0f, 0.0f);
                    luciora_terrain_section_desc sg{};
                    const uint32_t id = uint32_t(1 + xi);
                    CHECK(makeS9Section(bytes, id, {static_cast<int32_t>(x0), 0, -28}, {&qg, 1u}, sg));
                    secs.push_back(sg);
                    visGround.push_back(id);
                }
                const auto qSolid0 = makeFlatQuad(-20.0f, -8.0f, -480.0f, -464.0f, 85.0f, 180u);
                const auto qSolid1 = makeFlatQuad(-20.0f, -8.0f, -496.0f, -480.0f, 85.0f, 180u);
                const auto qCanopy0 = makeFlatQuad(8.0f, 20.0f, -480.0f, -464.0f, 85.0f, 180u);
                const auto qCanopy1 = makeFlatQuad(8.0f, 20.0f, -496.0f, -480.0f, 85.0f, 180u);
                luciora_terrain_section_desc sS0{}, sS1{}, sC0{}, sC1{};
                CHECK(makeS9Section(bytes, 5u, {-20, 72, -480}, {&qSolid0, 1u}, sS0, LUCIORA_SOLID));
                CHECK(makeS9Section(bytes, 6u, {-20, 72, -496}, {&qSolid1, 1u}, sS1, LUCIORA_SOLID));
                CHECK(makeS9Section(bytes, 7u, {8, 72, -480}, {&qCanopy0, 1u}, sC0, LUCIORA_CUTOUT));
                CHECK(makeS9Section(bytes, 8u, {8, 72, -496}, {&qCanopy1, 1u}, sC1, LUCIORA_CUTOUT));
                secs.insert(secs.end(), {sS0, sS1, sC0, sC1});

                auto pageBuf = makePageBuf(bytes);
                CHECK(pageBuf.Gpu);
                S9Context ctx{};
                std::vector<uint8_t> rg;
                const std::array<float, 3> camPos{0.0f, 6.0f, 0.0f};
                CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                     makeS9SceneBytes(950u, {0, 0, 0}, {0.0f, 6.0f, 0.0f}, sun8, &pageBuf, secs, {}, visGround),
                                     true, true, rg));
                const float solidVis = sampleWorldVis(rg, camPos, -14.0f, 0.0f, -20.0f);
                const float canopyVis = sampleWorldVis(rg, camPos, 14.0f, 0.0f, -20.0f);
                std::printf("world_depth_test: %s Suite9.5 canopy solidVis=%.3f canopyVis=%.3f\n",
                            backendName, solidVis, canopyVis);
                CHECK(solidVis < 0.05f);
                CHECK(canopyVis > 0.10f && canopyVis < 0.25f);

                // [P2-1]: Night/no-light standalone ResolveScreenShadows returns true with empty handle.
                const float noLightDir[3]{0.0f, -1.0f, 0.0f};
                const auto nightBytes = makeS9SceneBytes(951u, {0, 0, 0}, {0.0f, 6.0f, 0.0f}, noLightDir, &pageBuf, secs, {}, visGround);
                struct NightState {
                    TestHarness* Harness{};
                    VisibleScene Scene;
                    WorldRenderer World{};
                    std::span<const radray::byte> SceneBytes;
                    TitanHeightmap Hmap;
                    TitanVsm Vsm;
                    bool Ok{};
                    bool EmptyMask{};
                } nst{h.get(), {}, {}, nightBytes, {}, {}, false, false};
                TestFramePipeline::RunParams rp{};
                rp.HookData = &nst;
                rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                    auto* st = static_cast<NightState*>(ud);
                    auto& luisa = st->Harness->Pipeline->Luisa();
                    if (!st->World.Capture(slot.GetMemoryResource(), st->SceneBytes, st->Scene, st->Harness->FakeOwner, luisa)) return false;
                    FrameTextureImports imports{graph, slot, luisa.Caps()};
                    WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};
                    CompiledWorldFrame frame{};
                    frame.Scene = &st->World;
                    TitanHeightmapOutputs hmapOut{};
                    if (!st->Hmap.Build(wg, frame, TitanHeightmapSettings{}, hmapOut) || !hmapOut.Active) return false;
                    st->Hmap.CommitState();
                    const auto dummy = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D,
                                                            .Width = kWidth,
                                                            .Height = kHeight,
                                                            .DepthOrArraySize = 1u,
                                                            .MipLevels = 1u,
                                                            .SampleCount = 1u,
                                                            .Format = radray::gpu::TextureFormat::RGBA16_UINT,
                                                            .Usage = radray::gpu::TextureUse::Resource});
                    const auto dummyDepth = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D,
                                                                 .Width = kWidth,
                                                                 .Height = kHeight,
                                                                 .DepthOrArraySize = 1u,
                                                                 .MipLevels = 1u,
                                                                 .SampleCount = 1u,
                                                                 .Format = radray::gpu::TextureFormat::D32_FLOAT,
                                                                 .Usage = radray::gpu::TextureUse::DepthStencilWrite | radray::gpu::TextureUse::Resource});
                    graph.AddClearDepthStencil(dummyDepth, {0.0f, 0u}, true, false);
                    TitanVsmOutputs emptyVsm{};
                    radray::RDGTextureHandle outMask{};
                    st->Ok = st->Vsm.ResolveScreenShadows(
                        wg, frame, emptyVsm, dummy, dummy, dummyDepth, dummy,
                        kWidth, kHeight, TitanShadowResolveSettings{}, outMask, hmapOut);
                    st->EmptyMask = !outMask.IsValid();
                    return st->Ok && st->EmptyMask;
                };
                h->Scheduler->BeginFrame();
                h->Pipeline->Active = &rp;
                const auto run = h->Scheduler->RunFrame();
                h->Scheduler->WaitIdle();
                h->Pipeline->Active = nullptr;
                CHECK(run != radray::FrameRunResult::DeviceLost && rp.Ok && nst.Ok && nst.EmptyMask);
            }
        }

        // ---------------------------------------------------------------------
        // Suite 10: [CP-6] CORTAO 2D-Hemisphere AO, BentNormal, Thin-Strip
        // Zero Halo, Slanted 70 deg Wall, Temporal Convergence/Reset, & GTSO
        // ---------------------------------------------------------------------
        {
            constexpr uint32_t kS10W = 256u;
            constexpr uint32_t kS10H = 256u;
            const uint64_t aoPitchAlign = std::lcm(uint64_t(4u), std::max<uint64_t>(4u, h->Pipeline->Luisa().Caps().TextureDataPitchAlignment));
            const uint32_t aoRowBytes = kS10W * 4u;  // RGBA8_UNORM
            const uint32_t aoPitch = static_cast<uint32_t>((uint64_t{aoRowBytes} + aoPitchAlign - 1u) / aoPitchAlign * aoPitchAlign);
            const uint64_t aoReadbackBytes = uint64_t{aoPitch} * kS10H;

            auto& device = h->DeviceCtx->GetDevice();
            auto rbAo = device
                            .CreateBuffer({.Size = aoReadbackBytes,
                                           .Memory = radray::gpu::MemoryType::HostReadBack,
                                           .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                            .Release();
            CHECK(rbAo);

            constexpr uint32_t kWhiteDim = 16u;
            std::vector<uint8_t> whitePixels(size_t{kWhiteDim} * kWhiteDim * 4u, 255u);
            luciora_gpu_texture whiteTex{};
            whiteTex.Owner = h->FakeOwner;
            whiteTex.Live = true;
            whiteTex.Desc = {
                .Dim = radray::gpu::TextureDimension::Dim2D,
                .Width = kWhiteDim,
                .Height = kWhiteDim,
                .ArrayLayers = 1u,
                .MipLevels = 1u,
                .Format = radray::gpu::TextureFormat::RGBA8_UNORM,
                .Usage = radray::gpu::TextureUse::Resource | radray::gpu::TextureUse::CopyDestination};
            whiteTex.Texture = radray::GpuTexture::Create(device, whiteTex.Desc).Release();
            CHECK(whiteTex.Texture);

            auto makeS10Section = [](std::vector<uint8_t>& heapBytes,
                                     uint32_t sectionId,
                                     std::array<int32_t, 3> origin,
                                     std::span<const QuadSpec> quads,
                                     luciora_terrain_section_desc& outSection) -> bool {
                const uint32_t faceCount = static_cast<uint32_t>(quads.size());
                const uint64_t rawBytes = uint64_t{faceCount} * (kVanillaRawHeaderBytes + kVanillaRawBakedQuadBytes);
                std::vector<uint8_t> raw(rawBytes, 0u);
                const uint32_t lm16 = uint32_t{0u} | (uint32_t{240u} << 8u);
                const uint32_t lm32 = lm16 | (lm16 << 16u);
                for (uint32_t i = 0u; i < faceCount; ++i) {
                    const auto& q = quads[i];
                    const size_t hBase = size_t{i} * kVanillaRawHeaderBytes;
                    WriteU32(raw, hBase + 0u, 7u | (7u << 8u) | (7u << 16u));
                    WriteU32(raw, hBase + 4u, uint32_t(q.Alpha) | (uint32_t(q.R) << 8u) | (uint32_t(q.G) << 16u) | (uint32_t(q.B) << 24u));
                    WriteU32(raw, hBase + 8u, 0xFFFFFFFFu);
                    WriteU32(raw, hBase + 12u, lm32);
                    WriteU32(raw, hBase + 16u, lm32);
                    WriteU32(raw, hBase + 20u, i);
                    const size_t qBase = size_t{faceCount} * kVanillaRawHeaderBytes + size_t{i} * kVanillaRawBakedQuadBytes;
                    for (uint32_t c = 0u; c < 4u; ++c) {
                        const size_t vBase = qBase + size_t{c} * 32u;
                        WriteF32(raw, vBase + 0u, q.Pos[c][0] - float(origin[0]));
                        WriteF32(raw, vBase + 4u, q.Pos[c][1] - float(origin[1]));
                        WriteF32(raw, vBase + 8u, q.Pos[c][2] - float(origin[2]));
                        WriteF32(raw, vBase + 12u, q.Uv[c][0]);
                        WriteF32(raw, vBase + 16u, q.Uv[c][1]);
                        WriteU32(raw, vBase + 20u, 0xFFFFFFFFu);
                    }
                }
                while ((heapBytes.size() % 16u) != 0u) heapBytes.push_back(0u);
                const uint64_t byteOffset = heapBytes.size();
                uint64_t packedBytes = 0u;
                if (!MeasureTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, raw.size(), faceCount, packedBytes)) {
                    return false;
                }
                std::vector<uint8_t> packed(packedBytes, 0u);
                luciora_gpu_pack_terrain_result res{};
                if (!PackTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, LUCIORA_GPU_PACK_NONE,
                                      raw.data(), raw.size(), faceCount, packed.data(), packed.size(), res)) {
                    return false;
                }
                heapBytes.insert(heapBytes.end(), packed.begin(), packed.begin() + static_cast<ptrdiff_t>(res.packed_bytes));
                outSection = {};
                outSection.struct_size = sizeof(outSection);
                outSection.section_id = sectionId;
                outSection.origin[0] = origin[0];
                outSection.origin[1] = origin[1];
                outSection.origin[2] = origin[2];
                outSection.layer_count = 1u;
                auto& layer = outSection.layers[0];
                layer.struct_size = sizeof(layer);
                layer.heap_resource_id = 1u;
                layer.layer = LUCIORA_SOLID;
                layer.format = static_cast<luciora_terrain_format>(res.format);
                layer.face_count = faceCount;
                layer.index_count = faceCount * 6u;
                layer.byte_offset = byteOffset;
                layer.byte_size = res.packed_bytes;
                layer.face_texel_offset = static_cast<uint32_t>(byteOffset / 16u);
                layer.baked_texel_offset = static_cast<uint32_t>((byteOffset + uint64_t{faceCount} * (kTitanHotQuadBytes + kTitanColdQuadBytes)) / 16u);
                for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) layer.buckets[b] = res.buckets[b];
                for (int a = 0; a < 3; ++a) {
                    outSection.min_xyz[a] = res.bounds[a];
                    outSection.max_xyz[a] = res.bounds[a + 3];
                }
                return true;
            };

            auto makeS10PageBuf = [&](std::span<const uint8_t> bytes) {
                luciora_gpu_buffer buf{};
                buf.Owner = h->FakeOwner;
                buf.Live = true;
                buf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
                buf.Size = std::max<uint64_t>(256u, (bytes.size() + 15u) & ~uint64_t{15u});
                buf.Gpu = radray::GpuBuffer::Create(
                              device,
                              {.Size = buf.Size,
                               .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                              .Release();
                return buf;
            };

            auto makeS10SceneBytesPose = [&](uint64_t epoch,
                                             std::array<float, 3> camPos,
                                             float yawRad,
                                             std::array<float, 3> prevCamPos,
                                             float prevYawRad,
                                             uint32_t hasHistory,
                                             luciora_gpu_buffer* pageBufPtr,
                                             std::span<const luciora_terrain_section_desc> updates,
                                             std::span<const uint32_t> removed,
                                             std::span<const uint32_t> visibleIds) {
                auto makeYawMat = [](float yaw, float (&out)[16]) {
                    const float c = std::cos(yaw);
                    const float s = std::sin(yaw);
                    std::fill_n(out, 16u, 0.0f);
                    out[0] = c;
                    out[2] = s;
                    out[5] = 1.0f;
                    out[8] = -s;
                    out[10] = c;
                    out[15] = 1.0f;
                };
                luciora_world_view_desc view = MakeBaseView();
                view.camera_fraction[0] = camPos[0];
                view.camera_fraction[1] = camPos[1];
                view.camera_fraction[2] = camPos[2];
                makeYawMat(yawRad, view.view_rotation);
                makeYawMat(-yawRad, view.inv_view_rotation);

                WorldFrameContext ctx{};
                ctx.Block = &whiteTex;
                ctx.Lightmap = &h->LightTex;
                ctx.MainDepth = &h->DepthTex;
                ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                ctx.AtlasSamplerFormat = 0u;
                ctx.AtlasSampling = {0u, 1u, 0.0f, 1u};

                std::vector<radray::byte> corePayload;
                AppendPod(corePayload, view);
                Pad8(corePayload);
                AppendPod(corePayload, ctx);

                struct ResEntry {
                    uint64_t Id;
                    luciora_gpu_buffer* Buf;
                };
                std::vector<radray::byte> resPayload;
                AppendPod(resPayload, ResEntry{1u, pageBufPtr});

                const uint32_t updatedBytes = static_cast<uint32_t>(updates.size() * sizeof(luciora_terrain_section_desc));
                const uint32_t visibleBytes = static_cast<uint32_t>(visibleIds.size() * sizeof(uint32_t));
                const uint32_t removedBytes = static_cast<uint32_t>(removed.size() * sizeof(uint32_t));
                const uint32_t zero = 0u;
                std::vector<radray::byte> deltaPayload;
                AppendPod(deltaPayload, updatedBytes);
                AppendPod(deltaPayload, visibleBytes);
                AppendPod(deltaPayload, removedBytes);
                AppendPod(deltaPayload, zero);
                if (updatedBytes) AppendBytes(deltaPayload, updates.data(), updatedBytes);
                if (visibleBytes) AppendBytes(deltaPayload, visibleIds.data(), visibleBytes);
                if (removedBytes) AppendBytes(deltaPayload, removed.data(), removedBytes);

                luciora_environment_desc envDesc{};
                envDesc.struct_size = sizeof(envDesc);
                envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                envDesc.sun_direction[1] = 1.0f;
                std::copy_n(view.projection, 16u, envDesc.unjittered_projection);
                std::copy_n(view.projection, 16u, envDesc.prev_unjittered_projection);
                makeYawMat(prevYawRad, envDesc.prev_view_rotation);
                envDesc.prev_camera_delta[0] = prevCamPos[0] - camPos[0];
                envDesc.prev_camera_delta[1] = prevCamPos[1] - camPos[1];
                envDesc.prev_camera_delta[2] = prevCamPos[2] - camPos[2];
                envDesc.has_temporal_history = hasHistory;
                std::vector<radray::byte> envPayload;
                AppendPod(envPayload, envDesc);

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
                appendChunk(4u, envPayload);

                struct SceneEnvelope {
                    uint32_t Op, TotalSize;
                    uint64_t Epoch;
                    uint32_t Options, ChunkCount;
                    int64_t Now, Fade;
                } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, 0u, 4u, 1000, 0};
                std::vector<radray::byte> out;
                AppendPod(out, env);
                out.insert(out.end(), sceneBody.begin(), sceneBody.end());
                return out;
            };

            auto makeS10SceneBytes = [&](uint64_t epoch,
                                         std::array<float, 3> camPos,
                                         uint32_t hasHistory,
                                         luciora_gpu_buffer* pageBufPtr,
                                         std::span<const luciora_terrain_section_desc> updates,
                                         std::span<const uint32_t> removed,
                                         std::span<const uint32_t> visibleIds) {
                return makeS10SceneBytesPose(epoch, camPos, 0.0f, camPos, 0.0f, hasHistory, pageBufPtr, updates, removed, visibleIds);
            };

            struct S10AoContext {
                TitanAo Ao;
                VisibleScene Scene;
                radray::IntrusivePtr<radray::GpuBuffer> IdxResident;
                uint64_t IdxUploaded{};
            };

            auto runCortaoStep = [&](S10AoContext& ctxObj,
                                     std::span<const uint8_t> pageBytes,
                                     luciora_gpu_buffer* pageBufPtr,
                                     const std::vector<radray::byte>& sceneBytes,
                                     bool uploadPage,
                                     uint32_t sampleCount,
                                     std::vector<uint8_t>& outRgba,
                                     uint32_t vpW = kS10W,
                                     uint32_t vpH = kS10H) -> bool {
                const uint32_t vpRowBytes = vpW * 4u;
                const uint32_t vpPitch = static_cast<uint32_t>((uint64_t{vpRowBytes} + aoPitchAlign - 1u) / aoPitchAlign * aoPitchAlign);
                const uint64_t vpReadbackBytes = uint64_t{vpPitch} * vpH;
                struct S10State {
                    TestHarness* Harness{};
                    S10AoContext* Ctx{};
                    WorldRenderer World{};
                    std::span<const uint8_t> PageBytes;
                    std::span<const uint8_t> WhitePixels;
                    std::span<const radray::byte> SceneBytes;
                    luciora_gpu_buffer* PageBuf{};
                    luciora_gpu_texture* WhiteTex{};
                    bool UploadPage{};
                    uint32_t SampleCount{};
                    uint32_t VpW{};
                    uint32_t VpH{};
                    radray::gpu::Buffer* RbAo{};
                } state{
                    h.get(), &ctxObj, {}, pageBytes, whitePixels, sceneBytes, pageBufPtr, &whiteTex, uploadPage, sampleCount, vpW, vpH, rbAo.get()};

                TestFramePipeline::RunParams rp{};
                rp.HookData = &state;
                rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                    auto* st = static_cast<S10State*>(ud);
                    auto& memory = slot.GetMemoryResource();
                    auto& luisa = st->Harness->Pipeline->Luisa();
                    auto& dev = st->Harness->DeviceCtx->GetDevice();

                    FrameTextureImports imports{graph, slot, luisa.Caps()};
                    const auto pageHandle = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                    if (st->UploadPage) {
                        graph.UploadBuffer(pageHandle, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));
                        graph.MarkOutput(pageHandle);
                    }
                    const auto texHandle = imports.Import(st->WhiteTex, true);
                    graph.UploadTexture(texHandle, {0u, 0u, 0u, 0u, kWhiteDim, kWhiteDim},
                                        radray::RDGTextureUploadSource::BorrowedBytes(std::as_bytes(st->WhitePixels)));
                    graph.MarkOutput(texHandle);

                    auto& world = st->World;
                    if (!world.Capture(memory, st->SceneBytes, st->Ctx->Scene, st->Harness->FakeOwner, luisa)) return false;
                    world.RequireQuads(64u);
                    if (!world.ImportIndices(graph, dev, st->Ctx->IdxResident, st->Ctx->IdxUploaded)) return false;
                    if (!world.UploadBindless(graph)) return false;

                    std::pmr::vector<VisibleLayer> visLayers(&memory);
                    for (const auto& l : world.Layers()) visLayers.push_back(l);
                    std::pmr::vector<shaders::TitanClusterInstanceData> visClusters(&memory);
                    if (!world.PackResidentClusters(memory, visLayers, false, visClusters) || visClusters.empty()) return false;
                    auto visArray = FrameArray<shaders::TitanClusterInstanceData>(memory, visClusters.size());
                    for (size_t i = 0u; i < visClusters.size(); ++i) {
                        visArray[i] = visClusters[i];
                        visArray[i].ClusterIdPlusOne = static_cast<uint32_t>(i + 1u);
                    }
                    const auto clusterBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = visArray.size_bytes(),
                         .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                         .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                        radray::RDGUploadSource::BorrowedBytes(std::as_bytes(visArray)));

                    using radray::gpu::TextureDimension;
                    using radray::gpu::TextureFormat;
                    using radray::gpu::TextureUse;
                    const auto kSurf = TextureUse::RenderTarget | TextureUse::Resource | TextureUse::UnorderedAccess;
                    const auto makeTex = [&](uint32_t w, uint32_t hh, TextureFormat fmt, radray::gpu::TextureUses u) {
                        return graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                    .Width = w,
                                                    .Height = hh,
                                                    .DepthOrArraySize = 1u,
                                                    .MipLevels = 1u,
                                                    .SampleCount = 1u,
                                                    .Format = fmt,
                                                    .Usage = u});
                    };
                    const auto visBuffer = makeTex(st->VpW, st->VpH, TextureFormat::R32_UINT, kSurf);
                    const auto gbufferA = makeTex(st->VpW, st->VpH, TextureFormat::RGBA8_UNORM, kSurf);
                    const auto gbufferB = makeTex(st->VpW, st->VpH, TextureFormat::RGBA16_UINT, kSurf);
                    const auto gbufferC = makeTex(st->VpW, st->VpH, TextureFormat::RGBA16_UINT, kSurf);
                    const auto velocity = makeTex(st->VpW, st->VpH, TextureFormat::RG16_FLOAT, kSurf);
                    const auto reactive = makeTex(st->VpW, st->VpH, TextureFormat::R8_UNORM, kSurf);
                    const auto mainDepth = makeTex(st->VpW, st->VpH, TextureFormat::D32_FLOAT, TextureUse::DepthStencilWrite | TextureUse::Resource);
                    graph.AddClearColor(visBuffer, {}, radray::RDGAttachmentSlice{0, 0, 1});
                    graph.AddClearColor(gbufferA, {}, radray::RDGAttachmentSlice{0, 0, 1});
                    graph.AddClearColor(gbufferB, {}, radray::RDGAttachmentSlice{0, 0, 1});
                    graph.AddClearColor(gbufferC, {}, radray::RDGAttachmentSlice{0, 0, 1});
                    graph.AddClearColor(velocity, {}, radray::RDGAttachmentSlice{0, 0, 1});
                    graph.AddClearDepthStencil(mainDepth, {0.0f, 0u}, true, false);

                    luciora_material_desc defMat{};
                    defMat.struct_size = sizeof(defMat);
                    defMat.roughness = 0.85f;
                    defMat.reflectance = 0.5f;
                    alignas(16) std::array<uint8_t, 64> matBytes{};
                    std::memcpy(matBytes.data(), &defMat, sizeof(defMat));
                    const auto matBuf = graph.CreateDynamicBuffer(
                        {.MaxSize = matBytes.size(),
                         .Usage = radray::gpu::BufferUse::Resource,
                         .Alignment = sizeof(shaders::TitanMaterialWord)},
                        radray::RDGUploadSource::Generated(
                            matBytes.size(), matBytes,
                            +[](const std::array<uint8_t, 64>& v, radray::RDGUploadWriteContext& c) noexcept {
                                std::memcpy(c.Bytes.data(), v.data(), v.size());
                                return true;
                            }));

                    auto visProg = luisa.Acquire(shaders::TitanVisBufferSolidShaderDesc());
                    auto resolveProg = luisa.Acquire(shaders::TitanVisBufferResolveShaderDesc(0u));
                    if (!visProg || !resolveProg) return false;

                    {
                        const auto& view = world.View();
                        shaders::TitanVisBufferParams vp{};
                        std::copy_n(view.projection, 16u, vp.Projection);
                        std::copy_n(view.view_rotation, 16u, vp.Rotation);
                        std::copy_n(view.camera_block, 3u, vp.Camera);
                        std::copy_n(view.camera_fraction, 3u, vp.Fraction);
                        const auto globals = AllocateLuisaGlobalBuffer(graph, *visProg.Object(), 1u);
                        struct VisPassData {
                            WorldRenderer* World;
                            LuisaRasterProgram<shaders::TitanVisBufferSolidSignature> Prog;
                            LuisaGlobalAllocation Globals;
                            radray::RDGBufferHandle Clusters;
                            radray::RDGBufferHandle Indices;
                            uint32_t Count;
                            uint32_t VpW;
                            uint32_t VpH;
                            shaders::TitanVisBufferParams Params;
                            radray::gpu::GraphicsPipelineState* Pso{};
                            LuisaPreparedBinding Prepared{};
                            radray::gpu::IndexBufferView IndexView{};
                            radray::gpu::VertexBufferBinding Vbv{};
                        };
                        auto pass = graph.AddRasterPass(
                            "Suite10.VisBuffer",
                            VisPassData{&world, visProg, globals, clusterBuf, world.Indices(), static_cast<uint32_t>(visArray.size()), st->VpW, st->VpH, vp},
                            +[](radray::RDGRasterPassBuilder& b, VisPassData& d) {
                                b.ReadBuffer(d.Clusters, radray::gpu::BufferSyncState::Vertex());
                                b.ReadBuffer(d.Indices, radray::gpu::BufferSyncState::Index());
                                if (d.World->BindlessSlotTable().IsValid()) b.ReadBuffer(d.World->BindlessSlotTable(), radray::gpu::BufferSyncState::ShaderRead());
                                if (d.World->BindlessBufferMeta().IsValid()) b.ReadBuffer(d.World->BindlessBufferMeta(), radray::gpu::BufferSyncState::ShaderRead());
                                for (const auto& ph : d.World->TerrainPageHandles()) b.ReadBuffer(ph, radray::gpu::BufferSyncState::ShaderRead());
                                if (d.Globals.IsValid()) b.ReadBuffer(d.Globals.Buffer, radray::gpu::BufferSyncState::ShaderRead());
                            },
                            +[](const VisPassData& d, radray::RDGRasterPassContext& c) noexcept {
                                auto& enc = c.GetEncoder();
                                enc.SetViewport({0.0f, 0.0f, float(d.VpW), float(d.VpH), 0.0f, 1.0f});
                                enc.SetScissor({0, 0, d.VpW, d.VpH});
                                enc.BindGraphicsPipelineState(d.Pso);
                                if (!BindPreparedLuisa(enc, d.Prepared)) return false;
                                enc.BindIndexBuffer(d.IndexView);
                                enc.BindVertexBuffers({&d.Vbv, 1u});
                                enc.DrawIndexed(6u, d.Count, 0u, 0, 0u);
                                return enc.IsValid();
                            },
                            +[](VisPassData& d, radray::RDGPrepareContext& c) noexcept {
                                LuisaGraphicsKey key{};
                                key.Primitive.Cull = radray::gpu::CullMode::None;
                                key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(TextureFormat::R32_UINT));
                                key.DepthStencil = radray::gpu::DepthStencilState{
                                    .Format = TextureFormat::D32_FLOAT,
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
                                d.IndexView = FrameIndexView(c.ResolveBuffer(d.Indices));
                                d.Vbv = {0u, FrameVertexView(c.ResolveBuffer(d.Clusters))};
                                return true;
                            });
                        pass.SetRenderArea({0, 0, st->VpW, st->VpH});
                        pass.WriteColor(0u, visBuffer, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
                        pass.SetDepthStencil(mainDepth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                             radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                                             radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0.0f, 0u});
                    }

                    const auto& view = world.View();
                    shaders::TitanVisResolveParams rp{};
                    std::copy_n(view.projection, 16u, rp.Projection);
                    std::copy_n(view.view_rotation, 16u, rp.ViewRotation);
                    std::copy_n(view.projection, 16u, rp.UnjitteredProjection);
                    std::copy_n(view.projection, 16u, rp.PrevUnjitteredProjection);
                    std::copy_n(view.view_rotation, 16u, rp.PrevViewRotation);
                    if (world.HasEnvironment()) {
                        const auto& env = world.Environment();
                        std::copy_n(env.unjittered_projection, 16u, rp.UnjitteredProjection);
                        std::copy_n(env.prev_unjittered_projection, 16u, rp.PrevUnjitteredProjection);
                        std::copy_n(env.prev_view_rotation, 16u, rp.PrevViewRotation);
                        std::copy_n(env.prev_camera_delta, 3u, rp.PrevCameraDelta);
                        rp.HasTemporalHistory = env.has_temporal_history;
                    }
                    std::copy_n(view.camera_block, 3u, rp.CameraBlock);
                    std::copy_n(view.camera_fraction, 3u, rp.CameraFraction);
                    rp.ScreenWidth = st->VpW;
                    rp.ScreenHeight = st->VpH;
                    rp.MaterialCount = 1u;
                    rp.AtlasPixelSize[0] = 1.0f / float(kWhiteDim);
                    rp.AtlasPixelSize[1] = 1.0f / float(kWhiteDim);
                    const LuisaBindlessInput pagesInput{
                        .SlotTable = world.BindlessSlotTable(),
                        .BufferMetadata = world.BindlessBufferMeta(),
                        .SlotCount = world.TerrainPageCount(),
                        .Buffers = world.TerrainPageHandles()};
                    if (!AddLuisaComputePass(
                            graph, "Suite10.VisResolve",
                            BindLuisaArgs(resolveProg, rp,
                                          LuisaTextureInput{.Texture = visBuffer},
                                          pagesInput,
                                          LuisaBufferInput{.Buffer = clusterBuf},
                                          LuisaBufferInput{.Buffer = matBuf},
                                          LuisaTextureInput{.Texture = texHandle},
                                          LuisaTextureInput{.Texture = texHandle},
                                          LuisaTextureInput{.Texture = texHandle},
                                          LuisaTextureInput{.Texture = gbufferA},
                                          LuisaTextureInput{.Texture = gbufferB},
                                          LuisaTextureInput{.Texture = gbufferC},
                                          LuisaTextureInput{.Texture = velocity},
                                          LuisaTextureInput{.Texture = reactive}),
                            st->VpW, st->VpH, 1u)) {
                        return false;
                    }

                    WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};
                    CompiledWorldFrame frame{};
                    frame.Scene = &world;
                    TitanAoOutputs aoOut{};
                    if (!st->Ctx->Ao.Build(
                            wg, frame, gbufferB, gbufferC, mainDepth, velocity,
                            st->VpW, st->VpH,
                            TitanAoSettings{.SampleCount = st->SampleCount, .RadiusM = 2.5f, .AllowReadback = true},
                            aoOut)) {
                        return false;
                    }
                    if (!aoOut.Active || !aoOut.Cortao.IsValid()) return false;
                    st->Ctx->Ao.CommitState();

                    const auto dst = graph.ImportBuffer(st->RbAo, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                    struct Cpy {
                        radray::RDGTextureHandle Src;
                        radray::RDGBufferHandle Dst;
                        radray::gpu::Texture* Image{};
                    };
                    auto cp = graph.AddCopyPass(
                        "Suite10.CopyAo",
                        Cpy{aoOut.Cortao, dst},
                        +[](const Cpy& d, radray::RDGCopyPassContext& c) noexcept {
                            const auto t = c.ResolveBuffer(d.Dst);
                            auto& cmd = c.GetCommandBuffer();
                            cmd.CopyTextureToBuffer(t.Buffer.Get(), t.Offset, d.Image,
                                                    {0u, 1u, 0u, 1u, radray::gpu::TextureAspect::Color});
                            return cmd.IsValid();
                        },
                        +[](Cpy& d, radray::RDGPrepareContext& c) noexcept {
                            d.Image = &c.Resolve(d.Src);
                            return true;
                        });
                    cp.ReadTexture(aoOut.Cortao, {0u, 1u, 0u, 1u}).WriteBuffer(dst);
                    graph.MarkOutput(dst);
                    return true;
                };

                h->Scheduler->BeginFrame();
                h->Pipeline->Active = &rp;
                const auto run = h->Scheduler->RunFrame();
                h->Scheduler->WaitIdle();
                h->Pipeline->Active = nullptr;
                if (run == radray::FrameRunResult::DeviceLost || !rp.Ok) return false;
                if (!rbAo->InvalidateMappedRange({0u, vpReadbackBytes})) return false;
                outRgba.assign(size_t{vpW} * vpH * 4u, 0u);
                const auto* src = static_cast<const uint8_t*>(rbAo->GetMappedData().Get());
                for (uint32_t y = 0u; y < vpH; ++y) {
                    std::memcpy(outRgba.data() + size_t{y} * vpRowBytes,
                                src + size_t{y} * vpPitch,
                                vpRowBytes);
                }
                return true;
            };

            auto decodeAoPixel = [&](const std::vector<uint8_t>& rgba, uint32_t px, uint32_t py,
                                     float& outAo, float& outConf, std::array<float, 3>& outBent) {
                const size_t idx = (size_t{py} * kS10W + px) * 4u;
                const float ex = (float(rgba[idx + 0u]) / 255.0f) * 2.0f - 1.0f;
                const float ey = (float(rgba[idx + 1u]) / 255.0f) * 2.0f - 1.0f;
                outAo = float(rgba[idx + 2u]) / 255.0f;
                outConf = float(rgba[idx + 3u]) / 255.0f;
                float vz = 1.0f - std::abs(ex) - std::abs(ey);
                const float t = std::max(-vz, 0.0f);
                const float vx = ex + (ex >= 0.0f ? -t : t);
                const float vy = ey + (ey >= 0.0f ? -t : t);
                const float invLen = 1.0f / std::max(std::sqrt(vx * vx + vy * vy + vz * vz), 1e-6f);
                outBent = {vx * invLen, vy * invLen, vz * invLen};
            };

            // 10.1: 90 deg orthogonal corner AO & 45 deg 3D BentNormal accuracy.
            {
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secFloor{}, secWall{};
                const QuadSpec qFloor{
                    .Pos = {{{0.0f, 0.0f, -2.0f}, {8.0f, 0.0f, -2.0f}, {8.0f, 0.0f, -8.0f}, {0.0f, 0.0f, -8.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qWall{
                    .Pos = {{{0.0f, 0.0f, -2.0f}, {0.0f, 0.0f, -8.0f}, {0.0f, 4.0f, -8.0f}, {0.0f, 4.0f, -2.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                CHECK(makeS10Section(bytes, 1u, {0, 0, -8}, {&qFloor, 1u}, secFloor));
                CHECK(makeS10Section(bytes, 2u, {0, 0, -8}, {&qWall, 1u}, secWall));
                auto pageBuf = makeS10PageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc secs[]{secFloor, secWall};
                const uint32_t vis[]{1u, 2u};
                const auto sceneBytes = makeS10SceneBytes(1010u, {1.5f, 1.8f, 0.0f}, 0u, &pageBuf, secs, {}, vis);

                S10AoContext ctx{};
                std::vector<uint8_t> rgba;
                CHECK(runCortaoStep(ctx, bytes, &pageBuf, sceneBytes, true, 12u, rgba));

                auto pxAt = [](float wx, float wy, float wz) -> std::pair<uint32_t, uint32_t> {
                    const float d = -wz;
                    const float ndcX = (wx - 1.5f) / d;
                    const float ndcY = (wy - 1.8f) / d;
                    return {
                        static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kS10W), 0.0f, float(kS10W - 1u))),
                        static_cast<uint32_t>(std::clamp((ndcY * 0.5f + 0.5f) * float(kS10H), 0.0f, float(kS10H - 1u)))};
                };
                const auto [openX, openY] = pxAt(4.2f, 0.0f, -5.0f);
                const auto [creaseX, creaseY] = pxAt(0.15f, 0.0f, -5.0f);
                float openAo = 0.0f, openConf = 0.0f, creaseAo = 0.0f, creaseConf = 0.0f;
                std::array<float, 3> openBent{}, creaseBent{};
                decodeAoPixel(rgba, openX, openY, openAo, openConf, openBent);
                decodeAoPixel(rgba, creaseX, creaseY, creaseAo, creaseConf, creaseBent);
                const float invSqrt2 = 0.70710678f;
                const float bisectorDot = creaseBent[0] * invSqrt2 + creaseBent[1] * invSqrt2;
                std::printf("world_depth_test: %s Suite10.1 corner openAo=%.3f creaseAo=%.3f bent=(%.3f,%.3f,%.3f) bisDot=%.3f\n",
                            backendName, openAo, creaseAo, creaseBent[0], creaseBent[1], creaseBent[2], bisectorDot);
                CHECK(openAo > 0.96f);
                CHECK(creaseAo < 0.72f);
                CHECK(bisectorDot > 0.92f);
                CHECK(creaseBent[0] > 0.35f);
            }

            // 10.2: 1-pixel thin vertical strip zero background halo.
            {
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secWall{}, secStrip{};
                const QuadSpec qWall{
                    .Pos = {{{-6.0f, -2.0f, -8.0f}, {6.0f, -2.0f, -8.0f}, {6.0f, 6.0f, -8.0f}, {-6.0f, 6.0f, -8.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qStrip{
                    .Pos = {{{-0.025f, -1.0f, -6.5f}, {0.025f, -1.0f, -6.5f}, {0.025f, 5.0f, -6.5f}, {-0.025f, 5.0f, -6.5f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                CHECK(makeS10Section(bytes, 1u, {-6, -2, -8}, {&qWall, 1u}, secWall));
                CHECK(makeS10Section(bytes, 2u, {-1, -1, -7}, {&qStrip, 1u}, secStrip));
                auto pageBuf = makeS10PageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc secs[]{secWall, secStrip};
                const uint32_t visBase[]{1u};
                const uint32_t visStrip[]{1u, 2u};
                const auto baseBytes = makeS10SceneBytes(1020u, {0.0f, 1.5f, 0.0f}, 0u, &pageBuf, secs, {}, visBase);
                const auto stripBytes = makeS10SceneBytes(1021u, {0.0f, 1.5f, 0.0f}, 0u, &pageBuf, secs, {}, visStrip);

                S10AoContext ctxBase{}, ctxStrip{};
                std::vector<uint8_t> rgbaBase, rgbaStrip;
                CHECK(runCortaoStep(ctxBase, bytes, &pageBuf, baseBytes, true, 12u, rgbaBase));
                CHECK(runCortaoStep(ctxStrip, bytes, &pageBuf, stripBytes, false, 12u, rgbaStrip));

                float baseSum = 0.0f, stripSum = 0.0f;
                uint32_t count = 0u;
                for (int32_t side = -1; side <= 1; side += 2) {
                    for (uint32_t off = 4u; off <= 16u; ++off) {
                        const uint32_t px = static_cast<uint32_t>(128 + side * static_cast<int32_t>(off));
                        float bAo = 0.0f, bC = 0.0f, sAo = 0.0f, sC = 0.0f;
                        std::array<float, 3> bN{}, sN{};
                        decodeAoPixel(rgbaBase, px, 128u, bAo, bC, bN);
                        decodeAoPixel(rgbaStrip, px, 128u, sAo, sC, sN);
                        baseSum += bAo;
                        stripSum += sAo;
                        ++count;
                    }
                }
                const float baseMean = baseSum / float(count);
                const float stripMean = stripSum / float(count);
                std::printf("world_depth_test: %s Suite10.2 thin-strip baseMean=%.3f stripMean=%.3f drop=%.3f\n",
                            backendName, baseMean, stripMean, baseMean - stripMean);
                CHECK(stripMean > 0.94f);
                CHECK((baseMean - stripMean) < 0.05f);
            }

            // 10.3: Slanted 70 deg grazing wall view consistency.
            {
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secSlant{};
                const float tx = 0.34202014f;
                const float tz = -0.93969262f;
                const float halfSpan = 2.6f;
                const QuadSpec qSlant{
                    .Pos = {{{-halfSpan * tx, -2.0f, -5.0f - halfSpan * tz},
                             {halfSpan * tx, -2.0f, -5.0f + halfSpan * tz},
                             {halfSpan * tx, 5.0f, -5.0f + halfSpan * tz},
                             {-halfSpan * tx, 5.0f, -5.0f - halfSpan * tz}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                CHECK(makeS10Section(bytes, 1u, {-2, -2, -8}, {&qSlant, 1u}, secSlant));
                auto pageBuf = makeS10PageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc secs[]{secSlant};
                const uint32_t vis[]{1u};
                const auto sceneBytes = makeS10SceneBytes(1030u, {0.0f, 1.5f, 0.0f}, 0u, &pageBuf, secs, {}, vis);

                S10AoContext ctx{};
                std::vector<uint8_t> rgba;
                CHECK(runCortaoStep(ctx, bytes, &pageBuf, sceneBytes, true, 12u, rgba));

                float minAo = 1.0f;
                uint32_t validCount = 0u;
                for (uint32_t py = 108u; py <= 148u; ++py) {
                    for (uint32_t px = 114u; px <= 142u; ++px) {
                        float ao = 0.0f, conf = 0.0f;
                        std::array<float, 3> bent{};
                        decodeAoPixel(rgba, px, py, ao, conf, bent);
                        if (conf > 0.01f) {
                            minAo = std::min(minAo, ao);
                            ++validCount;
                        }
                    }
                }
                std::printf("world_depth_test: %s Suite10.3 grazing-70deg minAo=%.3f samples=%u\n",
                            backendName, minAo, validCount);
                CHECK(validCount > 500u);
                CHECK(minAo > 0.93f);
            }

            // 10.4A: 8-frame temporal convergence & has_temporal_history=0 reset.
            {
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secBack{}, secSide{};
                const QuadSpec qBack{
                    .Pos = {{{0.0f, -2.0f, -6.0f}, {8.0f, -2.0f, -6.0f}, {8.0f, 6.0f, -6.0f}, {0.0f, 6.0f, -6.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qSide{
                    .Pos = {{{0.0f, -2.0f, -2.0f}, {0.0f, -2.0f, -6.0f}, {0.0f, 6.0f, -6.0f}, {0.0f, 6.0f, -2.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                CHECK(makeS10Section(bytes, 1u, {0, -2, -6}, {&qBack, 1u}, secBack));
                CHECK(makeS10Section(bytes, 2u, {0, -2, -6}, {&qSide, 1u}, secSide));
                auto pageBuf = makeS10PageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc secs[]{secBack, secSide};
                const uint32_t visBoth[]{1u, 2u};
                const uint32_t visBackOnly[]{1u};

                // Constant-distance line x = 0.25 m on the z = -6.0 back wall (camera x = 1.5, y = 1.5, z = 0).
                const float ndcLineX = (0.25f - 1.5f) / 6.0f;
                const uint32_t linePx = static_cast<uint32_t>(std::clamp((ndcLineX * 0.5f + 0.5f) * float(kS10W), 0.0f, float(kS10W - 1u)));
                auto measureLine = [&](const std::vector<uint8_t>& rgba, float& outMean, float& outStd, float& outConf) {
                    float sum = 0.0f, confSum = 0.0f;
                    constexpr uint32_t kY0 = 96u, kY1 = 160u;
                    constexpr uint32_t kN = kY1 - kY0 + 1u;
                    for (uint32_t py = kY0; py <= kY1; ++py) {
                        float ao = 0.0f, c = 0.0f;
                        std::array<float, 3> b{};
                        decodeAoPixel(rgba, linePx, py, ao, c, b);
                        sum += ao;
                        confSum += c;
                    }
                    outMean = sum / float(kN);
                    outConf = confSum / float(kN);
                    float var = 0.0f;
                    for (uint32_t py = kY0; py <= kY1; ++py) {
                        float ao = 0.0f, c = 0.0f;
                        std::array<float, 3> b{};
                        decodeAoPixel(rgba, linePx, py, ao, c, b);
                        const float d = ao - outMean;
                        var += d * d;
                    }
                    outStd = std::sqrt(var / float(kN));
                };

                S10AoContext ctx{};
                std::vector<uint8_t> rgbaF1, rgbaF8, rgbaReset;
                float mean1 = 0.0f, std1 = 0.0f, conf1 = 0.0f;
                float mean8 = 0.0f, std8 = 0.0f, conf8 = 0.0f;
                float meanR = 0.0f, stdR = 0.0f, confR = 0.0f;
                for (uint32_t f = 0u; f < 8u; ++f) {
                    const auto sb = makeS10SceneBytes(1040u, {1.5f, 1.5f, 0.0f}, 1u, &pageBuf,
                                                      (f == 0u) ? std::span<const luciora_terrain_section_desc>(secs) : std::span<const luciora_terrain_section_desc>{},
                                                      {}, visBoth);
                    std::vector<uint8_t> tmp;
                    CHECK(runCortaoStep(ctx, bytes, &pageBuf, sb, f == 0u, 12u, tmp));
                    if (f == 0u) rgbaF1 = std::move(tmp);
                    if (f == 7u) rgbaF8 = std::move(tmp);
                }
                measureLine(rgbaF1, mean1, std1, conf1);
                measureLine(rgbaF8, mean8, std8, conf8);

                // Frame 9: remove side wall + set has_temporal_history = 0 -> immediate reset, zero ghosting.
                const auto resetBytes = makeS10SceneBytes(1040u, {1.5f, 1.5f, 0.0f}, 0u, &pageBuf, {}, {}, visBackOnly);
                CHECK(runCortaoStep(ctx, bytes, &pageBuf, resetBytes, false, 12u, rgbaReset));
                measureLine(rgbaReset, meanR, stdR, confR);

                std::printf("world_depth_test: %s Suite10.4A temporal f1(mean=%.3f,std=%.4f,c=%.3f) f8(mean=%.3f,std=%.4f,c=%.3f) reset(mean=%.3f,c=%.3f)\n",
                            backendName, mean1, std1, conf1, mean8, std8, conf8, meanR, confR);
                CHECK(mean8 < 0.78f);
                CHECK(std8 < std1);
                CHECK(conf8 > 0.60f);
                CHECK(confR < 0.15f);
                CHECK(meanR > 0.94f);
            }

            // 10.4B: End-to-end TitanWorldPipeline::SetupGraph GTSO specular anti-leaking
            // on a pure metallic low-roughness (metallic=1.0, roughness=0.12) reflector (kD == 0).
            {
                {
                    TitanWorldPipeline probePipe;
                    CHECK(!probePipe.Configure(R"({"aoQuality":"off"})"));
                    CHECK(!probePipe.Configure(R"({"ao":"invalid"})"));
                    CHECK(!probePipe.Configure(R"({"aoRadius":0.1})"));
                    CHECK(!probePipe.Configure(R"({"aoRadius":12.0})"));
                }
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secFloor{}, secCornerSide{}, secCornerBack{}, secShade{};
                const QuadSpec qFloor{
                    .Pos = {{{-10.0f, 0.0f, -2.0f}, {10.0f, 0.0f, -2.0f}, {10.0f, 0.0f, -10.0f}, {-10.0f, 0.0f, -10.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 200u,
                    .G = 210u,
                    .B = 225u,
                    .Alpha = 255u};
                const QuadSpec qCornerSide{
                    .Pos = {{{-2.0f, 0.0f, -2.0f}, {-2.0f, 0.0f, -6.0f}, {-2.0f, 5.0f, -6.0f}, {-2.0f, 5.0f, -2.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 180u,
                    .G = 180u,
                    .B = 180u,
                    .Alpha = 255u};
                const QuadSpec qCornerBack{
                    .Pos = {{{-6.0f, 0.0f, -5.0f}, {-1.2f, 0.0f, -5.0f}, {-1.2f, 5.0f, -5.0f}, {-6.0f, 5.0f, -5.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 180u,
                    .G = 180u,
                    .B = 180u,
                    .Alpha = 255u};
                // Wide blocker behind camera blocks direct sun on both corner floor and open floor.
                const QuadSpec qShade{
                    .Pos = {{{16.0f, 0.0f, 3.0f}, {-16.0f, 0.0f, 3.0f}, {-16.0f, 12.0f, 3.0f}, {16.0f, 12.0f, 3.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 128u,
                    .G = 128u,
                    .B = 128u,
                    .Alpha = 255u};
                CHECK(makeS10Section(bytes, 1u, {-10, 0, -10}, {&qFloor, 1u}, secFloor));
                CHECK(makeS10Section(bytes, 2u, {-2, 0, -6}, {&qCornerSide, 1u}, secCornerSide));
                CHECK(makeS10Section(bytes, 3u, {-6, 0, -5}, {&qCornerBack, 1u}, secCornerBack));
                CHECK(makeS10Section(bytes, 4u, {-16, 0, 3}, {&qShade, 1u}, secShade));

                luciora_material_desc glossyMat{};
                glossyMat.struct_size = sizeof(glossyMat);
                glossyMat.roughness = 0.12f;
                glossyMat.metallic = 1.0f;
                glossyMat.reflectance = 0.5f;
                std::vector<uint8_t> matBytes(64u, 0u);
                std::memcpy(matBytes.data(), &glossyMat, sizeof(glossyMat));

                luciora_gpu_buffer matGpuBuf{};
                matGpuBuf.Owner = h->FakeOwner;
                matGpuBuf.Live = true;
                matGpuBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
                matGpuBuf.Size = 64u;
                matGpuBuf.Gpu = radray::GpuBuffer::Create(
                                    device,
                                    {.Size = 64u,
                                     .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                                    .Release();
                CHECK(matGpuBuf.Gpu);

                auto runPipelineCase = [&](const char* configJson, float& outCornerLuma, float& outOpenLuma) -> bool {
                    TitanWorldPipeline titanPipe;
                    if (!titanPipe.Configure(configJson)) return false;
                    if (!h->UploadHeap(titanPipe, bytes)) return false;
                    {
                        std::vector<radray::byte> cmds;
                        std::vector<radray::byte> upData;
                        AppendBytes(upData, matBytes.data(), matBytes.size());
                        struct WireWriteBufferCmd {
                            uint32_t Op, Size;
                            luciora_gpu_buffer* Id;
                            uint64_t Offset, ByteSize, UploadOffset;
                        } wbuf{8u, sizeof(WireWriteBufferCmd), &matGpuBuf, 0u, matBytes.size(), 0u};
                        AppendPod(cmds, wbuf);
                        if (!h->ExecuteBatch(titanPipe, cmds, upData, false, false, UINT32_MAX, nullptr)) return false;
                    }

                    std::vector<radray::byte> cmds;
                    struct PhaseCmd {
                        uint32_t Op, Size, Phase, Reserved;
                    } p{25u, sizeof(PhaseCmd), 1u, 0u};
                    AppendPod(cmds, p);

                    luciora_world_view_desc view = MakeBaseView();
                    view.camera_fraction[1] = 1.5f;
                    WorldFrameContext ctx{};
                    ctx.Block = &whiteTex;
                    ctx.Lightmap = &h->LightTex;
                    ctx.MainDepth = &h->DepthTex;
                    ctx.Materials = &matGpuBuf;
                    ctx.MaterialCount = 1u;
                    ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                    ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                    ctx.AtlasSamplerFormat = 0u;
                    ctx.AtlasSampling = {0u, 1u, 0.0f, 1u};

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
                    const luciora_terrain_section_desc allSecs[]{secFloor, secCornerSide, secCornerBack, secShade};
                    const uint32_t visIds[]{1u, 2u, 3u};
                    const uint32_t updatedBytes = static_cast<uint32_t>(sizeof(allSecs));
                    const uint32_t visibleBytes = static_cast<uint32_t>(sizeof(visIds));
                    const uint32_t zero = 0u;
                    std::vector<radray::byte> deltaPayload;
                    AppendPod(deltaPayload, updatedBytes);
                    AppendPod(deltaPayload, visibleBytes);
                    AppendPod(deltaPayload, zero);
                    AppendPod(deltaPayload, zero);
                    AppendBytes(deltaPayload, allSecs, updatedBytes);
                    AppendBytes(deltaPayload, visIds, visibleBytes);

                    luciora_environment_desc envDesc{};
                    envDesc.struct_size = sizeof(envDesc);
                    envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                    envDesc.sun_direction[0] = 0.0f;
                    envDesc.sun_direction[1] = 0.35f;
                    envDesc.sun_direction[2] = 0.9367497f;
                    envDesc.has_temporal_history = 0u;
                    std::vector<radray::byte> envPayload;
                    AppendPod(envPayload, envDesc);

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
                    appendChunk(4u, envPayload);
                    struct SceneEnvelope {
                        uint32_t Op, TotalSize;
                        uint64_t Epoch;
                        uint32_t Options, ChunkCount;
                        int64_t Now, Fade;
                    } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), 1045u, 0u, 4u, 1000, 0};
                    AppendPod(cmds, env);
                    cmds.insert(cmds.end(), sceneBody.begin(), sceneBody.end());

                    wire::Pass pass{};
                    pass.Opcode = 28u;
                    pass.Size = sizeof(wire::Pass) + 2u * sizeof(wire::Attachment);
                    pass.Colors = 1u;
                    pass.Depth = 1u;
                    pass.Area = {0, 0, kWidth, kHeight};
                    AppendPod(cmds, pass);
                    wire::Attachment colorAtt{};
                    colorAtt.View = {&h->ColorTex, 0u, 0u};
                    colorAtt.Clear = 1u;
                    colorAtt.Value = {{0.05f, 0.1f, 0.25f, 1.0f}};
                    AppendPod(cmds, colorAtt);
                    wire::Attachment depthAtt{};
                    depthAtt.View = {&h->DepthTex, 0u, 0u};
                    depthAtt.Clear = 1u;
                    depthAtt.Value = {{0.0f, 0.0f, 0.0f, 0.0f}};
                    AppendPod(cmds, depthAtt);
                    WorldDraw domain{};
                    domain.Opcode = 27u;
                    domain.Size = sizeof(WorldDraw);
                    domain.Domain = LUCIORA_WORLD_LIT;
                    domain.Layer = 1u;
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
                    d.Kind = 3u;
                    d.Count = 1u;
                    d.Instances = 1u;
                    d.Scissor = {0, 0, kWidth, kHeight};
                    d.Bindings = 2u;
                    AppendPod(cmds, d);
                    wire::Binding bAtlas{};
                    bAtlas.Resource = reinterpret_cast<uint64_t>(&whiteTex);
                    bAtlas.Kind = 5u;
                    bAtlas.Format = 0u;
                    bAtlas.Slot = 0u;
                    bAtlas.Routing = 0u;
                    bAtlas.Sampling = {0u, 1u, 0.0f, 1u};
                    AppendPod(cmds, bAtlas);
                    wire::Binding bLight{};
                    bLight.Resource = reinterpret_cast<uint64_t>(&h->LightTex);
                    bLight.Kind = 5u;
                    bLight.Format = 12u;
                    bLight.Slot = 1u;
                    bLight.Routing = 0u;
                    bLight.Sampling = {0u, 1u, 0.0f, 1u};
                    AppendPod(cmds, bLight);
                    struct EndPassCmd {
                        uint32_t Op, Size;
                    } endPass{13u, sizeof(EndPassCmd)};
                    AppendPod(cmds, endPass);
                    struct PhaseEnd {
                        uint32_t Op, Size, Phase, Reserved;
                    } pe{25u, sizeof(PhaseEnd), 2u, 0u};
                    AppendPod(cmds, pe);

                    FrameReadout ro{};
                    if (!h->ExecuteBatch(titanPipe, cmds, {}, true, false, UINT32_MAX, &ro)) return false;
                    titanPipe.OnDeactivate();

                    auto lumaAtWorld = [&](float wx, float wz) {
                        const float d = -wz;
                        const float ndcX = wx / d;
                        const float ndcY = -1.5f / d;
                        const uint32_t px = static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kWidth), 0.0f, float(kWidth - 1u)));
                        const uint32_t py = static_cast<uint32_t>(std::clamp((ndcY * 0.5f + 0.5f) * float(kHeight), 0.0f, float(kHeight - 1u)));
                        const size_t idx = (size_t{py} * kWidth + px) * 4u;
                        return (0.2126f * float(ro.Color[idx + 0u]) +
                                0.7152f * float(ro.Color[idx + 1u]) +
                                0.0722f * float(ro.Color[idx + 2u])) /
                               255.0f;
                    };
                    outCornerLuma = lumaAtWorld(-1.75f, -4.65f);
                    outOpenLuma = lumaAtWorld(2.5f, -4.65f);
                    return true;
                };

                float cornerAoOn = 0.0f, openAoOn = 0.0f;
                float cornerAoOff = 0.0f, openAoOff = 0.0f;
                CHECK(runPipelineCase(R"({"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})", cornerAoOn, openAoOn));
                CHECK(runPipelineCase(R"({"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})", cornerAoOff, openAoOff));
                std::printf("world_depth_test: %s Suite10.4B GTSO metallic corner(on=%.4f,off=%.4f) open(on=%.4f,off=%.4f) ratio=%.2f\n",
                            backendName, cornerAoOn, cornerAoOff, openAoOn, openAoOff, openAoOn / std::max(cornerAoOn, 1e-4f));
                CHECK(openAoOn > cornerAoOn * 1.15f);
                CHECK(cornerAoOff > cornerAoOn * 1.10f);
            }

            // 10.4C: Forward (0.6 m/frame) + rotational (0.03 rad/frame yaw) camera motion temporal retention.
            {
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secBack{}, secSide{};
                const QuadSpec qBack{
                    .Pos = {{{0.0f, -2.0f, -6.0f}, {8.0f, -2.0f, -6.0f}, {8.0f, 6.0f, -6.0f}, {0.0f, 6.0f, -6.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qSide{
                    .Pos = {{{0.0f, -2.0f, -2.0f}, {0.0f, -2.0f, -6.0f}, {0.0f, 6.0f, -6.0f}, {0.0f, 6.0f, -2.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                CHECK(makeS10Section(bytes, 1u, {0, -2, -6}, {&qBack, 1u}, secBack));
                CHECK(makeS10Section(bytes, 2u, {0, -2, -6}, {&qSide, 1u}, secSide));
                auto pageBuf = makeS10PageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc secs[]{secBack, secSide};
                const uint32_t visBoth[]{1u, 2u};

                S10AoContext ctx{};
                std::vector<uint8_t> rgbaLast;
                std::array<float, 3> prevPos{1.5f, 1.5f, 0.0f};
                float prevYaw = 0.0f;
                std::array<float, 3> lastPos = prevPos;
                float lastYaw = 0.0f;
                for (uint32_t f = 0u; f < 5u; ++f) {
                    const std::array<float, 3> curPos{1.5f, 1.5f, -0.6f * float(f)};
                    const float curYaw = 0.03f * float(f);
                    const auto sb = makeS10SceneBytesPose(
                        1048u, curPos, curYaw, prevPos, prevYaw, f > 0u ? 1u : 0u, &pageBuf,
                        (f == 0u) ? std::span<const luciora_terrain_section_desc>(secs) : std::span<const luciora_terrain_section_desc>{},
                        {}, visBoth);
                    CHECK(runCortaoStep(ctx, bytes, &pageBuf, sb, f == 0u, 12u, rgbaLast));
                    prevPos = curPos;
                    prevYaw = curYaw;
                    lastPos = curPos;
                    lastYaw = curYaw;
                }
                // Project tracked world point (2.5, 1.5, -6.0) into frame 4 pixel coords.
                const float rx = 2.5f - lastPos[0];
                const float ry = 1.5f - lastPos[1];
                const float rz = -6.0f - lastPos[2];
                const float c = std::cos(lastYaw);
                const float s = std::sin(lastYaw);
                const float vx = c * rx - s * rz;
                const float vy = ry;
                const float vz = s * rx + c * rz;
                const float d = -vz;
                const uint32_t px = static_cast<uint32_t>(std::clamp(((vx / d) * 0.5f + 0.5f) * float(kS10W), 0.0f, float(kS10W - 1u)));
                const uint32_t py = static_cast<uint32_t>(std::clamp(((vy / d) * 0.5f + 0.5f) * float(kS10H), 0.0f, float(kS10H - 1u)));
                float ao = 0.0f, conf = 0.0f;
                std::array<float, 3> bent{};
                decodeAoPixel(rgbaLast, px, py, ao, conf, bent);
                std::printf("world_depth_test: %s Suite10.4C motion-reproj px=(%u,%u) ao=%.3f conf=%.3f\n",
                            backendName, px, py, ao, conf);
                CHECK(conf >= 0.30f);
                CHECK(ao > 0.90f);
            }

            // 10.5: Odd (127x71) and tiny (1x1) viewport safety (mipCount < 6, odd mip sizes, filter bounds).
            {
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secWall{};
                const QuadSpec qWall{
                    .Pos = {{{-6.0f, -2.0f, -6.0f}, {6.0f, -2.0f, -6.0f}, {6.0f, 6.0f, -6.0f}, {-6.0f, 6.0f, -6.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                CHECK(makeS10Section(bytes, 1u, {-6, -2, -6}, {&qWall, 1u}, secWall));
                auto pageBuf = makeS10PageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc secs[]{secWall};
                const uint32_t vis[]{1u};

                for (auto dims : std::array<std::pair<uint32_t, uint32_t>, 2>{{{127u, 71u}, {1u, 1u}}}) {
                    S10AoContext ctx{};
                    std::vector<uint8_t> rgba;
                    const auto sb = makeS10SceneBytes(1050u, {0.0f, 1.5f, 0.0f}, 0u, &pageBuf, secs, {}, vis);
                    CHECK(runCortaoStep(ctx, bytes, &pageBuf, sb, true, 8u, rgba, dims.first, dims.second));
                    uint32_t validPx = 0u;
                    float minAo = 1.0f;
                    for (uint32_t y = 0u; y < dims.second; ++y) {
                        for (uint32_t x = 0u; x < dims.first; ++x) {
                            const size_t idx = (size_t{y} * dims.first + x) * 4u;
                            const float ao = float(rgba[idx + 2u]) / 255.0f;
                            const float conf = float(rgba[idx + 3u]) / 255.0f;
                            if (conf > 0.01f) {
                                ++validPx;
                                minAo = std::min(minAo, ao);
                            }
                        }
                    }
                    std::printf("world_depth_test: %s Suite10.5 viewport %ux%u valid=%u minAo=%.3f\n",
                                backendName, dims.first, dims.second, validPx, minAo);
                    CHECK(validPx > 0u);
                    CHECK(minAo > 0.93f);
                }
            }
        }

        // ---------------------------------------------------------------------
        // Suite 11: [CP-7] Shadow JSON Hot-Reload Config, Standalone Contact
        // Shadows, and 5 Tier 2 DebugView AOVs (direct_shadow, vsm_pages,
        // height_clipmap, cortao, bent_normal)
        // ---------------------------------------------------------------------
        {
            auto& device = h->DeviceCtx->GetDevice();

            constexpr uint32_t kWhiteDim = 16u;
            luciora_gpu_texture whiteTex{};
            whiteTex.Owner = h->FakeOwner;
            whiteTex.Live = true;
            whiteTex.Desc = {.Dim = radray::gpu::TextureDimension::Dim2D,
                             .Width = kWhiteDim,
                             .Height = kWhiteDim,
                             .ArrayLayers = 1u,
                             .MipLevels = 1u,
                             .Format = radray::gpu::TextureFormat::RGBA8_UNORM,
                             .Usage = radray::gpu::TextureUse::Resource | radray::gpu::TextureUse::CopyDestination};
            whiteTex.Texture = radray::GpuTexture::Create(device, whiteTex.Desc).Release();
            CHECK(whiteTex.Texture);

            {
                TitanWorldPipeline uploadPipe;
                const std::vector<uint8_t> whitePixels(size_t{kWhiteDim} * kWhiteDim * 4u, 255u);
                std::vector<radray::byte> cmds;
                std::vector<radray::byte> upData;
                AppendBytes(upData, whitePixels.data(), whitePixels.size());
                struct WireUploadCmd {
                    uint32_t Op, Size;
                    luciora_gpu_texture* Id;
                    uint32_t Mip, Layer, X, Y, W, H;
                    uint32_t Pitch, Reserved;
                    uint64_t Offset;
                } ucmd{4u, sizeof(WireUploadCmd), &whiteTex, 0u, 0u, 0u, 0u, kWhiteDim, kWhiteDim, kWhiteDim * 4u, 0u, 0u};
                AppendPod(cmds, ucmd);
                CHECK(h->ExecuteBatch(uploadPipe, cmds, upData, false, false, UINT32_MAX, nullptr));
                uploadPipe.OnDeactivate();
            }

            auto makeS11Section = [&](std::vector<uint8_t>& heapBytes,
                                      uint32_t sectionId,
                                      const std::array<int32_t, 3>& origin,
                                      std::span<const QuadSpec> quads,
                                      luciora_terrain_section_desc& outSec,
                                      luciora_terrain_layer layerKind = LUCIORA_SOLID) -> bool {
                return AppendSectionToHeap(
                    heapBytes, sectionId, origin, layerKind,
                    LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false, quads, 1u, outSec);
            };

            auto pixelAtWorld = [](float wx, float wy, float wz, float camY = 1.5f) -> std::pair<uint32_t, uint32_t> {
                const float d = -wz;
                const float ndcX = wx / d;
                const float ndcY = (wy - camY) / d;
                return {
                    static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kWidth), 0.0f, float(kWidth - 1u))),
                    static_cast<uint32_t>(std::clamp((ndcY * 0.5f + 0.5f) * float(kHeight), 0.0f, float(kHeight - 1u)))};
            };

            auto rgbAt = [](const FrameReadout& ro, uint32_t px, uint32_t py) -> std::array<uint8_t, 3> {
                const size_t idx = (size_t{py} * kWidth + px) * 4u;
                return {ro.Color[idx + 0u], ro.Color[idx + 1u], ro.Color[idx + 2u]};
            };

            auto lumaAt = [&](const FrameReadout& ro, uint32_t px, uint32_t py) -> float {
                const auto c = rgbAt(ro, px, py);
                return (0.2126f * float(c[0]) + 0.7152f * float(c[1]) + 0.0722f * float(c[2])) / 255.0f;
            };

            struct RigidDrawSpec {
                luciora_gpu_pipeline* Pipeline{};
                luciora_gpu_buffer* IndexBuf{};
                int32_t MeshId{0};
                luciora_rigid_instance_desc Instance{};
            };

            auto runTitanFrame = [&](TitanWorldPipeline& pipe,
                                     uint64_t epoch,
                                     const float (&sunDir)[3],
                                     std::span<const luciora_terrain_section_desc> updates,
                                     std::span<const uint32_t> visible,
                                     bool includeCutoutDraw,
                                     uint32_t hasTemporalHistory,
                                     const RigidDrawSpec* rigidSpec,
                                     FrameReadout& outRo) -> bool {
                std::vector<radray::byte> cmds;
                struct PhaseCmd {
                    uint32_t Op, Size, Phase, Reserved;
                } p{25u, sizeof(PhaseCmd), 1u, 0u};
                AppendPod(cmds, p);

                luciora_world_view_desc view = MakeBaseView();
                view.camera_fraction[1] = 1.5f;
                WorldFrameContext ctx{};
                ctx.Block = &whiteTex;
                ctx.Lightmap = &h->LightTex;
                ctx.MainDepth = &h->DepthTex;
                ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                ctx.AtlasSamplerFormat = 0u;
                ctx.AtlasSampling = {0u, 1u, 0.0f, 1u};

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

                const uint32_t updatedBytes = static_cast<uint32_t>(updates.size() * sizeof(luciora_terrain_section_desc));
                const uint32_t visibleBytes = static_cast<uint32_t>(visible.size() * sizeof(uint32_t));
                const uint32_t zero = 0u;
                std::vector<radray::byte> deltaPayload;
                AppendPod(deltaPayload, updatedBytes);
                AppendPod(deltaPayload, visibleBytes);
                AppendPod(deltaPayload, zero);
                AppendPod(deltaPayload, zero);
                if (updatedBytes) AppendBytes(deltaPayload, updates.data(), updatedBytes);
                if (visibleBytes) AppendBytes(deltaPayload, visible.data(), visibleBytes);

                luciora_environment_desc envDesc{};
                envDesc.struct_size = sizeof(envDesc);
                envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                std::copy_n(sunDir, 3u, envDesc.sun_direction);
                std::copy_n(view.projection, 16u, envDesc.unjittered_projection);
                std::copy_n(view.projection, 16u, envDesc.prev_unjittered_projection);
                std::copy_n(view.view_rotation, 16u, envDesc.prev_view_rotation);
                envDesc.has_temporal_history = hasTemporalHistory;
                std::vector<radray::byte> envPayload;
                AppendPod(envPayload, envDesc);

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
                appendChunk(4u, envPayload);

                struct SceneEnvelope {
                    uint32_t Op, TotalSize;
                    uint64_t Epoch;
                    uint32_t Options, ChunkCount;
                    int64_t Now, Fade;
                } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, 0u, 4u, 1000, 0};
                AppendPod(cmds, env);
                cmds.insert(cmds.end(), sceneBody.begin(), sceneBody.end());

                wire::Pass pass{};
                pass.Opcode = 28u;  // BeginCanvas
                pass.Size = sizeof(wire::Pass) + 2u * sizeof(wire::Attachment);
                pass.Colors = 1u;
                pass.Depth = 1u;
                pass.Area = {0, 0, kWidth, kHeight};
                AppendPod(cmds, pass);

                wire::Attachment colorAtt{};
                colorAtt.View = {&h->ColorTex, 0u, 0u};
                colorAtt.Clear = 1u;
                colorAtt.Value = {{0.05f, 0.1f, 0.25f, 1.0f}};
                AppendPod(cmds, colorAtt);

                wire::Attachment depthAtt{};
                depthAtt.View = {&h->DepthTex, 0u, 0u};
                depthAtt.Clear = 1u;
                depthAtt.Value = {{0.0f, 0.0f, 0.0f, 0.0f}};
                AppendPod(cmds, depthAtt);

                auto appendTerrainLayer = [&](uint32_t layerCode) {
                    WorldDraw domain{};
                    domain.Opcode = 27u;
                    domain.Size = sizeof(WorldDraw);
                    domain.Domain = LUCIORA_WORLD_LIT;
                    domain.Layer = layerCode;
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
                    d.Kind = 3u;
                    d.Count = 1u;
                    d.Instances = 1u;
                    d.Scissor = {0, 0, kWidth, kHeight};
                    d.Bindings = 2u;
                    AppendPod(cmds, d);

                    wire::Binding bAtlas{};
                    bAtlas.Resource = reinterpret_cast<uint64_t>(&whiteTex);
                    bAtlas.Kind = 5u;
                    bAtlas.Format = 0u;
                    bAtlas.Slot = 0u;
                    bAtlas.Routing = 0u;
                    bAtlas.Sampling = {0u, 1u, 0.0f, 1u};
                    AppendPod(cmds, bAtlas);

                    wire::Binding bLight{};
                    bLight.Resource = reinterpret_cast<uint64_t>(&h->LightTex);
                    bLight.Kind = 5u;
                    bLight.Format = 12u;
                    bLight.Slot = 1u;
                    bLight.Routing = 0u;
                    bLight.Sampling = {0u, 1u, 0.0f, 1u};
                    AppendPod(cmds, bLight);
                };

                appendTerrainLayer(1u);
                if (includeCutoutDraw) {
                    appendTerrainLayer(2u);
                }

                std::vector<radray::byte> instanceBytes;
                if (rigidSpec) {
                    AppendPod(instanceBytes, rigidSpec->Instance);

                    WorldDraw rdom{};
                    rdom.Opcode = 27u;
                    rdom.Size = sizeof(WorldDraw);
                    rdom.Domain = LUCIORA_WORLD_LIT;
                    rdom.Layer = 0u;
                    rdom.Atlas = 0u;
                    rdom.Light = UINT32_MAX;
                    rdom.Capabilities = LUCIORA_CAP_SHADER_REPLACEABLE | LUCIORA_CAP_VERTEX_POSITION_KNOWN;
                    rdom.Semantic = static_cast<uint32_t>(SemanticKind::Rigid);
                    rdom.Sky = UINT32_MAX;
                    rdom.Clouds = UINT32_MAX;
                    rdom.CloudsDepth = UINT32_MAX;
                    rdom.Water = UINT32_MAX;
                    rdom.Overlay = UINT32_MAX;
                    AppendPod(cmds, rdom);

                    wire::Draw rd{};
                    rd.Opcode = 14u;
                    rd.Size = sizeof(wire::Draw) + 4u * sizeof(wire::Binding);
                    rd.Pipeline = rigidSpec->Pipeline;
                    rd.Kind = 1u;  // DrawIndexed
                    rd.Count = 6u;
                    rd.Instances = 1u;
                    rd.Scissor = {0, 0, kWidth, kHeight};
                    rd.Bindings = 4u;
                    AppendPod(cmds, rd);

                    wire::Binding bMesh{};
                    bMesh.Resource = static_cast<uint64_t>(rigidSpec->MeshId);
                    bMesh.Kind = 8u;
                    bMesh.Slot = 0u;
                    AppendPod(cmds, bMesh);

                    wire::Binding bInst{};
                    bInst.Offset = 0u;
                    bInst.Size = sizeof(luciora_rigid_instance_desc);
                    bInst.Kind = 9u;
                    bInst.Slot = 1u;
                    AppendPod(cmds, bInst);

                    wire::Binding bIdx{};
                    bIdx.Resource = reinterpret_cast<uint64_t>(rigidSpec->IndexBuf);
                    bIdx.Offset = 0u;
                    bIdx.Size = 24u;
                    bIdx.Kind = 1u;
                    bIdx.Format = 4u;
                    AppendPod(cmds, bIdx);

                    wire::Binding bAlb{};
                    bAlb.Resource = reinterpret_cast<uint64_t>(&whiteTex);
                    bAlb.Kind = 5u;
                    bAlb.Format = 0u;
                    bAlb.Slot = 0u;
                    bAlb.Routing = 0u;
                    bAlb.Sampling = {0u, 1u, 0.0f, 1u};
                    AppendPod(cmds, bAlb);
                }

                struct EndPassCmd {
                    uint32_t Op, Size;
                } endPass{13u, sizeof(EndPassCmd)};
                AppendPod(cmds, endPass);

                struct PhaseEnd {
                    uint32_t Op, Size, Phase, Reserved;
                } pe{25u, sizeof(PhaseEnd), 2u, 0u};
                AppendPod(cmds, pe);

                return h->ExecuteBatch(pipe, cmds, {}, true, false, UINT32_MAX, &outRo, instanceBytes);
            };

            // Build common scene for 11.1 / 11.2 / 11.3 (ground + behind-camera tower + orthogonal right wall).
            constexpr float kInvSqrt2 = 0.70710678f;
            const float sun45[3]{0.0f, kInvSqrt2, kInvSqrt2};
            std::vector<uint8_t> sceneHeap;
            luciora_terrain_section_desc secGroundW{}, secGroundE{}, secTower{}, secWall{};
            {
                const QuadSpec qGroundW{
                    .Pos = {{{-16.0f, 0.0f, -2.0f}, {0.0f, 0.0f, -2.0f}, {0.0f, 0.0f, -16.0f}, {-16.0f, 0.0f, -16.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 170u,
                    .G = 170u,
                    .B = 170u,
                    .Alpha = 255u};
                const QuadSpec qGroundE{
                    .Pos = {{{0.0f, 0.0f, -2.0f}, {16.0f, 0.0f, -2.0f}, {16.0f, 0.0f, -16.0f}, {0.0f, 0.0f, -16.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 170u,
                    .G = 170u,
                    .B = 170u,
                    .Alpha = 255u};
                // Behind-camera tower casts shadow onto x in [-1.5, 1.5], z in [-8, +4].
                const QuadSpec qTower{
                    .Pos = {{{-1.5f, 0.0f, 4.0f}, {-1.5f, 12.0f, 4.0f}, {1.5f, 12.0f, 4.0f}, {1.5f, 0.0f, 4.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                    .R = 160u,
                    .G = 160u,
                    .B = 160u,
                    .Alpha = 255u};
                // Right vertical wall at x = +3.0 facing -X (parallel to sun YZ plane -> zero direct sun shadow onto x < 3).
                const QuadSpec qWall{
                    .Pos = {{{3.0f, 0.0f, -8.0f}, {3.0f, 0.0f, -2.0f}, {3.0f, 5.0f, -2.0f}, {3.0f, 5.0f, -8.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 170u,
                    .G = 170u,
                    .B = 170u,
                    .Alpha = 255u};
                CHECK(makeS11Section(sceneHeap, 1u, {-16, 0, -16}, {&qGroundW, 1u}, secGroundW));
                CHECK(makeS11Section(sceneHeap, 2u, {0, 0, -16}, {&qGroundE, 1u}, secGroundE));
                CHECK(makeS11Section(sceneHeap, 3u, {-2, 0, 4}, {&qTower, 1u}, secTower));
                CHECK(makeS11Section(sceneHeap, 4u, {3, 0, -8}, {&qWall, 1u}, secWall));
            }
            const luciora_terrain_section_desc commonSecs[]{secGroundW, secGroundE, secTower, secWall};
            const uint32_t commonVis[]{1u, 2u, 4u};

            // 11.1: Positive & negative TitanWorldPipeline::Configure checks + atomic non-mutation proof.
            {
                TitanWorldPipeline cfgPipe;
                CHECK(cfgPipe.Configure(
                    R"({"shadows":true,"vsmCascades":2,"pcss":true,"contactShadows":true,"horizonShadows":true,"ao":"cortao","aoQuality":"low","aoRadius":1.5})"));
                CHECK(cfgPipe.Configure(R"({"vsmCascades":3,"pcss":false,"contactShadows":false,"horizonShadows":false,"aoQuality":"medium","aoRadius":2.5})"));
                CHECK(cfgPipe.Configure(R"({"shadows":false,"vsmCascades":4,"ao":"off","aoQuality":"high","aoRadius":8.0})"));

                constexpr std::array<const char*, 18> kAllDebugViews{{"none", "vis_clusters", "tile_classification", "albedo", "world_normal",
                                                                      "geometric_normal", "roughness_metallic", "ao", "material_id",
                                                                      "emissive_lightmap", "motion_vectors", "sky_aerial_lut", "exposure_histogram",
                                                                      "direct_shadow", "vsm_pages", "height_clipmap", "cortao", "bent_normal"}};
                for (const char* viewName : kAllDebugViews) {
                    const std::string cfg = std::string(R"({"debugView":")") + viewName + R"("})";
                    CHECK(cfgPipe.Configure(cfg));
                }

                // Lock in a known observable active state: direct_shadow with shadows=false (geometry outputs pure white 255).
                CHECK(cfgPipe.Configure(
                    R"({"shadows":false,"ao":"off","debugView":"direct_shadow","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));

                constexpr std::array<const char*, 17> kInvalidConfigs{{R"({"vsmCascades":1})",
                                                                       R"({"vsmCascades":5})",
                                                                       R"({"vsmCascades":3.5})",
                                                                       R"({"vsmCascades":-2})",
                                                                       R"({"vsmCascades":4294967298})",
                                                                       R"({"vsmCascades":"3"})",
                                                                       R"({"vsmCascades":true})",
                                                                       R"({"shadows":"yes"})",
                                                                       R"({"pcss":1})",
                                                                       R"({"contactShadows":null})",
                                                                       R"({"horizonShadows":"false"})",
                                                                       R"({"unknownShadowKey":true})",
                                                                       R"({"shadows":true,"unknownShadowKey":1})",
                                                                       R"({"debugView":"unknown_aov"})",
                                                                       R"({"debugView":13})",
                                                                       R"({"debugView":"cortao","shadows":true,"vsmCascades":4294967298})",
                                                                       ""}};
                for (const char* badJson : kInvalidConfigs) {
                    CHECK(!cfgPipe.Configure(badJson));
                }

                // Render with cfgPipe to prove the rejected configs did not mutate active state.
                CHECK(h->UploadHeap(cfgPipe, sceneHeap));
                FrameReadout ro{};
                CHECK(runTitanFrame(cfgPipe, 1110u, sun45, commonSecs, commonVis, false, 0u, nullptr, ro));
                const auto [gx, gy] = pixelAtWorld(0.0f, 0.0f, -5.0f);
                const auto gRgb = rgbAt(ro, gx, gy);
                const auto skyRgb = rgbAt(ro, 32u, 58u);
                std::printf("world_depth_test: %s Suite11.1 atomic-cfg ground=(%u,%u,%u) sky=(%u,%u,%u)\n",
                            backendName, gRgb[0], gRgb[1], gRgb[2], skyRgb[0], skyRgb[1], skyRgb[2]);
                CHECK(gRgb[0] == 255u && gRgb[1] == 255u && gRgb[2] == 255u);
                CHECK(skyRgb[0] < 30u && skyRgb[2] > skyRgb[0]);
                cfgPipe.OnDeactivate();
            }

            // 11.2: End-to-end shadows false -> true hot-toggle preserving CORTAO bit 4,
            // plus pcss=false and standalone contactShadows path with 0 validation warnings.
            {
                TitanWorldPipeline pipe;
                CHECK(h->UploadHeap(pipe, sceneHeap));

                const auto [shX, shY] = pixelAtWorld(0.0f, 0.0f, -5.0f);
                const auto [litX, litY] = pixelAtWorld(-3.5f, 0.0f, -5.0f);
                const auto [crX, crY] = pixelAtWorld(2.85f, 0.0f, -5.0f);

                // Frame 1: shadows=true, ao=cortao -> tower casts strong shadow at (0, 0, -5).
                CHECK(pipe.Configure(
                    R"({"shadows":true,"vsmCascades":4,"pcss":true,"contactShadows":true,"horizonShadows":true,"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":-1.5,"bloomStrength":0.0})"));
                FrameReadout roOn1{};
                CHECK(runTitanFrame(pipe, 1120u, sun45, commonSecs, commonVis, false, 0u, nullptr, roOn1));
                const float shOn1 = lumaAt(roOn1, shX, shY);
                const float litOn1 = lumaAt(roOn1, litX, litY);

                // Frame 2: hot-toggle shadows=false while keeping ao=cortao -> shadow disappears, CORTAO stays active.
                CHECK(pipe.Configure(
                    R"({"shadows":false,"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":-1.5,"bloomStrength":0.0})"));
                FrameReadout roOffAoOn{};
                CHECK(runTitanFrame(pipe, 1120u, sun45, {}, commonVis, false, 0u, nullptr, roOffAoOn));
                const float shOff = lumaAt(roOffAoOn, shX, shY);
                const float litOff = lumaAt(roOffAoOn, litX, litY);
                const float crOffAoOn = lumaAt(roOffAoOn, crX, crY);

                // Frame 2b: shadows=false, ao=off -> crease brightens, proving CORTAO bit 4 was not clobbered in Frame 2.
                CHECK(pipe.Configure(
                    R"({"shadows":false,"ao":"off","autoExposure":false,"exposureEv":-1.5,"bloomStrength":0.0})"));
                FrameReadout roOffAoOff{};
                CHECK(runTitanFrame(pipe, 1120u, sun45, {}, commonVis, false, 0u, nullptr, roOffAoOff));
                const float crOffAoOff = lumaAt(roOffAoOff, crX, crY);

                // Frame 3: hot-toggle shadows=true + ao=cortao back on -> shadow cleanly recovers after VSM cache invalidation.
                CHECK(pipe.Configure(
                    R"({"shadows":true,"vsmCascades":4,"pcss":true,"contactShadows":true,"horizonShadows":true,"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":-1.5,"bloomStrength":0.0})"));
                FrameReadout roOn2{};
                CHECK(runTitanFrame(pipe, 1120u, sun45, {}, commonVis, false, 0u, nullptr, roOn2));
                const float shOn2 = lumaAt(roOn2, shX, shY);
                const float litOn2 = lumaAt(roOn2, litX, litY);

                // Frame 4: pcss=false + vsmCascades=2 + horizonShadows=false -> hard-PCF shadow still active, 0 validation errors.
                CHECK(pipe.Configure(
                    R"({"shadows":true,"vsmCascades":2,"pcss":false,"contactShadows":true,"horizonShadows":false,"ao":"cortao","autoExposure":false,"exposureEv":-1.5,"bloomStrength":0.0})"));
                FrameReadout roHardPcf{};
                CHECK(runTitanFrame(pipe, 1120u, sun45, {}, commonVis, false, 0u, nullptr, roHardPcf));
                const float shHard = lumaAt(roHardPcf, shX, shY);
                const float litHard = lumaAt(roHardPcf, litX, litY);

                std::printf("world_depth_test: %s Suite11.2 toggle sh(on1=%.3f,off=%.3f,on2=%.3f,hard=%.3f) lit(on1=%.3f,off=%.3f) crease(aoOn=%.3f,aoOff=%.3f)\n",
                            backendName, shOn1, shOff, shOn2, shHard, litOn1, litOff, crOffAoOn, crOffAoOff);
                CHECK(litOn1 > shOn1 * 1.20f);
                CHECK(shOff > shOn1 * 1.20f);
                CHECK(std::abs(shOff - litOff) < 0.06f);
                CHECK(crOffAoOff > crOffAoOn + 0.01f);
                CHECK(litOn2 > shOn2 * 1.20f);
                CHECK(std::abs(shOn2 - shOn1) < 0.04f);
                CHECK(litHard > shHard * 1.20f);
                pipe.OnDeactivate();

                // Standalone contact-shadows-only path (vsmOut.Active == false && hmapOut.Active == false && EnableContactShadows == true)
                // plus Nether early-return parity.
                {
                    std::vector<uint8_t> contactHeap;
                    luciora_terrain_section_desc sFloor{}, sLipSide{}, sLipTop{};
                    const QuadSpec qFloor{
                        .Pos = {{{-6.0f, 0.0f, -2.0f}, {6.0f, 0.0f, -2.0f}, {6.0f, 0.0f, -8.0f}, {-6.0f, 0.0f, -8.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    // 0.35 m step at x in [0.5, 2.5], z in [-6, -4]; sun from (+0.8137, +0.5812, 0) casts a ~0.49 m contact shadow onto x in [0.01, 0.50].
                    const QuadSpec qLipSide{
                        .Pos = {{{0.5f, 0.0f, -6.0f}, {0.5f, 0.0f, -4.0f}, {0.5f, 0.35f, -4.0f}, {0.5f, 0.35f, -6.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qLipTop{
                        .Pos = {{{0.5f, 0.35f, -4.0f}, {2.5f, 0.35f, -4.0f}, {2.5f, 0.35f, -6.0f}, {0.5f, 0.35f, -6.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    CHECK(makeS11Section(contactHeap, 1u, {-6, 0, -8}, {&qFloor, 1u}, sFloor));
                    CHECK(makeS11Section(contactHeap, 2u, {0, 0, -6}, {&qLipSide, 1u}, sLipSide));
                    CHECK(makeS11Section(contactHeap, 3u, {0, 0, -6}, {&qLipTop, 1u}, sLipTop));

                    luciora_gpu_buffer cPageBuf{};
                    cPageBuf.Owner = h->FakeOwner;
                    cPageBuf.Live = true;
                    cPageBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
                    cPageBuf.Size = std::max<uint64_t>(4096u, ((contactHeap.size() + 255u) / 256u) * 256u);
                    cPageBuf.Gpu = radray::GpuBuffer::Create(
                                       device,
                                       {.Size = cPageBuf.Size,
                                        .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                                       .Release();
                    CHECK(cPageBuf.Gpu);

                    auto makeContactScene = [&](uint64_t ep, uint32_t dimFlags) {
                        luciora_world_view_desc view = MakeBaseView();
                        view.camera_fraction[1] = 1.5f;
                        WorldFrameContext ctx{};
                        ctx.Block = &whiteTex;
                        ctx.Lightmap = &h->LightTex;
                        ctx.MainDepth = &h->DepthTex;
                        ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                        ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                        ctx.AtlasSamplerFormat = 0u;
                        ctx.AtlasSampling = {0u, 1u, 0.0f, 1u};
                        std::vector<radray::byte> corePayload;
                        AppendPod(corePayload, view);
                        Pad8(corePayload);
                        AppendPod(corePayload, ctx);
                        struct ResEntry {
                            uint64_t Id;
                            luciora_gpu_buffer* Buf;
                        };
                        std::vector<radray::byte> resPayload;
                        AppendPod(resPayload, ResEntry{1u, &cPageBuf});
                        const luciora_terrain_section_desc secs[]{sFloor, sLipSide, sLipTop};
                        const uint32_t vis[]{1u, 2u, 3u};
                        const uint32_t uBytes = static_cast<uint32_t>(sizeof(secs));
                        const uint32_t vBytes = static_cast<uint32_t>(sizeof(vis));
                        const uint32_t zero = 0u;
                        std::vector<radray::byte> deltaPayload;
                        AppendPod(deltaPayload, uBytes);
                        AppendPod(deltaPayload, vBytes);
                        AppendPod(deltaPayload, zero);
                        AppendPod(deltaPayload, zero);
                        AppendBytes(deltaPayload, secs, uBytes);
                        AppendBytes(deltaPayload, vis, vBytes);
                        luciora_environment_desc envDesc{};
                        envDesc.struct_size = sizeof(envDesc);
                        envDesc.dimension_flags = dimFlags;
                        envDesc.sun_direction[0] = 0.81373347f;
                        envDesc.sun_direction[1] = 0.58123819f;
                        envDesc.sun_direction[2] = 0.0f;
                        std::vector<radray::byte> envPayload;
                        AppendPod(envPayload, envDesc);
                        std::vector<radray::byte> body;
                        auto addChunk = [&](uint32_t tag, const std::vector<radray::byte>& pl) {
                            struct Hdr {
                                uint32_t Tag, Bytes;
                            } hdr{tag, static_cast<uint32_t>(pl.size())};
                            AppendPod(body, hdr);
                            body.insert(body.end(), pl.begin(), pl.end());
                            Pad8(body);
                        };
                        addChunk(1u, corePayload);
                        addChunk(2u, resPayload);
                        addChunk(3u, deltaPayload);
                        addChunk(4u, envPayload);
                        struct Env {
                            uint32_t Op, TotalSize;
                            uint64_t Epoch;
                            uint32_t Options, ChunkCount;
                            int64_t Now, Fade;
                        } env{26u, static_cast<uint32_t>(sizeof(Env) + body.size()), ep, 0u, 4u, 1000, 0};
                        std::vector<radray::byte> out;
                        AppendPod(out, env);
                        out.insert(out.end(), body.begin(), body.end());
                        return out;
                    };

                    const uint64_t rgRowBytes = uint64_t{kWidth} * 2u;
                    const uint64_t pitchAlign = std::lcm(uint64_t{4u}, std::max<uint64_t>(4u, h->Pipeline->Luisa().Caps().TextureDataPitchAlignment));
                    const uint64_t rgPitch = (rgRowBytes + pitchAlign - 1u) / pitchAlign * pitchAlign;
                    const uint64_t rgRbBytes = rgPitch * kHeight;
                    auto rbContact = device.CreateBuffer({.Size = rgRbBytes,
                                                          .Memory = radray::gpu::MemoryType::HostReadBack,
                                                          .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                         .Release();
                    CHECK(rbContact);

                    auto runStandaloneContact = [&](const std::vector<radray::byte>& sb, bool uploadPage,
                                                    bool& outValidMask, std::vector<uint8_t>& outRg) -> bool {
                        struct ContactState {
                            TestHarness* Harness{};
                            luciora_gpu_texture* WhiteTex{};
                            luciora_gpu_buffer* PageBuf{};
                            std::span<const uint8_t> PageBytes;
                            std::span<const radray::byte> SceneBytes;
                            bool UploadPage{};
                            VisibleScene Scene;
                            WorldRenderer World{};
                            TitanVsm Vsm;
                            radray::IntrusivePtr<radray::GpuBuffer> IdxBuf;
                            uint64_t IdxUploaded{0u};
                            radray::gpu::Buffer* Rb{};
                            bool ValidMask{};
                        } cst{h.get(), &whiteTex, &cPageBuf, contactHeap, sb, uploadPage, {}, {}, {}, {}, 0u, rbContact.get(), false};

                        TestFramePipeline::RunParams rp{};
                        rp.HookData = &cst;
                        rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                            auto* st = static_cast<ContactState*>(ud);
                            auto& mem = slot.GetMemoryResource();
                            auto& luisa = st->Harness->Pipeline->Luisa();
                            auto& dev = st->Harness->DeviceCtx->GetDevice();
                            if (st->UploadPage) {
                                const auto ph = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                                graph.UploadBuffer(ph, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));
                                graph.MarkOutput(ph);
                            }
                            auto& world = st->World;
                            if (!world.Capture(mem, st->SceneBytes, st->Scene, st->Harness->FakeOwner, luisa)) return false;
                            world.RequireQuads(64u);
                            if (!world.ImportIndices(graph, dev, st->IdxBuf, st->IdxUploaded)) return false;
                            if (!world.UploadBindless(graph)) return false;

                            std::pmr::vector<VisibleLayer> layers(&mem);
                            for (const auto& l : world.Layers()) layers.push_back(l);
                            std::pmr::vector<shaders::TitanClusterInstanceData> clusters(&mem);
                            if (!world.PackResidentClusters(mem, layers, false, clusters) || clusters.empty()) return false;
                            auto clusterCopy = FrameArray<shaders::TitanClusterInstanceData>(mem, clusters.size());
                            for (size_t i = 0u; i < clusters.size(); ++i) {
                                clusterCopy[i] = clusters[i];
                                clusterCopy[i].ClusterIdPlusOne = static_cast<uint32_t>(i + 1u);
                            }
                            const auto clusterBuf = graph.CreateDynamicBuffer(
                                {.MaxSize = clusterCopy.size_bytes(),
                                 .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                                 .Alignment = sizeof(shaders::TitanClusterInstanceData)},
                                radray::RDGUploadSource::BorrowedBytes(std::as_bytes(clusterCopy)));

                            using radray::gpu::TextureDimension;
                            using radray::gpu::TextureFormat;
                            using radray::gpu::TextureUse;
                            const auto mk = [&](uint32_t w, uint32_t ht, TextureFormat fmt, radray::gpu::TextureUses u) {
                                return graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                            .Width = w,
                                                            .Height = ht,
                                                            .DepthOrArraySize = 1u,
                                                            .MipLevels = 1u,
                                                            .SampleCount = 1u,
                                                            .Format = fmt,
                                                            .Usage = u});
                            };
                            const auto surf = TextureUse::RenderTarget | TextureUse::Resource | TextureUse::UnorderedAccess;
                            const auto visBuf = mk(kWidth, kHeight, TextureFormat::R32_UINT, surf);
                            const auto gbA = mk(kWidth, kHeight, TextureFormat::RGBA8_UNORM, surf);
                            const auto gbB = mk(kWidth, kHeight, TextureFormat::RGBA16_UINT, surf);
                            const auto gbC = mk(kWidth, kHeight, TextureFormat::RGBA16_UINT, surf);
                            const auto vel = mk(kWidth, kHeight, TextureFormat::RG16_FLOAT, surf);
                            const auto react = mk(kWidth, kHeight, TextureFormat::R8_UNORM, surf);
                            const auto tileMask = mk((kWidth + 7u) / 8u, (kHeight + 7u) / 8u, TextureFormat::R32_UINT,
                                                     TextureUse::Resource | TextureUse::UnorderedAccess);
                            const auto mainDepth = mk(kWidth, kHeight, TextureFormat::D32_FLOAT,
                                                      TextureUse::DepthStencilWrite | TextureUse::Resource);
                            graph.AddClearColor(visBuf, {}, radray::RDGAttachmentSlice{0, 0, 1});
                            graph.AddClearColor(gbA, {}, radray::RDGAttachmentSlice{0, 0, 1});
                            graph.AddClearColor(gbB, {}, radray::RDGAttachmentSlice{0, 0, 1});
                            graph.AddClearColor(gbC, {}, radray::RDGAttachmentSlice{0, 0, 1});
                            graph.AddClearColor(vel, {}, radray::RDGAttachmentSlice{0, 0, 1});
                            graph.AddClearColor(react, {}, radray::RDGAttachmentSlice{0, 0, 1});
                            graph.AddClearDepthStencil(mainDepth, {0.0f, 0u}, true, false);

                            luciora_material_desc defMat{};
                            defMat.struct_size = sizeof(defMat);
                            defMat.roughness = 0.85f;
                            defMat.reflectance = 0.5f;
                            alignas(16) std::array<uint8_t, 64> matBytes{};
                            std::memcpy(matBytes.data(), &defMat, sizeof(defMat));
                            const auto matBuf = graph.CreateDynamicBuffer(
                                {.MaxSize = matBytes.size(),
                                 .Usage = radray::gpu::BufferUse::Resource,
                                 .Alignment = sizeof(shaders::TitanMaterialWord)},
                                radray::RDGUploadSource::Generated(
                                    matBytes.size(), matBytes,
                                    +[](const std::array<uint8_t, 64>& v, radray::RDGUploadWriteContext& c) noexcept {
                                        std::memcpy(c.Bytes.data(), v.data(), v.size());
                                        return true;
                                    }));

                            auto visProg = luisa.Acquire(shaders::TitanVisBufferSolidShaderDesc());
                            auto resProg = luisa.Acquire(shaders::TitanVisBufferResolveShaderDesc(0u));
                            auto tileProg = luisa.Acquire(shaders::TitanTileClassifyShaderDesc());
                            if (!visProg || !resProg || !tileProg) return false;

                            {
                                const auto& view = world.View();
                                shaders::TitanVisBufferParams vp{};
                                std::copy_n(view.projection, 16u, vp.Projection);
                                std::copy_n(view.view_rotation, 16u, vp.Rotation);
                                std::copy_n(view.camera_block, 3u, vp.Camera);
                                std::copy_n(view.camera_fraction, 3u, vp.Fraction);
                                const auto globals = AllocateLuisaGlobalBuffer(graph, *visProg.Object(), 1u);
                                struct VData {
                                    WorldRenderer* World;
                                    LuisaRasterProgram<shaders::TitanVisBufferSolidSignature> Prog;
                                    LuisaGlobalAllocation Globals;
                                    radray::RDGBufferHandle Clusters;
                                    radray::RDGBufferHandle Indices;
                                    uint32_t Count;
                                    shaders::TitanVisBufferParams Params;
                                    radray::gpu::GraphicsPipelineState* Pso{};
                                    LuisaPreparedBinding Prepared{};
                                    radray::gpu::IndexBufferView IndexView{};
                                    radray::gpu::VertexBufferBinding Vbv{};
                                };
                                auto pass = graph.AddRasterPass(
                                    "Suite11.ContactVis",
                                    VData{&world, visProg, globals, clusterBuf, world.Indices(), static_cast<uint32_t>(clusterCopy.size()), vp},
                                    +[](radray::RDGRasterPassBuilder& b, VData& d) {
                                        b.ReadBuffer(d.Clusters, radray::gpu::BufferSyncState::Vertex());
                                        b.ReadBuffer(d.Indices, radray::gpu::BufferSyncState::Index());
                                        if (d.World->BindlessSlotTable().IsValid()) b.ReadBuffer(d.World->BindlessSlotTable(), radray::gpu::BufferSyncState::ShaderRead());
                                        if (d.World->BindlessBufferMeta().IsValid()) b.ReadBuffer(d.World->BindlessBufferMeta(), radray::gpu::BufferSyncState::ShaderRead());
                                        for (const auto& ph : d.World->TerrainPageHandles()) b.ReadBuffer(ph, radray::gpu::BufferSyncState::ShaderRead());
                                        if (d.Globals.IsValid()) b.ReadBuffer(d.Globals.Buffer, radray::gpu::BufferSyncState::ShaderRead());
                                    },
                                    +[](const VData& d, radray::RDGRasterPassContext& c) noexcept {
                                        auto& enc = c.GetEncoder();
                                        enc.SetViewport({0.0f, 0.0f, float(kWidth), float(kHeight), 0.0f, 1.0f});
                                        enc.SetScissor({0, 0, kWidth, kHeight});
                                        enc.BindGraphicsPipelineState(d.Pso);
                                        if (!BindPreparedLuisa(enc, d.Prepared)) return false;
                                        enc.BindIndexBuffer(d.IndexView);
                                        enc.BindVertexBuffers({&d.Vbv, 1u});
                                        enc.DrawIndexed(6u, d.Count, 0u, 0, 0u);
                                        return enc.IsValid();
                                    },
                                    +[](VData& d, radray::RDGPrepareContext& c) noexcept {
                                        LuisaGraphicsKey key{};
                                        key.Primitive.Cull = radray::gpu::CullMode::None;
                                        key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(TextureFormat::R32_UINT));
                                        key.DepthStencil = radray::gpu::DepthStencilState{
                                            .Format = TextureFormat::D32_FLOAT,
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
                                        d.IndexView = FrameIndexView(c.ResolveBuffer(d.Indices));
                                        d.Vbv = {0u, FrameVertexView(c.ResolveBuffer(d.Clusters))};
                                        return true;
                                    });
                                pass.SetRenderArea({0, 0, kWidth, kHeight});
                                pass.WriteColor(0u, visBuf, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
                                pass.SetDepthStencil(mainDepth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                                                     radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                                                     radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0.0f, 0u});
                            }

                            FrameTextureImports imports{graph, slot, luisa.Caps()};
                            const auto wTex = imports.Import(st->WhiteTex);
                            const auto& view = world.View();
                            shaders::TitanVisResolveParams vrp{};
                            std::copy_n(view.projection, 16u, vrp.Projection);
                            std::copy_n(view.view_rotation, 16u, vrp.ViewRotation);
                            std::copy_n(view.projection, 16u, vrp.UnjitteredProjection);
                            std::copy_n(view.projection, 16u, vrp.PrevUnjitteredProjection);
                            std::copy_n(view.view_rotation, 16u, vrp.PrevViewRotation);
                            std::copy_n(view.camera_block, 3u, vrp.CameraBlock);
                            std::copy_n(view.camera_fraction, 3u, vrp.CameraFraction);
                            vrp.ScreenWidth = kWidth;
                            vrp.ScreenHeight = kHeight;
                            vrp.MaterialCount = 1u;
                            vrp.AtlasPixelSize[0] = 1.0f / float(kWhiteDim);
                            vrp.AtlasPixelSize[1] = 1.0f / float(kWhiteDim);
                            const LuisaBindlessInput pagesInput{
                                .SlotTable = world.BindlessSlotTable(),
                                .BufferMetadata = world.BindlessBufferMeta(),
                                .SlotCount = world.TerrainPageCount(),
                                .Buffers = world.TerrainPageHandles()};
                            if (!AddLuisaComputePass(
                                    graph, "Suite11.ContactResolve",
                                    BindLuisaArgs(resProg, vrp,
                                                  LuisaTextureInput{.Texture = visBuf},
                                                  pagesInput,
                                                  LuisaBufferInput{.Buffer = clusterBuf},
                                                  LuisaBufferInput{.Buffer = matBuf},
                                                  LuisaTextureInput{.Texture = wTex},
                                                  LuisaTextureInput{.Texture = wTex},
                                                  LuisaTextureInput{.Texture = wTex},
                                                  LuisaTextureInput{.Texture = gbA},
                                                  LuisaTextureInput{.Texture = gbB},
                                                  LuisaTextureInput{.Texture = gbC},
                                                  LuisaTextureInput{.Texture = vel},
                                                  LuisaTextureInput{.Texture = react}),
                                    kWidth, kHeight, 1u)) {
                                return false;
                            }
                            const radray::RDGTextureViewDescriptor depthSrv{
                                .Dim = TextureDimension::Dim2D,
                                .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = radray::gpu::TextureAspect::Depth},
                                .Usage = radray::gpu::TextureViewUsage::Resource};
                            if (!AddLuisaComputePass(
                                    graph, "Suite11.ContactTile",
                                    BindLuisaArgs(tileProg, shaders::TitanTileClassifyParams{kWidth, kHeight, {0u, 0u}},
                                                  LuisaTextureInput{.Texture = gbC},
                                                  LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                                                  LuisaTextureInput{.Texture = tileMask}),
                                    kWidth, kHeight, 1u)) {
                                return false;
                            }

                            WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};
                            CompiledWorldFrame frame{};
                            frame.Scene = &world;
                            TitanVsmOutputs emptyVsm{};
                            TitanHeightmapOutputs emptyHmap{};
                            radray::RDGTextureHandle outMask{};
                            const TitanShadowResolveSettings rs{
                                .EnableVsm = false,
                                .EnablePcss = false,
                                .EnableContactShadows = true,
                                .EnableHorizonShadows = false,
                                .AllowReadback = true};
                            if (!st->Vsm.ResolveScreenShadows(
                                    wg, frame, emptyVsm, gbB, gbC, mainDepth, tileMask,
                                    kWidth, kHeight, rs, outMask, emptyHmap)) {
                                return false;
                            }
                            st->ValidMask = outMask.IsValid();
                            if (outMask.IsValid()) {
                                const auto dst = graph.ImportBuffer(st->Rb, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                                struct Cpy {
                                    radray::RDGTextureHandle Src;
                                    radray::RDGBufferHandle Dst;
                                    radray::gpu::Texture* Img{};
                                };
                                auto cp = graph.AddCopyPass(
                                    "Suite11.CopyContact",
                                    Cpy{outMask, dst},
                                    +[](const Cpy& d, radray::RDGCopyPassContext& c) noexcept {
                                        const auto sl = c.ResolveBuffer(d.Dst);
                                        auto& cmd = c.GetCommandBuffer();
                                        cmd.CopyTextureToBuffer(sl.Buffer.Get(), sl.Offset, d.Img,
                                                                {0u, 1u, 0u, 1u, radray::gpu::TextureAspect::Color});
                                        return cmd.IsValid();
                                    },
                                    +[](Cpy& d, radray::RDGPrepareContext& c) noexcept {
                                        d.Img = &c.Resolve(d.Src);
                                        return true;
                                    });
                                cp.ReadTexture(outMask, {0u, 1u, 0u, 1u}).WriteBuffer(dst);
                                graph.MarkOutput(dst);
                            }
                            return true;
                        };

                        h->Scheduler->BeginFrame();
                        h->Pipeline->Active = &rp;
                        const auto run = h->Scheduler->RunFrame();
                        h->Scheduler->WaitIdle();
                        h->Pipeline->Active = nullptr;
                        if (run == radray::FrameRunResult::DeviceLost || !rp.Ok) return false;
                        outValidMask = cst.ValidMask;
                        if (outValidMask) {
                            if (!rbContact->InvalidateMappedRange({0u, rgRbBytes})) return false;
                            outRg.assign(size_t{kWidth} * kHeight * 2u, 0u);
                            const auto* src = static_cast<const uint8_t*>(rbContact->GetMappedData().Get());
                            for (uint32_t y = 0u; y < kHeight; ++y) {
                                std::memcpy(outRg.data() + size_t{y} * rgRowBytes, src + size_t{y} * rgPitch, rgRowBytes);
                            }
                        }
                        return true;
                    };

                    bool validOverworld = false;
                    std::vector<uint8_t> contactRg;
                    CHECK(runStandaloneContact(makeContactScene(1125u, LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT), true, validOverworld, contactRg));
                    CHECK(validOverworld);
                    const auto [cShX, cShY] = pixelAtWorld(0.28f, 0.0f, -5.0f);
                    const auto [cLitX, cLitY] = pixelAtWorld(-2.0f, 0.0f, -5.0f);
                    const float cShVis = float(contactRg[(size_t{cShY} * kWidth + cShX) * 2u]) / 255.0f;
                    const float cLitVis = float(contactRg[(size_t{cLitY} * kWidth + cLitX) * 2u]) / 255.0f;
                    std::printf("world_depth_test: %s Suite11.2 standalone-contact sh=%.3f lit=%.3f\n",
                                backendName, cShVis, cLitVis);
                    CHECK(cShVis < 0.50f);
                    CHECK(cLitVis > 0.95f);

                    bool validNether = true;
                    std::vector<uint8_t> netherRg;
                    CHECK(runStandaloneContact(makeContactScene(1126u, LUCIORA_DIM_NETHER), false, validNether, netherRg));
                    CHECK(!validNether);
                }
            }

            // 11.3: End-to-end Mirror pixel readback checks for all 5 new Tier 2 DebugView modes
            // plus shadows=false + ao=off fallback check across all 5 views (0 validation warnings).
            {
                // 11.3a: direct_shadow, cortao, bent_normal
                {
                    TitanWorldPipeline pipe;
                    CHECK(h->UploadHeap(pipe, sceneHeap));
                    const auto [shX, shY] = pixelAtWorld(0.0f, 0.0f, -5.0f);
                    const auto [litX, litY] = pixelAtWorld(-3.5f, 0.0f, -5.0f);
                    const auto [crX, crY] = pixelAtWorld(2.85f, 0.0f, -5.0f);
                    const auto [wallX, wallY] = pixelAtWorld(3.0f, 2.0f, -5.0f);

                    // direct_shadow
                    CHECK(pipe.Configure(R"({"debugView":"direct_shadow","shadows":true,"ao":"cortao","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    FrameReadout roShadow{};
                    CHECK(runTitanFrame(pipe, 1130u, sun45, commonSecs, commonVis, false, 0u, nullptr, roShadow));
                    const auto sSh = rgbAt(roShadow, shX, shY);
                    const auto sLit = rgbAt(roShadow, litX, litY);
                    const auto sSky = rgbAt(roShadow, 32u, 58u);
                    std::printf("world_depth_test: %s Suite11.3 direct_shadow sh=(%u,%u,%u) lit=(%u,%u,%u) sky=(%u,%u,%u)\n",
                                backendName, sSh[0], sSh[1], sSh[2], sLit[0], sLit[1], sLit[2], sSky[0], sSky[1], sSky[2]);
                    CHECK(sSh[0] < 40u && sSh[0] == sSh[1] && sSh[1] == sSh[2]);
                    CHECK(sLit[0] > 220u && sLit[0] == sLit[1] && sLit[1] == sLit[2]);
                    CHECK(sSky[0] < 30u && sSky[2] > sSky[0]);

                    // cortao
                    CHECK(pipe.Configure(R"({"debugView":"cortao","shadows":true,"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    FrameReadout roAo{};
                    CHECK(runTitanFrame(pipe, 1130u, sun45, {}, commonVis, false, 0u, nullptr, roAo));
                    const auto aoCrease = rgbAt(roAo, crX, crY);
                    const auto aoOpen = rgbAt(roAo, litX, litY);
                    const auto aoSky = rgbAt(roAo, 32u, 58u);
                    std::printf("world_depth_test: %s Suite11.3 cortao crease=(%u,%u,%u) open=(%u,%u,%u) sky=(%u,%u,%u)\n",
                                backendName, aoCrease[0], aoCrease[1], aoCrease[2], aoOpen[0], aoOpen[1], aoOpen[2], aoSky[0], aoSky[1], aoSky[2]);
                    CHECK(aoCrease[0] == aoCrease[1] && aoCrease[1] == aoCrease[2]);
                    CHECK(aoOpen[0] == aoOpen[1] && aoOpen[1] == aoOpen[2]);
                    CHECK(aoOpen[0] > 230u);
                    CHECK(aoCrease[0] + 30u < aoOpen[0]);
                    CHECK(aoSky[0] < 30u && aoSky[2] > aoSky[0]);

                    // bent_normal
                    CHECK(pipe.Configure(R"({"debugView":"bent_normal","shadows":true,"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    FrameReadout roBent{};
                    CHECK(runTitanFrame(pipe, 1130u, sun45, {}, commonVis, false, 0u, nullptr, roBent));
                    const auto bnGround = rgbAt(roBent, litX, litY);
                    const auto bnWall = rgbAt(roBent, wallX, wallY);
                    const auto bnSky = rgbAt(roBent, 32u, 58u);
                    std::printf("world_depth_test: %s Suite11.3 bent_normal ground=(%u,%u,%u) wall=(%u,%u,%u) sky=(%u,%u,%u)\n",
                                backendName, bnGround[0], bnGround[1], bnGround[2], bnWall[0], bnWall[1], bnWall[2], bnSky[0], bnSky[1], bnSky[2]);
                    CHECK(float(bnGround[1]) / 255.0f > 0.75f);
                    CHECK(bnWall[0] + 40u < bnGround[0]);
                    CHECK(bnWall[1] + 40u < bnGround[1]);
                    CHECK(bnSky[0] < 30u && bnSky[2] > bnSky[0]);
                    pipe.OnDeactivate();
                }

                // 11.3b: vsm_pages — Frame 1 Red (dirty redraw), Frame 2 Green (static cache hit),
                // Frame 3 Blue (dynamic rigid overlay over that page) while unperturbed page stays Green.
                {
                    struct RigidVert {
                        float Pos[3];
                        float Uv[2];
                        int8_t Norm[4];
                    };
                    static_assert(sizeof(RigidVert) == StaticGeometryRegistry::kModelVertexStride);
                    const std::array<RigidVert, 4> rigidVerts{{
                        {{-1.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, {0, 127, 0, 0}},
                        {{-1.0f, 0.0f, -1.0f}, {0.0f, 0.0f}, {0, 127, 0, 0}},
                        {{1.0f, 0.0f, -1.0f}, {1.0f, 0.0f}, {0, 127, 0, 0}},
                        {{1.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, {0, 127, 0, 0}},
                    }};
                    constexpr int32_t kRigidMeshId = StaticGeometryRegistry::kFirstUserId;
                    uint32_t rigidPageId = 0u;
                    CHECK(h->Pipeline->StaticGeometryMut().Upsert(
                        kRigidMeshId, std::as_bytes(std::span(rigidVerts)), 4u, 6u, rigidPageId));

                    luciora_gpu_buffer dummyIdxBuf{};
                    dummyIdxBuf.Owner = h->FakeOwner;
                    dummyIdxBuf.Live = true;
                    dummyIdxBuf.Usage = LUCIORA_GPU_BUFFER_INDEX;
                    dummyIdxBuf.Size = 24u;
                    dummyIdxBuf.Gpu = radray::GpuBuffer::Create(
                                          device,
                                          {.Size = 24u,
                                           .Usage = radray::gpu::BufferUse::Index})
                                          .Release();
                    CHECK(dummyIdxBuf.Gpu);

                    RasterProgram dummyProg{};
                    luciora_gpu_pipeline rigidPipe{};
                    rigidPipe.Owner = h->FakeOwner;
                    rigidPipe.Live = true;
                    rigidPipe.Impl = radray::make_unique<ImmediatePipeline>();
                    rigidPipe.Impl->Program = &dummyProg;
                    rigidPipe.Impl->State.Colors = {
                        radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::RGBA16_FLOAT),
                        radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::R8_UNORM)};
                    rigidPipe.Impl->State.Primitive.Topology = radray::gpu::PrimitiveTopology::TriangleList;
                    rigidPipe.Impl->State.Primitive.Poly = radray::gpu::PolygonMode::Fill;
                    rigidPipe.Impl->State.Primitive.Cull = radray::gpu::CullMode::None;
                    rigidPipe.Impl->State.Primitive.FaceClockwise = radray::gpu::FrontFace::CCW;
                    rigidPipe.Impl->State.Depth = radray::gpu::DepthStencilState{
                        .Format = radray::gpu::TextureFormat::D32_FLOAT,
                        .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                    rigidPipe.Impl->State.Depth->DepthTestEnable = true;
                    rigidPipe.Impl->State.Depth->DepthWriteEnable = true;

                    // Ground probe at (-1.0, 0.0, -4.25) sits at (tileU=0.5, tileV=0.5) inside cascade 0 page.
                    // Rigid placed at world (-1.0, 2.0, -2.25) projects along sun45 onto the exact same VSM page
                    // without occluding the ground pixel from camera eye (0, 1.5, 0).
                    luciora_rigid_instance_desc rigidInst{};
                    rigidInst.mesh_id = static_cast<uint32_t>(kRigidMeshId);
                    rigidInst.color_argb = 0xFFFFFFFFu;
                    rigidInst.world_rel_matrix[0] = 1.0f;
                    rigidInst.world_rel_matrix[5] = 1.0f;
                    rigidInst.world_rel_matrix[10] = 1.0f;
                    rigidInst.world_rel_matrix[12] = -1.0f;
                    rigidInst.world_rel_matrix[13] = 0.5f;  // world y=2.0 minus cam y=1.5
                    rigidInst.world_rel_matrix[14] = -2.25f;
                    rigidInst.world_rel_matrix[15] = 1.0f;
                    std::copy_n(rigidInst.world_rel_matrix, 16u, rigidInst.prev_world_rel_matrix);
                    rigidInst.aabb_min[0] = -2.0f;
                    rigidInst.aabb_min[1] = 0.4f;
                    rigidInst.aabb_min[2] = -3.25f;
                    rigidInst.aabb_max[0] = 0.0f;
                    rigidInst.aabb_max[1] = 0.6f;
                    rigidInst.aabb_max[2] = -1.25f;
                    rigidInst.uv_rect[0] = 0.0f;
                    rigidInst.uv_rect[1] = 1.0f;
                    rigidInst.uv_rect[2] = 0.0f;
                    rigidInst.uv_rect[3] = 1.0f;
                    const RigidDrawSpec rigidSpec{&rigidPipe, &dummyIdxBuf, kRigidMeshId, rigidInst};

                    TitanWorldPipeline vsmPipe;
                    CHECK(vsmPipe.Configure(
                        R"({"debugView":"vsm_pages","shadows":true,"vsmCascades":4,"ao":"cortao","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    CHECK(h->UploadHeap(vsmPipe, sceneHeap));

                    const auto [vpX, vpY] = pixelAtWorld(-1.0f, 0.0f, -4.25f);
                    const auto [farX, farY] = pixelAtWorld(2.2f, 0.0f, -4.25f);

                    FrameReadout roF1{}, roF2{}, roF3{};
                    CHECK(runTitanFrame(vsmPipe, 1135u, sun45, commonSecs, commonVis, false, 0u, nullptr, roF1));
                    CHECK(runTitanFrame(vsmPipe, 1135u, sun45, {}, commonVis, false, 1u, nullptr, roF2));
                    CHECK(runTitanFrame(vsmPipe, 1135u, sun45, {}, commonVis, false, 1u, &rigidSpec, roF3));

                    const auto cF1 = rgbAt(roF1, vpX, vpY);
                    const auto cF2 = rgbAt(roF2, vpX, vpY);
                    const auto cF3 = rgbAt(roF3, vpX, vpY);
                    const auto cF3Other = rgbAt(roF3, farX, farY);
                    std::printf("world_depth_test: %s Suite11.3 vsm_pages f1=(%u,%u,%u) f2=(%u,%u,%u) f3=(%u,%u,%u) other=(%u,%u,%u)\n",
                                backendName,
                                cF1[0], cF1[1], cF1[2],
                                cF2[0], cF2[1], cF2[2],
                                cF3[0], cF3[1], cF3[2],
                                cF3Other[0], cF3Other[1], cF3Other[2]);
                    CHECK(cF1[0] > cF1[1] + 80u && cF1[0] > cF1[2] + 80u);                      // Frame 1: Red (dirty redraw)
                    CHECK(cF2[1] > cF2[0] + 80u && cF2[1] > cF2[2] + 80u);                      // Frame 2: Green (cache hit)
                    CHECK(cF3[2] > cF3[0] + 80u && cF3[2] > cF3[1] + 80u);                      // Frame 3: Blue (dynamic rigid)
                    CHECK(cF3Other[1] > cF3Other[0] + 80u && cF3Other[1] > cF3Other[2] + 80u);  // Uncovered page stays Green
                    vsmPipe.OnDeactivate();
                }

                // 11.3c: height_clipmap (world elevation/canopy contrast + bottom-left L0/L1 minimap contrast
                // + shadows=false with debugView=height_clipmap working with 0 validation warnings).
                {
                    std::vector<uint8_t> hmapHeap;
                    std::vector<luciora_terrain_section_desc> hmapSecs;
                    std::vector<uint32_t> hmapVis;
                    uint32_t nextSecId = 1u;

                    // Visible foreground: low ground y=0, higher solid block y=6 on right, and cutout canopy at y=4 over left ground.
                    const QuadSpec qLowW{
                        .Pos = {{{-16.0f, 0.0f, -2.0f}, {0.0f, 0.0f, -2.0f}, {0.0f, 0.0f, -16.0f}, {-16.0f, 0.0f, -16.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 200u,
                        .G = 200u,
                        .B = 200u,
                        .Alpha = 255u};
                    const QuadSpec qLowE{
                        .Pos = {{{0.0f, 0.0f, -2.0f}, {16.0f, 0.0f, -2.0f}, {16.0f, 0.0f, -16.0f}, {0.0f, 0.0f, -16.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 200u,
                        .G = 200u,
                        .B = 200u,
                        .Alpha = 255u};
                    const QuadSpec qHighStep{
                        .Pos = {{{2.0f, 0.0f, -10.5f}, {8.0f, 0.0f, -10.5f}, {8.0f, 20.0f, -10.5f}, {2.0f, 20.0f, -10.5f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 200u,
                        .G = 200u,
                        .B = 200u,
                        .Alpha = 255u};
                    const QuadSpec qHighTop{
                        .Pos = {{{2.0f, 20.0f, -10.5f}, {8.0f, 20.0f, -10.5f}, {8.0f, 20.0f, -16.0f}, {2.0f, 20.0f, -16.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 200u,
                        .G = 200u,
                        .B = 200u,
                        .Alpha = 255u};
                    // Cutout canopy hovering at y=6 above [-8, -2] x [-12, -8] ground (not blocking camera view of ground at y=0, z=-10).
                    const QuadSpec qCanopyAbove{
                        .Pos = {{{-8.0f, 6.0f, -8.0f}, {-2.0f, 6.0f, -8.0f}, {-2.0f, 6.0f, -12.0f}, {-8.0f, 6.0f, -12.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 200u,
                        .G = 200u,
                        .B = 200u,
                        .Alpha = 255u};
                    {
                        luciora_terrain_section_desc s1{}, s2{}, s3{}, s4{};
                        const QuadSpec highQuads[]{qHighStep, qHighTop};
                        CHECK(makeS11Section(hmapHeap, nextSecId++, {-16, 0, -16}, {&qLowW, 1u}, s1, LUCIORA_SOLID));
                        CHECK(makeS11Section(hmapHeap, nextSecId++, {0, 0, -16}, {&qLowE, 1u}, s2, LUCIORA_SOLID));
                        CHECK(makeS11Section(hmapHeap, nextSecId++, {2, 0, -16}, highQuads, s3, LUCIORA_SOLID));
                        CHECK(makeS11Section(hmapHeap, nextSecId++, {-8, 6, -12}, {&qCanopyAbove, 1u}, s4, LUCIORA_CUTOUT));
                        hmapSecs.insert(hmapSecs.end(), {s1, s2, s3, s4});
                        hmapVis = {1u, 2u, 3u};
                    }

                    // 64x64 m resident high solid plateau at [-160, -96] x [-160, -96], y = 60 (hits L0 & L1 minimap).
                    for (int32_t gz = -160; gz < -96; gz += 16) {
                        for (int32_t gx = -160; gx < -96; gx += 16) {
                            const QuadSpec qp{
                                .Pos = {{{float(gx), 60.0f, float(gz + 16)}, {float(gx + 16), 60.0f, float(gz + 16)}, {float(gx + 16), 60.0f, float(gz)}, {float(gx), 60.0f, float(gz)}}},
                                .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                .R = 200u,
                                .G = 200u,
                                .B = 200u,
                                .Alpha = 255u};
                            luciora_terrain_section_desc sp{};
                            CHECK(makeS11Section(hmapHeap, nextSecId++, {gx, 60, gz}, {&qp, 1u}, sp, LUCIORA_SOLID));
                            hmapSecs.push_back(sp);
                        }
                    }
                    // 64x64 m resident canopy-only cutout patch at [96, 160] x [96, 160], y = 30 (hits L0 & L1 minimap).
                    for (int32_t gz = 96; gz < 160; gz += 16) {
                        for (int32_t gx = 96; gx < 160; gx += 16) {
                            const QuadSpec qc{
                                .Pos = {{{float(gx), 30.0f, float(gz + 16)}, {float(gx + 16), 30.0f, float(gz + 16)}, {float(gx + 16), 30.0f, float(gz)}, {float(gx), 30.0f, float(gz)}}},
                                .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                .R = 200u,
                                .G = 200u,
                                .B = 200u,
                                .Alpha = 255u};
                            luciora_terrain_section_desc sc{};
                            CHECK(makeS11Section(hmapHeap, nextSecId++, {gx, 30, gz}, {&qc, 1u}, sc, LUCIORA_CUTOUT));
                            hmapSecs.push_back(sc);
                        }
                    }
                    CHECK(hmapHeap.size() <= h->HeapBuf.Size);

                    TitanWorldPipeline hmapPipe;
                    CHECK(h->UploadHeap(hmapPipe, hmapHeap));

                    for (const bool shadowsEnabled : std::array<bool, 2>{true, false}) {
                        const char* cfg = shadowsEnabled
                                              ? R"({"debugView":"height_clipmap","shadows":true,"ao":"cortao","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"
                                              : R"({"debugView":"height_clipmap","shadows":false,"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})";
                        CHECK(hmapPipe.Configure(cfg));
                        FrameReadout roH{};
                        CHECK(runTitanFrame(hmapPipe, shadowsEnabled ? 1140u : 1141u, sun45, hmapSecs, hmapVis, false, 0u, nullptr, roH));

                        // World probes above minimap (py >= 24).
                        const auto [bareX, bareY] = pixelAtWorld(0.5f, 0.0f, -10.0f);
                        const auto [canX, canY] = pixelAtWorld(-5.0f, 0.0f, -10.0f);
                        const auto [hiX, hiY] = pixelAtWorld(5.0f, 3.0f, -10.5f);
                        const auto cBare = rgbAt(roH, bareX, bareY);
                        const auto cCan = rgbAt(roH, canX, canY);
                        const auto cHi = rgbAt(roH, hiX, hiY);

                        // Minimap probes inside bottom-left L0 ([1..17, 1..17]) and L1 ([18..34, 1..17]).
                        const auto mL0Solid = rgbAt(roH, 5u, 5u);
                        const auto mL0Canopy = rgbAt(roH, 13u, 13u);
                        const auto mL0Empty = rgbAt(roH, 2u, 15u);
                        const auto mL1Solid = rgbAt(roH, 24u, 7u);

                        std::printf("world_depth_test: %s Suite11.3 height_clipmap(sh=%d) bare=(%u,%u,%u) can=(%u,%u,%u) hi=(%u,%u,%u) mL0S=(%u,%u,%u) mL0C=(%u,%u,%u) mL0E=(%u,%u,%u) mL1S=(%u,%u,%u)\n",
                                    backendName, shadowsEnabled ? 1 : 0,
                                    cBare[0], cBare[1], cBare[2],
                                    cCan[0], cCan[1], cCan[2],
                                    cHi[0], cHi[1], cHi[2],
                                    mL0Solid[0], mL0Solid[1], mL0Solid[2],
                                    mL0Canopy[0], mL0Canopy[1], mL0Canopy[2],
                                    mL0Empty[0], mL0Empty[1], mL0Empty[2],
                                    mL1Solid[0], mL1Solid[1], mL1Solid[2]);

                        CHECK(cBare[0] + cBare[1] + cBare[2] > 120u);
                        CHECK(cCan[1] > cBare[1] + 20u);                                                // Canopy highlight greener than bare ground
                        CHECK(cHi[0] > cBare[0] + 10u || cHi[1] > cBare[1] + 10u);                      // Higher solid elevation differs from y=0
                        CHECK(mL0Solid[0] > 180u && mL0Solid[1] > 150u);                                // High solid plateau in L0 minimap
                        CHECK(mL0Canopy[1] > mL0Canopy[0] + 60u && mL0Canopy[1] > mL0Canopy[2] + 40u);  // Canopy-only green
                        CHECK(mL0Empty[0] < 25u && mL0Empty[1] < 25u && mL0Empty[2] < 35u);             // Empty sentinel dark
                        CHECK(mL1Solid[0] > 180u && mL1Solid[1] > 150u);                                // High solid plateau in L1 minimap
                    }
                    hmapPipe.OnDeactivate();
                }

                // 11.3d: shadows=false + ao=off across ALL 5 new debug views -> 0 validation errors/warnings + clean fallbacks.
                {
                    TitanWorldPipeline offPipe;
                    CHECK(h->UploadHeap(offPipe, sceneHeap));
                    const auto [gx, gy] = pixelAtWorld(0.0f, 0.0f, -5.0f);
                    constexpr std::array<const char*, 5> kTier2Views{{"direct_shadow", "vsm_pages", "height_clipmap", "cortao", "bent_normal"}};
                    for (size_t i = 0u; i < kTier2Views.size(); ++i) {
                        const std::string cfg = std::string(R"({"shadows":false,"ao":"off","debugView":")") +
                                                kTier2Views[i] +
                                                R"(","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})";
                        CHECK(offPipe.Configure(cfg));
                        FrameReadout ro{};
                        CHECK(runTitanFrame(offPipe, 1150u, sun45, i == 0u ? std::span<const luciora_terrain_section_desc>(commonSecs) : std::span<const luciora_terrain_section_desc>{},
                                            commonVis, false, 0u, nullptr, ro));
                        const auto gRgb = rgbAt(ro, gx, gy);
                        const auto skyRgb = rgbAt(ro, 32u, 58u);
                        CHECK(skyRgb[0] < 30u && skyRgb[2] > skyRgb[0]);
                        if (i == 0u || i == 3u) {
                            // direct_shadow and cortao fall back to white (1.0) on geometry.
                            CHECK(gRgb[0] == 255u && gRgb[1] == 255u && gRgb[2] == 255u);
                        } else if (i == 1u) {
                            // vsm_pages falls back to dark magenta/gray when VSM is inactive.
                            CHECK(gRgb[0] < 100u && gRgb[1] < 50u && gRgb[2] < 100u);
                        } else if (i == 4u) {
                            // bent_normal falls back to neutral gray (0.5).
                            CHECK(std::abs(int(gRgb[0]) - 128) <= 2 &&
                                  std::abs(int(gRgb[1]) - 128) <= 2 &&
                                  std::abs(int(gRgb[2]) - 128) <= 2);
                        } else {
                            // height_clipmap still builds and shades geometry non-black.
                            CHECK(gRgb[0] + gRgb[1] + gRgb[2] > 100u);
                        }
                    }
                    offPipe.OnDeactivate();
                }
            }
        }

        // ---------------------------------------------------------------------
        // Suite 12: Persistent Cluster Buffer Caching, Zero-Leak Scratch Packing,
        // Multi-Rect Heightmap Readback, Buffer Growth Retirement, & 24-Frame
        // TitanWorldPipeline Stability (D3D12 + Vulkan validation)
        // ---------------------------------------------------------------------
        {
            auto& device = h->DeviceCtx->GetDevice();
            constexpr uint32_t kWhiteDim = 16u;
            luciora_gpu_texture whiteTex{};
            whiteTex.Owner = h->FakeOwner;
            whiteTex.Live = true;
            whiteTex.Desc = {.Dim = radray::gpu::TextureDimension::Dim2D,
                             .Width = kWhiteDim,
                             .Height = kWhiteDim,
                             .ArrayLayers = 1u,
                             .MipLevels = 1u,
                             .Format = radray::gpu::TextureFormat::RGBA8_UNORM,
                             .Usage = radray::gpu::TextureUse::Resource | radray::gpu::TextureUse::CopyDestination};
            whiteTex.Texture = radray::GpuTexture::Create(device, whiteTex.Desc).Release();
            CHECK(whiteTex.Texture);

            {
                TitanWorldPipeline uploadPipe;
                const std::vector<uint8_t> whitePixels(size_t{kWhiteDim} * kWhiteDim * 4u, 255u);
                std::vector<radray::byte> cmds;
                std::vector<radray::byte> upData;
                AppendBytes(upData, whitePixels.data(), whitePixels.size());
                struct WireUploadCmd {
                    uint32_t Op, Size;
                    luciora_gpu_texture* Id;
                    uint32_t Mip, Layer, X, Y, W, H;
                    uint32_t Pitch, Reserved;
                    uint64_t Offset;
                } ucmd{4u, sizeof(WireUploadCmd), &whiteTex, 0u, 0u, 0u, 0u, kWhiteDim, kWhiteDim, kWhiteDim * 4u, 0u, 0u};
                AppendPod(cmds, ucmd);
                CHECK(h->ExecuteBatch(uploadPipe, cmds, upData, false, false, UINT32_MAX, nullptr));
                uploadPipe.OnDeactivate();
            }

            auto makeFlatQuad = [](float x0, float x1, float z0, float z1, float y, uint8_t shade = 255u) {
                return QuadSpec{
                    .Pos = {{{x0, y, z1}, {x1, y, z1}, {x1, y, z0}, {x0, y, z0}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = shade,
                    .G = shade,
                    .B = shade,
                    .Alpha = 255u};
            };

            auto makeS12Section = [&](std::vector<uint8_t>& heapBytes,
                                      uint32_t sectionId,
                                      const std::array<int32_t, 3>& origin,
                                      std::span<const QuadSpec> quads,
                                      luciora_terrain_section_desc& outSec,
                                      luciora_terrain_layer layerKind = LUCIORA_SOLID) -> bool {
                return AppendSectionToHeap(
                    heapBytes, sectionId, origin, layerKind,
                    LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, false, quads, 1u, outSec);
            };

            auto pixelAtWorldCam = [](float wx, float wy, float wz, float camX, float camY, float camZ) -> std::pair<uint32_t, uint32_t> {
                const float rx = wx - camX;
                const float ry = wy - camY;
                const float rz = wz - camZ;
                const float d = -rz;
                const float ndcX = rx / d;
                const float ndcY = ry / d;
                return {
                    static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kWidth), 0.0f, float(kWidth - 1u))),
                    static_cast<uint32_t>(std::clamp((ndcY * 0.5f + 0.5f) * float(kHeight), 0.0f, float(kHeight - 1u)))};
            };

            auto rgbAt = [](const FrameReadout& ro, uint32_t px, uint32_t py) -> std::array<uint8_t, 3> {
                const size_t idx = (size_t{py} * kWidth + px) * 4u;
                return {ro.Color[idx + 0u], ro.Color[idx + 1u], ro.Color[idx + 2u]};
            };

            // 12.1: 24 consecutive frames on TitanWorldPipeline exercising:
            //  - Stationary VSM + VisibleCluster persistent cache hits (identical shadow readback, 0 rebuilds)
            //  - Tower add/remove dirty invalidation & immediate shadow update
            //  - >64 KiB cluster burst forcing power-of-2 growth (64 KiB -> 128 KiB) + safe FrameSlot retirement
            //  - Camera translation crossing outer-cascade boundary + multi-dirty-section flight churn
            //  - shadows=false -> shadows=true recovery & post-recovery stationary cache hits
            {
                std::vector<uint8_t> s12Heap;
                luciora_terrain_section_desc groundW{}, groundE{}, towerSolid{}, towerCutout{}, templateTile{};
                const auto qGroundW = makeFlatQuad(-16.0f, 0.0f, -16.0f, 0.0f, 0.0f, 220u);
                const auto qGroundE = makeFlatQuad(0.0f, 16.0f, -16.0f, 0.0f, 0.0f, 220u);
                const QuadSpec qTowerTop = makeFlatQuad(-1.0f, 1.0f, -2.5f, -0.5f, 4.0f, 220u);
                const QuadSpec qTowerFront{
                    .Pos = {{{-1.0f, 0.0f, -0.5f}, {1.0f, 0.0f, -0.5f}, {1.0f, 4.0f, -0.5f}, {-1.0f, 4.0f, -0.5f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 220u,
                    .G = 220u,
                    .B = 220u,
                    .Alpha = 255u};
                const QuadSpec towerQuads[]{qTowerTop, qTowerFront};
                const auto qCutoutCanopy = makeFlatQuad(4.0f, 8.0f, -8.0f, -4.0f, 5.0f, 200u);
                const auto qTemplate = makeFlatQuad(0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 200u);

                CHECK(makeS12Section(s12Heap, 1u, {-16, 0, -16}, {&qGroundW, 1u}, groundW, LUCIORA_SOLID));
                CHECK(makeS12Section(s12Heap, 2u, {0, 0, -16}, {&qGroundE, 1u}, groundE, LUCIORA_SOLID));
                CHECK(makeS12Section(s12Heap, 3u, {-1, 0, -3}, towerQuads, towerSolid, LUCIORA_SOLID));
                CHECK(makeS12Section(s12Heap, 4u, {4, 5, -8}, {&qCutoutCanopy, 1u}, towerCutout, LUCIORA_CUTOUT));
                CHECK(makeS12Section(s12Heap, 5u, {0, 0, 0}, {&qTemplate, 1u}, templateTile, LUCIORA_SOLID));
                CHECK(s12Heap.size() <= h->HeapBuf.Size);

                auto makeClonedSection = [&](uint32_t id, int32_t ox, int32_t oy, int32_t oz) {
                    luciora_terrain_section_desc s = templateTile;
                    s.section_id = id;
                    s.origin[0] = ox;
                    s.origin[1] = oy;
                    s.origin[2] = oz;
                    return s;
                };

                TitanWorldPipeline pipe;
                CHECK(h->UploadHeap(pipe, s12Heap));
                const char* shadowCfg =
                    R"({"debugView":"direct_shadow","shadows":true,"vsmCascades":4,"pcss":true,"contactShadows":true,"horizonShadows":true,"ao":"cortao","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})";
                const char* motionVectorsCfg =
                    R"({"debugView":"motion_vectors","shadows":true,"vsmCascades":4,"pcss":true,"contactShadows":true,"horizonShadows":true,"ao":"cortao","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})";
                const char* shadowsOffCfg =
                    R"({"debugView":"direct_shadow","shadows":false,"ao":"cortao","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})";
                CHECK(pipe.Configure(shadowCfg));

                const float sun45[3]{0.0f, 0.70710678f, 0.70710678f};
                bool hasPrevTemporal = false;
                std::array<double, 3> prevCamPos{};
                luciora_world_view_desc lastView{};
                luciora_environment_desc lastEnv{};
                auto runS12Frame = [&](uint64_t epoch,
                                       std::array<double, 3> camPos,
                                       std::span<const luciora_terrain_section_desc> updates,
                                       std::span<const uint32_t> removed,
                                       std::span<const uint32_t> visible,
                                       bool includeCutoutDraw,
                                       FrameReadout& outRo) -> bool {
                    std::vector<radray::byte> cmds;
                    struct PhaseCmd {
                        uint32_t Op, Size, Phase, Reserved;
                    } p{25u, sizeof(PhaseCmd), 1u, 0u};
                    AppendPod(cmds, p);

                    luciora_world_view_desc view = MakeBaseView();
                    for (uint32_t a = 0u; a < 3u; ++a) {
                        const int32_t block = static_cast<int32_t>(std::floor(camPos[a]));
                        view.camera_block[a] = block;
                        view.camera_fraction[a] = std::min(static_cast<float>(camPos[a] - double(block)),
                                                           std::nextafter(1.0f, 0.0f));
                        if (!(view.camera_fraction[a] >= 0.0f && view.camera_fraction[a] < 1.0f)) {
                            return false;
                        }
                    }
                    lastView = view;
                    WorldFrameContext ctx{};
                    ctx.Block = &whiteTex;
                    ctx.Lightmap = &h->LightTex;
                    ctx.MainDepth = &h->DepthTex;
                    ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                    ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                    ctx.AtlasSamplerFormat = 0u;
                    ctx.AtlasSampling = {0u, 1u, 0.0f, 1u};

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

                    const uint32_t updatedBytes = static_cast<uint32_t>(updates.size() * sizeof(luciora_terrain_section_desc));
                    const uint32_t visibleBytes = static_cast<uint32_t>(visible.size() * sizeof(uint32_t));
                    const uint32_t removedBytes = static_cast<uint32_t>(removed.size() * sizeof(uint32_t));
                    const uint32_t zero = 0u;
                    std::vector<radray::byte> deltaPayload;
                    AppendPod(deltaPayload, updatedBytes);
                    AppendPod(deltaPayload, visibleBytes);
                    AppendPod(deltaPayload, removedBytes);
                    AppendPod(deltaPayload, zero);
                    if (updatedBytes) AppendBytes(deltaPayload, updates.data(), updatedBytes);
                    if (visibleBytes) AppendBytes(deltaPayload, visible.data(), visibleBytes);
                    if (removedBytes) AppendBytes(deltaPayload, removed.data(), removedBytes);

                    luciora_environment_desc envDesc{};
                    envDesc.struct_size = sizeof(envDesc);
                    envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                    std::copy_n(sun45, 3u, envDesc.sun_direction);
                    std::copy_n(view.projection, 16u, envDesc.unjittered_projection);
                    std::copy_n(view.projection, 16u, envDesc.prev_unjittered_projection);
                    std::copy_n(view.view_rotation, 16u, envDesc.prev_view_rotation);
                    const double dx = prevCamPos[0] - camPos[0];
                    const double dy = prevCamPos[1] - camPos[1];
                    const double dz = prevCamPos[2] - camPos[2];
                    const bool temporal = hasPrevTemporal && (dx * dx + dy * dy + dz * dz) < 1024.0;
                    if (temporal) {
                        envDesc.prev_camera_delta[0] = static_cast<float>(dx);
                        envDesc.prev_camera_delta[1] = static_cast<float>(dy);
                        envDesc.prev_camera_delta[2] = static_cast<float>(dz);
                    }
                    envDesc.has_temporal_history = temporal ? 1u : 0u;
                    prevCamPos = camPos;
                    hasPrevTemporal = true;
                    lastEnv = envDesc;
                    std::vector<radray::byte> envPayload;
                    AppendPod(envPayload, envDesc);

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
                    appendChunk(4u, envPayload);

                    struct SceneEnvelope {
                        uint32_t Op, TotalSize;
                        uint64_t Epoch;
                        uint32_t Options, ChunkCount;
                        int64_t Now, Fade;
                    } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, 0u, 4u, 1000, 0};
                    AppendPod(cmds, env);
                    cmds.insert(cmds.end(), sceneBody.begin(), sceneBody.end());

                    wire::Pass pass{};
                    pass.Opcode = 28u;
                    pass.Size = sizeof(wire::Pass) + 2u * sizeof(wire::Attachment);
                    pass.Colors = 1u;
                    pass.Depth = 1u;
                    pass.Area = {0, 0, kWidth, kHeight};
                    AppendPod(cmds, pass);

                    wire::Attachment colorAtt{};
                    colorAtt.View = {&h->ColorTex, 0u, 0u};
                    colorAtt.Clear = 1u;
                    colorAtt.Value = {{0.05f, 0.1f, 0.25f, 1.0f}};
                    AppendPod(cmds, colorAtt);

                    wire::Attachment depthAtt{};
                    depthAtt.View = {&h->DepthTex, 0u, 0u};
                    depthAtt.Clear = 1u;
                    depthAtt.Value = {{0.0f, 0.0f, 0.0f, 0.0f}};
                    AppendPod(cmds, depthAtt);

                    auto appendTerrainLayer = [&](uint32_t layerCode) {
                        WorldDraw domain{};
                        domain.Opcode = 27u;
                        domain.Size = sizeof(WorldDraw);
                        domain.Domain = LUCIORA_WORLD_LIT;
                        domain.Layer = layerCode;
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
                        d.Kind = 3u;
                        d.Count = 1u;
                        d.Instances = 1u;
                        d.Scissor = {0, 0, kWidth, kHeight};
                        d.Bindings = 2u;
                        AppendPod(cmds, d);

                        wire::Binding bAtlas{};
                        bAtlas.Resource = reinterpret_cast<uint64_t>(&whiteTex);
                        bAtlas.Kind = 5u;
                        bAtlas.Format = 0u;
                        bAtlas.Slot = 0u;
                        bAtlas.Routing = 0u;
                        bAtlas.Sampling = {0u, 1u, 0.0f, 1u};
                        AppendPod(cmds, bAtlas);

                        wire::Binding bLight{};
                        bLight.Resource = reinterpret_cast<uint64_t>(&h->LightTex);
                        bLight.Kind = 5u;
                        bLight.Format = 12u;
                        bLight.Slot = 1u;
                        bLight.Routing = 0u;
                        bLight.Sampling = {0u, 1u, 0.0f, 1u};
                        AppendPod(cmds, bLight);
                    };

                    appendTerrainLayer(1u);
                    if (includeCutoutDraw) appendTerrainLayer(2u);

                    struct EndPass {
                        uint32_t Op, Size;
                    } ep{13u, sizeof(EndPass)};
                    AppendPod(cmds, ep);

                    struct PhaseEnd {
                        uint32_t Op, Size, Phase, Reserved;
                    } pe{25u, sizeof(PhaseEnd), 2u, 0u};
                    AppendPod(cmds, pe);

                    return h->ExecuteBatch(pipe, cmds, {}, true, false, UINT32_MAX, &outRo);
                };

                const auto [probeX, probeY] = pixelAtWorldCam(0.0f, 0.0f, -5.0f, 0.0f, 1.5f, 0.0f);
                const auto [openX, openY] = pixelAtWorldCam(-5.0f, 0.0f, -5.0f, 0.0f, 1.5f, 0.0f);
                const std::array<luciora_terrain_section_desc, 2> baseSecs{groundW, groundE};
                const std::array<uint32_t, 2> baseVis{1u, 2u};
                const std::array<uint32_t, 3> visWithCutout{1u, 2u, 4u};

                // Frames 0..4: stationary ground -> initial build on frame 0, exact cache hits on frames 1..4.
                FrameReadout roStationaryRef{};
                for (uint32_t f = 0u; f < 5u; ++f) {
                    FrameReadout ro{};
                    CHECK(runS12Frame(1200u, {0.0, 1.5, 0.0},
                                      f == 0u ? std::span<const luciora_terrain_section_desc>(baseSecs) : std::span<const luciora_terrain_section_desc>{},
                                      {}, baseVis, false, ro));
                    CHECK(lastView.camera_block[0] == 0 && lastView.camera_block[1] == 1 && lastView.camera_block[2] == 0);
                    CHECK(lastView.camera_fraction[0] == 0.0f && lastView.camera_fraction[1] == 0.5f && lastView.camera_fraction[2] == 0.0f);
                    if (f == 0u) {
                        roStationaryRef = ro;
                        CHECK(lastEnv.has_temporal_history == 0u);
                        CHECK(pipe.Vsm().StaticClusterRebuildCount() == 1u);
                        CHECK(!pipe.Vsm().WasStaticClusterCacheHitThisFrame());
                        CHECK(pipe.VisibleClusterUploadCount() == 1u);
                        CHECK(rgbAt(ro, probeX, probeY)[0] > 220u);
                    } else {
                        CHECK(lastEnv.has_temporal_history == 1u);
                        CHECK(lastEnv.prev_camera_delta[0] == 0.0f && lastEnv.prev_camera_delta[1] == 0.0f && lastEnv.prev_camera_delta[2] == 0.0f);
                        CHECK(pipe.Vsm().StaticClusterRebuildCount() == 1u);
                        CHECK(pipe.Vsm().WasStaticClusterCacheHitThisFrame());
                        CHECK(pipe.VisibleClusterUploadCount() == 1u);
                        CHECK(ro.Color == roStationaryRef.Color);
                    }
                }

                // Frames 5..7: add solid + cutout towers -> immediate VSM rebuild + darkened shadow,
                // then stationary cache hits on frames 6..7 with identical shadow output.
                const std::array<luciora_terrain_section_desc, 2> addTowers{towerSolid, towerCutout};
                FrameReadout roShadowRef{};
                for (uint32_t f = 5u; f < 8u; ++f) {
                    FrameReadout ro{};
                    CHECK(runS12Frame(1200u, {0.0, 1.5, 0.0},
                                      f == 5u ? std::span<const luciora_terrain_section_desc>(addTowers) : std::span<const luciora_terrain_section_desc>{},
                                      {}, visWithCutout, true, ro));
                    const auto cProbe = rgbAt(ro, probeX, probeY);
                    const auto cOpen = rgbAt(ro, openX, openY);
                    CHECK(cProbe[0] < 40u);
                    CHECK(cOpen[0] > 220u);
                    if (f == 5u) {
                        roShadowRef = ro;
                        CHECK(pipe.Vsm().StaticClusterRebuildCount() == 2u);
                        CHECK(!pipe.Vsm().WasStaticClusterCacheHitThisFrame());
                        CHECK(pipe.VisibleClusterUploadCount() == 2u);
                    } else {
                        CHECK(pipe.Vsm().StaticClusterRebuildCount() == 2u);
                        CHECK(pipe.Vsm().WasStaticClusterCacheHitThisFrame());
                        CHECK(pipe.VisibleClusterUploadCount() == 2u);
                        CHECK(ro.Color == roShadowRef.Color);
                    }
                }

                // Frames 8..9: remove solid tower -> immediate VSM rebuild and ground returns to lit.
                const std::array<uint32_t, 1> removeSolidTower{3u};
                for (uint32_t f = 8u; f < 10u; ++f) {
                    FrameReadout ro{};
                    CHECK(runS12Frame(1200u, {0.0, 1.5, 0.0}, {},
                                      f == 8u ? std::span<const uint32_t>(removeSolidTower) : std::span<const uint32_t>{},
                                      visWithCutout, true, ro));
                    CHECK(rgbAt(ro, probeX, probeY)[0] > 220u);
                    if (f == 8u) {
                        CHECK(pipe.Vsm().StaticClusterRebuildCount() == 3u);
                        CHECK(!pipe.Vsm().WasStaticClusterCacheHitThisFrame());
                    } else {
                        CHECK(pipe.Vsm().StaticClusterRebuildCount() == 3u);
                        CHECK(pipe.Vsm().WasStaticClusterCacheHitThisFrame());
                    }
                }

                // Frames 10..11: add 1,080 extra sections (> 64 KiB cluster payload) to force power-of-2
                // buffer growth (64 KiB -> 128 KiB) and FrameSlot old-buffer retirement across all 3 buffers.
                constexpr uint32_t kBurstCount = 1080u;
                std::vector<luciora_terrain_section_desc> burstSecs;
                burstSecs.reserve(kBurstCount);
                std::vector<uint32_t> burstVis(visWithCutout.begin(), visWithCutout.end());
                burstVis.reserve(burstVis.size() + kBurstCount);
                for (uint32_t i = 0u; i < kBurstCount; ++i) {
                    const uint32_t id = 100u + i;
                    const int32_t ox = -64 + static_cast<int32_t>(i % 32u) * 4;
                    const int32_t oz = -160 + static_cast<int32_t>(i / 32u) * 4;
                    burstSecs.push_back(makeClonedSection(id, ox, -4, oz));
                    burstVis.push_back(id);
                }
                const uint64_t capBeforeVis = pipe.VisibleClusterCapacity();
                const uint64_t capBeforeVsm = pipe.Vsm().StaticClusterCapacity();
                CHECK(capBeforeVis == (64u << 10) && capBeforeVsm == (64u << 10));
                {
                    FrameReadout ro10{}, ro11{};
                    CHECK(runS12Frame(1200u, {0.0, 1.5, 0.0}, burstSecs, {}, burstVis, true, ro10));
                    CHECK(pipe.VisibleClusterCapacity() >= (128u << 10) && std::has_single_bit(pipe.VisibleClusterCapacity()));
                    CHECK(pipe.Vsm().StaticClusterCapacity() >= (128u << 10) && std::has_single_bit(pipe.Vsm().StaticClusterCapacity()));
                    CHECK(pipe.Heightmap().SplatClusterCapacity() >= (128u << 10) && std::has_single_bit(pipe.Heightmap().SplatClusterCapacity()));
                    const uint64_t rebuildsAfterBurst = pipe.Vsm().StaticClusterRebuildCount();
                    const uint64_t uploadsAfterBurst = pipe.VisibleClusterUploadCount();
                    CHECK(rebuildsAfterBurst == 4u);

                    CHECK(runS12Frame(1200u, {0.0, 1.5, 0.0}, {}, {}, burstVis, true, ro11));
                    CHECK(pipe.Vsm().StaticClusterRebuildCount() == rebuildsAfterBurst);
                    CHECK(pipe.Vsm().WasStaticClusterCacheHitThisFrame());
                    CHECK(pipe.VisibleClusterUploadCount() == uploadsAfterBurst);
                }

                // Frames 12..17: camera translation crossing outer-cascade boundary (+8 m/frame = +48 m)
                // combined with multi-dirty-section updates and removals each frame. Verify floor-split
                // camera coords, prev_camera_delta == -8 m, and GPU terrain motion vectors on step 0.
                CHECK(pipe.Configure(motionVectorsCfg));
                const uint64_t rebuildsBeforeFlight = pipe.Vsm().StaticClusterRebuildCount();
                for (uint32_t step = 0u; step < 6u; ++step) {
                    const int32_t camX = static_cast<int32_t>((step + 1u) * 8u);
                    std::vector<luciora_terrain_section_desc> flightUpdates;
                    flightUpdates.push_back(makeClonedSection(2000u + step * 2u, camX + 4, 2, -20));
                    flightUpdates.push_back(makeClonedSection(2001u + step * 2u, camX - 12, 4, -28));
                    std::vector<uint32_t> flightRemoved;
                    if (step > 0u) {
                        flightRemoved.push_back(2000u + (step - 1u) * 2u);
                    }
                    FrameReadout ro{};
                    CHECK(runS12Frame(1200u, {double(camX), 1.5, 0.0}, flightUpdates, flightRemoved, baseVis, false, ro));
                    CHECK(lastView.camera_block[0] == camX && lastView.camera_block[1] == 1 && lastView.camera_block[2] == 0);
                    CHECK(lastView.camera_fraction[0] == 0.0f && lastView.camera_fraction[1] == 0.5f && lastView.camera_fraction[2] == 0.0f);
                    CHECK(lastEnv.has_temporal_history == 1u);
                    CHECK(lastEnv.prev_camera_delta[0] == -8.0f && lastEnv.prev_camera_delta[1] == 0.0f && lastEnv.prev_camera_delta[2] == 0.0f);
                    if (step == 0u) {
                        const auto mv0 = rgbAt(ro, probeX, probeY);
                        CHECK(mv0[0] < 16u && mv0[1] >= 124u && mv0[1] <= 132u);
                    }
                }
                CHECK(pipe.Vsm().StaticClusterRebuildCount() > rebuildsBeforeFlight);

                // Frames 18..20: shadows=false for 2 frames (invalidating VSM cache; frame 18's 48 m
                // jump back to origin disables temporal history per WorldScene 32 m threshold), then
                // shadows=true recovery back at origin with towerSolid restored.
                CHECK(pipe.Configure(shadowsOffCfg));
                for (uint32_t f = 18u; f < 20u; ++f) {
                    FrameReadout ro{};
                    CHECK(runS12Frame(1200u, {0.0, 1.5, 0.0},
                                      f == 18u ? std::span<const luciora_terrain_section_desc>(&towerSolid, 1u) : std::span<const luciora_terrain_section_desc>{},
                                      {}, visWithCutout, true, ro));
                    if (f == 18u) {
                        CHECK(lastEnv.has_temporal_history == 0u);
                        CHECK(lastEnv.prev_camera_delta[0] == 0.0f && lastEnv.prev_camera_delta[1] == 0.0f && lastEnv.prev_camera_delta[2] == 0.0f);
                    } else {
                        CHECK(lastEnv.has_temporal_history == 1u);
                        CHECK(lastEnv.prev_camera_delta[0] == 0.0f && lastEnv.prev_camera_delta[1] == 0.0f && lastEnv.prev_camera_delta[2] == 0.0f);
                    }
                    const auto cOff = rgbAt(ro, probeX, probeY);
                    CHECK(cOff[0] == 255u && cOff[1] == 255u && cOff[2] == 255u);
                }
                CHECK(pipe.Configure(shadowCfg));
                const uint64_t rebuildsBeforeRecovery = pipe.Vsm().StaticClusterRebuildCount();
                FrameReadout roRecover{};
                CHECK(runS12Frame(1200u, {0.0, 1.5, 0.0}, {}, {}, visWithCutout, true, roRecover));
                CHECK(pipe.Vsm().StaticClusterRebuildCount() == rebuildsBeforeRecovery + 1u);
                CHECK(!pipe.Vsm().WasStaticClusterCacheHitThisFrame());
                CHECK(rgbAt(roRecover, probeX, probeY)[0] < 40u);
                CHECK(rgbAt(roRecover, openX, openY)[0] > 220u);

                // Frames 21..23: post-recovery stationary cache hits (identical readback, 0 rebuilds).
                const uint64_t uploadsAfterRecovery = pipe.VisibleClusterUploadCount();
                for (uint32_t f = 21u; f < 24u; ++f) {
                    FrameReadout ro{};
                    CHECK(runS12Frame(1200u, {0.0, 1.5, 0.0}, {}, {}, visWithCutout, true, ro));
                    CHECK(pipe.Vsm().StaticClusterRebuildCount() == rebuildsBeforeRecovery + 1u);
                    CHECK(pipe.Vsm().WasStaticClusterCacheHitThisFrame());
                    CHECK(pipe.VisibleClusterUploadCount() == uploadsAfterRecovery);
                    CHECK(ro.Color == roRecover.Color);
                }
                std::printf("world_depth_test: %s Suite12.1 24-frame pipeline PASS (vsmRebuilds=%llu visUploads=%llu caps=%llu/%llu/%llu)\n",
                            backendName,
                            static_cast<unsigned long long>(pipe.Vsm().StaticClusterRebuildCount()),
                            static_cast<unsigned long long>(pipe.VisibleClusterUploadCount()),
                            static_cast<unsigned long long>(pipe.VisibleClusterCapacity()),
                            static_cast<unsigned long long>(pipe.Vsm().StaticClusterCapacity()),
                            static_cast<unsigned long long>(pipe.Heightmap().SplatClusterCapacity()));
                pipe.OnDeactivate();
            }

            // 12.2: TitanHeightmap multi-dirty-rect update exact RG16_FLOAT clipmap readback across
            // solid & cutout towers (add, stationary skip, remove, resize) exercising CollectResidentRects2D.
            {
                auto decodeHalf = [](uint16_t bits) noexcept -> float {
                    const uint32_t sign = (uint32_t(bits) & 0x8000u) << 16u;
                    const uint32_t exp = (uint32_t(bits) >> 10u) & 0x1Fu;
                    const uint32_t mant = uint32_t(bits) & 0x03FFu;
                    uint32_t fBits = 0u;
                    if (exp == 0u) {
                        if (mant == 0u) {
                            fBits = sign;
                        } else {
                            float val = std::ldexp(static_cast<float>(mant), -24);
                            return sign ? -val : val;
                        }
                    } else if (exp == 31u) {
                        fBits = sign | 0x7F800000u | (mant << 13u);
                    } else {
                        fBits = sign | ((exp + 112u) << 23u) | (mant << 13u);
                    }
                    float out = 0.0f;
                    std::memcpy(&out, &fBits, sizeof(out));
                    return out;
                };

                constexpr uint32_t kHmW = shaders::kTitanHmapAtlasWidth;
                constexpr uint32_t kHmH = shaders::kTitanHmapAtlasHeight;
                const uint64_t hmRowBytes = uint64_t{kHmW} * 4u;  // RG16_FLOAT
                const uint64_t hmPitchAlign = std::lcm(uint64_t{4u}, std::max<uint64_t>(4u, h->Pipeline->Luisa().Caps().TextureDataPitchAlignment));
                const uint64_t hmPitch = (hmRowBytes + hmPitchAlign - 1u) / hmPitchAlign * hmPitchAlign;
                const uint64_t hmRbBytes = hmPitch * kHmH;
                auto rbHmap = device
                                  .CreateBuffer({.Size = hmRbBytes,
                                                 .Memory = radray::gpu::MemoryType::HostReadBack,
                                                 .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                  .Release();
                CHECK(rbHmap);

                std::vector<uint8_t> hmHeap;
                std::vector<luciora_terrain_section_desc> baseGround;
                uint32_t hmSecId = 1u;
                for (int32_t gz = -64; gz < 64; gz += 16) {
                    for (int32_t gx = -64; gx < 64; gx += 16) {
                        const auto q = makeFlatQuad(float(gx), float(gx + 16), float(gz), float(gz + 16), 0.0f);
                        luciora_terrain_section_desc s{};
                        CHECK(makeS12Section(hmHeap, hmSecId++, {gx, 0, gz}, {&q, 1u}, s, LUCIORA_SOLID));
                        baseGround.push_back(s);
                    }
                }
                luciora_terrain_section_desc sSolidA{}, sSolidB{}, sSolidC{}, sCutA{}, sCutB{}, sCutOverlap{}, sSolidAResized{};
                const auto qSA = makeFlatQuad(-40.0f, -34.0f, -40.0f, -34.0f, 14.0f);
                const auto qSB = makeFlatQuad(20.0f, 26.0f, -32.0f, -26.0f, 28.0f);
                const auto qSC = makeFlatQuad(-28.0f, -22.0f, 24.0f, 30.0f, 42.0f);
                const auto qCA = makeFlatQuad(28.0f, 34.0f, 20.0f, 26.0f, 12.0f);
                const auto qCB = makeFlatQuad(-44.0f, -38.0f, 8.0f, 14.0f, 24.0f);
                const auto qCO = makeFlatQuad(-40.0f, -34.0f, -40.0f, -34.0f, 36.0f);  // Cutout canopy above SolidA
                const auto qSAResized = makeFlatQuad(-40.0f, -34.0f, -40.0f, -34.0f, 50.0f);

                const uint32_t idSolidA = hmSecId++;
                const uint32_t idSolidB = hmSecId++;
                const uint32_t idSolidC = hmSecId++;
                const uint32_t idCutA = hmSecId++;
                const uint32_t idCutB = hmSecId++;
                const uint32_t idCutOverlap = hmSecId++;
                CHECK(makeS12Section(hmHeap, idSolidA, {-40, 14, -40}, {&qSA, 1u}, sSolidA, LUCIORA_SOLID));
                CHECK(makeS12Section(hmHeap, idSolidB, {20, 28, -32}, {&qSB, 1u}, sSolidB, LUCIORA_SOLID));
                CHECK(makeS12Section(hmHeap, idSolidC, {-28, 42, 24}, {&qSC, 1u}, sSolidC, LUCIORA_SOLID));
                CHECK(makeS12Section(hmHeap, idCutA, {28, 12, 20}, {&qCA, 1u}, sCutA, LUCIORA_CUTOUT));
                CHECK(makeS12Section(hmHeap, idCutB, {-44, 24, 8}, {&qCB, 1u}, sCutB, LUCIORA_CUTOUT));
                CHECK(makeS12Section(hmHeap, idCutOverlap, {-40, 36, -40}, {&qCO, 1u}, sCutOverlap, LUCIORA_CUTOUT));
                CHECK(makeS12Section(hmHeap, idSolidA, {-40, 50, -40}, {&qSAResized, 1u}, sSolidAResized, LUCIORA_SOLID));

                luciora_gpu_buffer hmPageBuf{};
                hmPageBuf.Owner = h->FakeOwner;
                hmPageBuf.Live = true;
                hmPageBuf.Usage = LUCIORA_GPU_BUFFER_TEXEL | LUCIORA_GPU_BUFFER_COPY_DST;
                hmPageBuf.Size = std::max<uint64_t>(256u, (hmHeap.size() + 15u) & ~uint64_t{15u});
                hmPageBuf.Gpu = radray::GpuBuffer::Create(
                                    device,
                                    {.Size = hmPageBuf.Size,
                                     .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination})
                                    .Release();
                CHECK(hmPageBuf.Gpu);

                auto makeHmScene = [&](uint64_t ep,
                                       std::span<const luciora_terrain_section_desc> updates,
                                       std::span<const uint32_t> removed) {
                    luciora_world_view_desc view = MakeBaseView();
                    WorldFrameContext ctx{};
                    ctx.Block = &whiteTex;
                    ctx.Lightmap = &h->LightTex;
                    ctx.MainDepth = &h->DepthTex;
                    ctx.Capabilities = LUCIORA_CAP_RESIDENT_360_SCENE;
                    ctx.Takeover = LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT;
                    ctx.AtlasSamplerFormat = 0u;
                    ctx.AtlasSampling = {0u, 1u, 0.0f, 1u};
                    std::vector<radray::byte> corePayload;
                    AppendPod(corePayload, view);
                    Pad8(corePayload);
                    AppendPod(corePayload, ctx);
                    struct ResEntry {
                        uint64_t Id;
                        luciora_gpu_buffer* Buf;
                    };
                    std::vector<radray::byte> resPayload;
                    AppendPod(resPayload, ResEntry{1u, &hmPageBuf});
                    const uint32_t uBytes = static_cast<uint32_t>(updates.size() * sizeof(luciora_terrain_section_desc));
                    const uint32_t rBytes = static_cast<uint32_t>(removed.size() * sizeof(uint32_t));
                    const uint32_t zero = 0u;
                    std::vector<radray::byte> deltaPayload;
                    AppendPod(deltaPayload, uBytes);
                    AppendPod(deltaPayload, zero);
                    AppendPod(deltaPayload, rBytes);
                    AppendPod(deltaPayload, zero);
                    if (uBytes) AppendBytes(deltaPayload, updates.data(), uBytes);
                    if (rBytes) AppendBytes(deltaPayload, removed.data(), rBytes);
                    std::vector<radray::byte> body;
                    auto addChunk = [&](uint32_t tag, const std::vector<radray::byte>& pl) {
                        struct Hdr {
                            uint32_t Tag, Bytes;
                        } hdr{tag, static_cast<uint32_t>(pl.size())};
                        AppendPod(body, hdr);
                        body.insert(body.end(), pl.begin(), pl.end());
                        Pad8(body);
                    };
                    addChunk(1u, corePayload);
                    addChunk(2u, resPayload);
                    addChunk(3u, deltaPayload);
                    struct Env {
                        uint32_t Op, TotalSize;
                        uint64_t Epoch;
                        uint32_t Options, ChunkCount;
                        int64_t Now, Fade;
                    } env{26u, static_cast<uint32_t>(sizeof(Env) + body.size()), ep, 0u, 3u, 1000, 0};
                    std::vector<radray::byte> out;
                    AppendPod(out, env);
                    out.insert(out.end(), body.begin(), body.end());
                    return out;
                };

                struct HmCtx {
                    VisibleScene Scene;
                    TitanHeightmap Hmap;
                } hmCtx{};

                auto runHmStep = [&](const std::vector<radray::byte>& sceneBytes, bool uploadPage,
                                     std::vector<uint16_t>& outRg16) -> bool {
                    struct Step {
                        TestHarness* Harness{};
                        HmCtx* Ctx{};
                        luciora_gpu_buffer* PageBuf{};
                        std::span<const uint8_t> PageBytes;
                        std::span<const radray::byte> SceneBytes;
                        bool UploadPage{};
                        radray::gpu::Buffer* Rb{};
                        WorldRenderer World{};
                    } step{h.get(), &hmCtx, &hmPageBuf, hmHeap, sceneBytes, uploadPage, rbHmap.get(), {}};

                    TestFramePipeline::RunParams rp{};
                    rp.HookData = &step;
                    rp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot& slot) -> bool {
                        auto* st = static_cast<Step*>(ud);
                        auto& luisa = st->Harness->Pipeline->Luisa();
                        if (st->UploadPage) {
                            const auto ph = graph.ImportPersistentOwned(st->PageBuf->Gpu);
                            graph.UploadBuffer(ph, 0u, radray::RDGUploadSource::BorrowedBytes(std::as_bytes(st->PageBytes)));
                            graph.MarkOutput(ph);
                        }
                        if (!st->World.Capture(slot.GetMemoryResource(), st->SceneBytes, st->Ctx->Scene, st->Harness->FakeOwner, luisa)) {
                            return false;
                        }
                        FrameTextureImports imports{graph, slot, luisa.Caps()};
                        WorldGraph wg{graph, imports, luisa, {}, {}, {}, {}, nullptr};
                        CompiledWorldFrame frame{};
                        frame.Scene = &st->World;
                        TitanHeightmapOutputs hmOut{};
                        if (!st->Ctx->Hmap.Build(wg, frame, TitanHeightmapSettings{.AllowReadback = true}, hmOut) || !hmOut.Active) {
                            return false;
                        }
                        st->Ctx->Hmap.CommitState();
                        const auto dst = graph.ImportBuffer(st->Rb, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                        struct Cpy {
                            radray::RDGTextureHandle Src;
                            radray::RDGBufferHandle Dst;
                            radray::gpu::Texture* Img{};
                        };
                        auto cp = graph.AddCopyPass(
                            "Suite12.CopyHmap",
                            Cpy{hmOut.Clipmap, dst},
                            +[](const Cpy& d, radray::RDGCopyPassContext& c) noexcept {
                                const auto sl = c.ResolveBuffer(d.Dst);
                                auto& cmd = c.GetCommandBuffer();
                                cmd.CopyTextureToBuffer(sl.Buffer.Get(), sl.Offset, d.Img,
                                                        {0u, 1u, 0u, 1u, radray::gpu::TextureAspect::Color});
                                return cmd.IsValid();
                            },
                            +[](Cpy& d, radray::RDGPrepareContext& c) noexcept {
                                d.Img = &c.Resolve(d.Src);
                                return true;
                            });
                        cp.ReadTexture(hmOut.Clipmap, {0u, 1u, 0u, 1u}).WriteBuffer(dst);
                        graph.MarkOutput(dst);
                        return true;
                    };

                    h->Scheduler->BeginFrame();
                    h->Pipeline->Active = &rp;
                    const auto run = h->Scheduler->RunFrame();
                    h->Scheduler->WaitIdle();
                    h->Pipeline->Active = nullptr;
                    if (run == radray::FrameRunResult::DeviceLost || !rp.Ok) return false;
                    if (!rbHmap->InvalidateMappedRange({0u, hmRbBytes})) return false;
                    outRg16.assign(size_t{kHmW} * kHmH * 2u, 0u);
                    const auto* src = static_cast<const uint8_t*>(rbHmap->GetMappedData().Get());
                    for (uint32_t y = 0u; y < kHmH; ++y) {
                        std::memcpy(reinterpret_cast<uint8_t*>(outRg16.data()) + size_t{y} * hmRowBytes,
                                    src + size_t{y} * hmPitch, hmRowBytes);
                    }
                    return true;
                };

                auto sampleCell = [&](const std::vector<uint16_t>& rg16, uint32_t level, int32_t wx, int32_t wz) -> std::pair<float, float> {
                    const int32_t cx = (level == 0u) ? wx : ((wx >= 0) ? (wx / 2) : ((wx - 1) / 2));
                    const int32_t cz = (level == 0u) ? wz : ((wz >= 0) ? (wz / 2) : ((wz - 1) / 2));
                    const uint32_t tx = static_cast<uint32_t>(cx) & (shaders::kTitanHmapGridDim - 1u);
                    const uint32_t ty = static_cast<uint32_t>(cz) & (shaders::kTitanHmapGridDim - 1u);
                    const uint32_t px = level * shaders::kTitanHmapGridDim + tx;
                    const size_t idx = (size_t{ty} * kHmW + px) * 2u;
                    return {decodeHalf(rg16[idx + 0u]), decodeHalf(rg16[idx + 1u])};
                };

                auto nearHeight = [](float got, float expected) noexcept {
                    return std::abs(got - expected) <= 0.25f;
                };

                std::vector<uint16_t> rg;
                // Step 1: flat ground at y = 0.
                CHECK(runHmStep(makeHmScene(1220u, baseGround, {}), true, rg));
                CHECK(hmCtx.Hmap.WasUpdatedThisFrame());
                for (uint32_t lvl = 0u; lvl < 2u; ++lvl) {
                    const auto [s0, c0] = sampleCell(rg, lvl, -37, -37);
                    CHECK(nearHeight(s0, 0.0f) && nearHeight(c0, 0.0f));
                }

                // Step 2: 6 simultaneous dirty sections across positive/negative XZ (solid + cutout + overlap).
                const std::array<luciora_terrain_section_desc, 6> sixTowers{
                    sSolidA, sSolidB, sSolidC, sCutA, sCutB, sCutOverlap};
                CHECK(runHmStep(makeHmScene(1220u, sixTowers, {}), false, rg));
                CHECK(hmCtx.Hmap.WasUpdatedThisFrame() && hmCtx.Hmap.LastUpdatedCells() > 0u);
                for (uint32_t lvl = 0u; lvl < 2u; ++lvl) {
                    const auto [sA, cA] = sampleCell(rg, lvl, -37, -37);   // Solid=14, CutoutOverlap=36
                    const auto [sB, cB] = sampleCell(rg, lvl, 23, -29);    // Solid=28, Canopy=28
                    const auto [sC, cC] = sampleCell(rg, lvl, -25, 27);    // Solid=42, Canopy=42
                    const auto [sCA, cCA] = sampleCell(rg, lvl, 31, 23);   // Ground=0, Cutout=12
                    const auto [sCB, cCB] = sampleCell(rg, lvl, -41, 11);  // Ground=0, Cutout=24
                    const auto [sU, cU] = sampleCell(rg, lvl, 0, 0);       // Untouched ground=0
                    CHECK(nearHeight(sA, 14.0f) && nearHeight(cA, 36.0f));
                    CHECK(nearHeight(sB, 28.0f) && nearHeight(cB, 28.0f));
                    CHECK(nearHeight(sC, 42.0f) && nearHeight(cC, 42.0f));
                    CHECK(nearHeight(sCA, 0.0f) && nearHeight(cCA, 12.0f));
                    CHECK(nearHeight(sCB, 0.0f) && nearHeight(cCB, 24.0f));
                    CHECK(nearHeight(sU, 0.0f) && nearHeight(cU, 0.0f));
                }

                // Step 3: stationary 0-dirty frame skips update completely.
                CHECK(runHmStep(makeHmScene(1220u, {}, {}), false, rg));
                CHECK(!hmCtx.Hmap.WasUpdatedThisFrame() && hmCtx.Hmap.LastUpdatedCells() == 0u);

                // Step 4: remove SolidB & CutA and resize SolidA (14 -> 50) in one multi-rect delta.
                const std::array<uint32_t, 2> removeTwo{idSolidB, idCutA};
                const std::array<luciora_terrain_section_desc, 1> resizeOne{sSolidAResized};
                CHECK(runHmStep(makeHmScene(1220u, resizeOne, removeTwo), false, rg));
                CHECK(hmCtx.Hmap.WasUpdatedThisFrame() && hmCtx.Hmap.LastUpdatedCells() > 0u);
                for (uint32_t lvl = 0u; lvl < 2u; ++lvl) {
                    const auto [sA, cA] = sampleCell(rg, lvl, -37, -37);   // Resized Solid=50 (> CutoutOverlap=36)
                    const auto [sB, cB] = sampleCell(rg, lvl, 23, -29);    // Removed SolidB -> Ground=0
                    const auto [sCA, cCA] = sampleCell(rg, lvl, 31, 23);   // Removed CutA -> Ground=0
                    const auto [sC, cC] = sampleCell(rg, lvl, -25, 27);    // Intact SolidC=42
                    const auto [sCB, cCB] = sampleCell(rg, lvl, -41, 11);  // Intact CutB=24
                    CHECK(nearHeight(sA, 50.0f) && nearHeight(cA, 50.0f));
                    CHECK(nearHeight(sB, 0.0f) && nearHeight(cB, 0.0f));
                    CHECK(nearHeight(sCA, 0.0f) && nearHeight(cCA, 0.0f));
                    CHECK(nearHeight(sC, 42.0f) && nearHeight(cC, 42.0f));
                    CHECK(nearHeight(sCB, 0.0f) && nearHeight(cCB, 24.0f));
                }
                std::printf("world_depth_test: %s Suite12.2 multi-rect heightmap readback PASS (cap=%llu)\n",
                            backendName, static_cast<unsigned long long>(hmCtx.Hmap.SplatClusterCapacity()));
                hmCtx.Hmap.Reset();
            }

            // 12.3: Persistent device buffer capacity math + live GPU allocation under non-power-of-2
            // MaxBufferSize ceilings (e.g. D3D12 768 MiB VRAM -> 192 MiB cap, Vulkan 4 GiB - 1 cap)
            // and 64-bit std::bit_ceil overflow guards.
            {
                constexpr uint64_t kDefaultMin = 64u << 10;
                constexpr uint64_t k192MiB = uint64_t{192} << 20;
                constexpr uint64_t k144MiB = uint64_t{144} << 20;
                constexpr uint64_t k128MiB = uint64_t{128} << 20;
                constexpr uint64_t k96MiB = uint64_t{96} << 20;
                constexpr uint64_t kVkMax32 = 0xFFFFFFFFULL;
                constexpr uint64_t kMaxPow2 = uint64_t{1} << 62;

                CHECK(ComputePersistentBufferCapacity(0u, kDefaultMin, 0u) == 0u);
                CHECK(ComputePersistentBufferCapacity(0u, kDefaultMin, k192MiB) == 0u);
                CHECK(ComputePersistentBufferCapacity(1u, 16u, 0u) == 256u);
                CHECK(ComputePersistentBufferCapacity(1u, kDefaultMin, 0u) == kDefaultMin);
                CHECK(ComputePersistentBufferCapacity(kDefaultMin + 1u, kDefaultMin, 0u) == (128u << 10));

                // Non-power-of-2 D3D12 ceiling (192 MiB): power-of-2 below 128 MiB, exact fallback in (128 MiB, 192 MiB].
                CHECK(ComputePersistentBufferCapacity(k96MiB, kDefaultMin, k192MiB) == k128MiB);
                CHECK(ComputePersistentBufferCapacity(k128MiB, kDefaultMin, k192MiB) == k128MiB);
                CHECK(ComputePersistentBufferCapacity(k144MiB, kDefaultMin, k192MiB) == k144MiB);
                CHECK(ComputePersistentBufferCapacity(k192MiB, kDefaultMin, k192MiB) == k192MiB);
                CHECK(ComputePersistentBufferCapacity(k192MiB + 64u, kDefaultMin, k192MiB) == 0u);

                // Non-power-of-2 Vulkan ceiling (4 GiB - 1): requests in (2 GiB, 4 GiB - 1] fall back to exact demand.
                CHECK(ComputePersistentBufferCapacity(uint64_t{2048} << 20, kDefaultMin, kVkMax32) == (uint64_t{2048} << 20));
                CHECK(ComputePersistentBufferCapacity(uint64_t{2500} << 20, kDefaultMin, kVkMax32) == (uint64_t{2500} << 20));
                CHECK(ComputePersistentBufferCapacity(kVkMax32, kDefaultMin, kVkMax32) == kVkMax32);
                CHECK(ComputePersistentBufferCapacity(kVkMax32 + 1u, kDefaultMin, kVkMax32) == 0u);

                // Non-power-of-2 ceiling smaller than minBytes clamps floor without rejecting valid demand.
                CHECK(ComputePersistentBufferCapacity(16u << 10, kDefaultMin, 48u << 10) == (48u << 10));

                // 64-bit std::bit_ceil overflow guards (including UINT64_MAX device capability ceiling).
                CHECK(ComputePersistentBufferCapacity(kMaxPow2, kDefaultMin, 0u) == kMaxPow2);
                CHECK(ComputePersistentBufferCapacity(kMaxPow2, kDefaultMin, UINT64_MAX) == kMaxPow2);
                CHECK(ComputePersistentBufferCapacity(kMaxPow2 + 1u, kDefaultMin, 0u) == 0u);
                CHECK(ComputePersistentBufferCapacity(kMaxPow2 + 1u, kDefaultMin, UINT64_MAX) == 0u);
                CHECK(ComputePersistentBufferCapacity(UINT64_MAX, kDefaultMin, 0u) == 0u);
                CHECK(ComputePersistentBufferCapacity(UINT64_MAX, kDefaultMin, UINT64_MAX) == 0u);
                CHECK(ComputePersistentBufferCapacity(1024u, kMaxPow2 + 1u, 0u) == 0u);
                CHECK(ComputePersistentBufferCapacity(1024u, UINT64_MAX, UINT64_MAX) == 0u);

                // Live GPU EnsurePersistentDeviceBuffer + FrameSlot retirement under 192 KiB non-power-of-2 cap.
                struct CapStep {
                    TestHarness* Harness{};
                    bool Passed{};
                } capStep{h.get(), false};

                TestFramePipeline::RunParams rp{};
                rp.HookData = &capStep;
                rp.SetupHook = +[](void* ud, radray::RDGBuilder&, radray::FrameSlot& slot) -> bool {
                    auto* st = static_cast<CapStep*>(ud);
                    auto& dev = st->Harness->DeviceCtx->GetDevice();
                    constexpr uint64_t kCap192KiB = 192u << 10;
                    radray::IntrusivePtr<radray::GpuBuffer> buf;
                    uint64_t cap = 0u;

                    if (!EnsurePersistentDeviceBuffer(slot, dev, buf, cap, 0u,
                                                      radray::gpu::BufferUse::Resource,
                                                      "Suite12.3.CapTest", kDefaultMin, kCap192KiB)) {
                        return false;
                    }
                    if (buf != nullptr || cap != 0u) return false;

                    // 48 KiB -> 64 KiB power-of-2 floor.
                    if (!EnsurePersistentDeviceBuffer(slot, dev, buf, cap, 48u << 10,
                                                      radray::gpu::BufferUse::Resource,
                                                      "Suite12.3.CapTest", kDefaultMin, kCap192KiB)) {
                        return false;
                    }
                    if (!buf || cap != (64u << 10) || buf->GetDesc().Size != (64u << 10)) return false;
                    const radray::GpuBuffer* ptr64 = buf.Get();

                    // 96 KiB -> 128 KiB power-of-2 growth + FrameSlot retirement of ptr64.
                    if (!EnsurePersistentDeviceBuffer(slot, dev, buf, cap, 96u << 10,
                                                      radray::gpu::BufferUse::Resource,
                                                      "Suite12.3.CapTest", kDefaultMin, kCap192KiB)) {
                        return false;
                    }
                    if (!buf || buf.Get() == ptr64 || cap != (128u << 10) || buf->GetDesc().Size != (128u << 10)) {
                        return false;
                    }

                    // 144 KiB (bit_ceil = 256 KiB > 192 KiB) -> exact 144 KiB fallback instead of failing.
                    if (!EnsurePersistentDeviceBuffer(slot, dev, buf, cap, 144u << 10,
                                                      radray::gpu::BufferUse::Resource,
                                                      "Suite12.3.CapTest", kDefaultMin, kCap192KiB)) {
                        return false;
                    }
                    if (!buf || cap != (144u << 10) || std::has_single_bit(cap) || buf->GetDesc().Size != (144u << 10)) {
                        return false;
                    }
                    const radray::GpuBuffer* ptr144 = buf.Get();

                    // Repeat 144 KiB -> zero reallocation.
                    if (!EnsurePersistentDeviceBuffer(slot, dev, buf, cap, 144u << 10,
                                                      radray::gpu::BufferUse::Resource,
                                                      "Suite12.3.CapTest", kDefaultMin, kCap192KiB)) {
                        return false;
                    }
                    if (buf.Get() != ptr144 || cap != (144u << 10)) return false;

                    // Grow to exact 192 KiB ceiling.
                    if (!EnsurePersistentDeviceBuffer(slot, dev, buf, cap, kCap192KiB,
                                                      radray::gpu::BufferUse::Resource,
                                                      "Suite12.3.CapTest", kDefaultMin, kCap192KiB)) {
                        return false;
                    }
                    if (!buf || cap != kCap192KiB || buf->GetDesc().Size != kCap192KiB) return false;
                    const radray::GpuBuffer* ptr192 = buf.Get();

                    // Request above ceiling (192 KiB + 64) and UINT64_MAX must fail cleanly and preserve existing buffer.
                    if (EnsurePersistentDeviceBuffer(slot, dev, buf, cap, kCap192KiB + 64u,
                                                     radray::gpu::BufferUse::Resource,
                                                     "Suite12.3.CapTest", kDefaultMin, kCap192KiB)) {
                        return false;
                    }
                    if (EnsurePersistentDeviceBuffer(slot, dev, buf, cap, UINT64_MAX,
                                                     radray::gpu::BufferUse::Resource,
                                                     "Suite12.3.CapTest", kDefaultMin, kCap192KiB)) {
                        return false;
                    }
                    if (buf.Get() != ptr192 || cap != kCap192KiB) return false;

                    st->Passed = true;
                    return true;
                };

                h->Scheduler->BeginFrame();
                h->Pipeline->Active = &rp;
                const auto run = h->Scheduler->RunFrame();
                h->Scheduler->WaitIdle();
                h->Pipeline->Active = nullptr;
                CHECK(run != radray::FrameRunResult::DeviceLost && rp.Ok && capStep.Passed);
                std::printf("world_depth_test: %s Suite12.3 non-pow2 MaxBufferSize fallback & overflow guard PASS\n", backendName);
            }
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
