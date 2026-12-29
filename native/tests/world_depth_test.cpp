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

            auto& device = h->DeviceCtx->GetDevice();
            auto rbShadow = device
                                .CreateBuffer({.Size = rgReadbackBytes,
                                               .Memory = radray::gpu::MemoryType::HostReadBack,
                                               .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                .Release();
            CHECK(rbShadow);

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

            auto makeS8SceneBytes = [&](uint64_t epoch,
                                        float camY,
                                        const float (&sunDir)[3],
                                        luciora_gpu_buffer* pageBufPtr,
                                        std::span<const luciora_terrain_section_desc> updates,
                                        std::span<const uint32_t> visible) {
                luciora_world_view_desc view = MakeBaseView();
                view.camera_block[0] = 0;
                view.camera_block[1] = 0;
                view.camera_block[2] = 0;
                view.camera_fraction[0] = 0.0f;
                view.camera_fraction[1] = camY;
                view.camera_fraction[2] = 0.0f;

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

            // Shared helper: renders visible TITAN_CLUSTER_SOA sections into real VisBuffer/GBuffer/TileMask,
            // builds VSM (optional static clusters), runs Titan.ShadowResolve, and reads back RG8_UNORM mask.
            auto runShadowResolveCase = [&](std::span<const uint8_t> pageBytes,
                                            luciora_gpu_buffer* pageBufPtr,
                                            const std::vector<radray::byte>& sceneBytes,
                                            const TitanShadowResolveSettings& resolveSettings,
                                            bool includeStaticVsm,
                                            std::vector<uint8_t>& outRg) -> bool {
                VisibleScene s8Scene;
                TitanVsm s8Vsm;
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
                    radray::gpu::Buffer* RbShadow{};
                } state{
                    h.get(), &s8Vsm, &s8Scene, {}, &s8IdxResident, &s8IdxUploaded, pageBytes, whitePixels, sceneBytes, pageBufPtr, &whiteTex, resolveSettings, includeStaticVsm, rgPitch, rbShadow.get()};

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
                    const auto gbufferC = makeTex(kS8W, kS8H, TextureFormat::RGBA16_UINT, kSurf);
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

                    // Default 64-byte material entry.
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
                    if (!st->Vsm->BuildForRigids(
                            wg, frame, {}, mainDepth, kS8W, kS8H,
                            TitanVsmSettings{.CascadeCount = 4u, .AllowReadback = true}, vsmOut)) {
                        return false;
                    }
                    if (!vsmOut.Active) return false;
                    st->Vsm->CommitState();

                    auto resolveCfg = st->ResolveSettings;
                    resolveCfg.AllowReadback = true;
                    if (!st->IncludeStaticVsm) resolveCfg.EnableVsm = false;
                    radray::RDGTextureHandle shadowMask{};
                    if (!st->Vsm->ResolveScreenShadows(
                            wg, frame, vsmOut, gbufferB, gbufferC, mainDepth, tileMask,
                            kS8W, kS8H, resolveCfg, shadowMask)) {
                        return false;
                    }

                    const auto dst = graph.ImportBuffer(st->RbShadow, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                    struct Cpy {
                        radray::RDGTextureHandle Src;
                        radray::RDGBufferHandle Dst;
                        radray::gpu::Texture* Image{};
                    };
                    auto cp = graph.AddCopyPass(
                        "Suite8.CopyShadow", Cpy{shadowMask, dst},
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
                outRg.assign(size_t{kS8W} * kS8H * 2u, 0u);
                const auto* src = static_cast<const uint8_t*>(rbShadow->GetMappedData().Get());
                for (uint32_t y = 0u; y < kS8H; ++y) {
                    std::memcpy(outRg.data() + size_t{y} * rgRowBytes, src + size_t{y} * rgPitch, rgRowBytes);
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
            // Sun from (+X, +Y) at 45 deg, camera at (0, 4, 0) looking -Z; ground row z = -10 (py = 76).
            // Near blocker (0.3 m along L) shadows x in [-5.5, -3.0]; far blocker (18.0 m along L) shadows x in [0.0, 2.8284]
            // so the far penumbra straddles the virtual page boundary at lightY = -2.0 (x = 2.8284).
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
                const float dFar = 18.0f * s;
                const float farEdgeX = 2.828427f;  // lightY = -2.0 page boundary at y = 0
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
                CHECK(makeLitSection(bytes, 4u, {12, 12, -14}, {&qFarPlate, 1u}, 0u, 240u, secFarPlate));

                auto pageBuf = makePageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc allSecs[]{secGroundL, secGroundR, secNearPlate, secFarPlate};
                const uint32_t visGroundOnly[]{1u, 2u};
                const auto sceneBytes = makeS8SceneBytes(810u, 4.0f, sunSide, &pageBuf, allSecs, visGroundOnly);

                std::vector<uint8_t> rgPcss, rgHard;
                CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                           {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                           true, rgPcss));
                CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                           {.EnableVsm = true, .EnablePcss = false, .EnableContactShadows = false},
                                           true, rgHard));

                auto sampleVis = [&](const std::vector<uint8_t>& rg, uint32_t px, uint32_t py) {
                    return static_cast<float>(rg[(size_t{py} * kS8W + px) * 2u]) / 255.0f;
                };
                auto worldXToPx = [](float wx) {
                    const float ndcX = wx / 10.0f;
                    return static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                };
                constexpr uint32_t kRow = 76u;  // z = -10.0 with camY = 4.0
                const float nearUmbra = sampleVis(rgPcss, worldXToPx(-4.25f), kRow);
                const float farUmbra = sampleVis(rgPcss, worldXToPx(1.25f), kRow);
                const float midLit = sampleVis(rgPcss, worldXToPx(-1.5f), kRow);
                const float farLit = sampleVis(rgPcss, worldXToPx(4.5f), kRow);
                CHECK(nearUmbra == 0.0f);
                CHECK(farUmbra == 0.0f);
                CHECK(midLit == 1.0f);
                CHECK(farLit == 1.0f);

                uint32_t nearSoftCount = 0u;
                uint32_t farSoftCount = 0u;
                uint32_t hardFarSoftCount = 0u;
                for (uint32_t px = worldXToPx(-3.6f); px <= worldXToPx(-2.4f); ++px) {
                    const float v = sampleVis(rgPcss, px, kRow);
                    if (v > 0.05f && v < 0.95f) ++nearSoftCount;
                }
                for (uint32_t px = worldXToPx(2.0f); px <= worldXToPx(3.6f); ++px) {
                    const float vp = sampleVis(rgPcss, px, kRow);
                    if (vp > 0.05f && vp < 0.95f) ++farSoftCount;
                    const float vh = sampleVis(rgHard, px, kRow);
                    if (vh > 0.05f && vh < 0.95f) ++hardFarSoftCount;
                }
                std::printf("world_depth_test: %s Suite8.1 PCSS nearSoft=%u farSoft=%u hardFarSoft=%u\n",
                            backendName, nearSoftCount, farSoftCount, hardFarSoftCount);
                CHECK(farSoftCount >= 3u);
                CHECK(farSoftCount > nearSoftCount + 1u);
                CHECK(hardFarSoftCount < farSoftCount);
            }

            // 8.2: Zero self-shadowing acne on both a 45 deg slope and a flat ground lit at 10 deg grazing angle.
            {
                // 8.2a: 45 deg sloped quad facing (0, 0.707, 0.707), light strikes it at 30 deg above the slope.
                {
                    const float sunSlope[3]{0.0f, 0.9659258f, -0.2588190f};
                    std::vector<uint8_t> bytes;
                    luciora_terrain_section_desc secSlope{};
                    const QuadSpec qSlope{
                        .Pos = {{{-4.0f, -1.0f, -5.0f}, {4.0f, -1.0f, -5.0f}, {4.0f, 3.0f, -9.0f}, {-4.0f, 3.0f, -9.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    CHECK(makeLitSection(bytes, 1u, {-4, -1, -9}, {&qSlope, 1u}, 0u, 240u, secSlope));
                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    const uint32_t visSlope[]{1u};
                    const auto sceneBytes = makeS8SceneBytes(820u, 2.0f, sunSlope, &pageBuf, {&secSlope, 1u}, visSlope);
                    std::vector<uint8_t> rg;
                    CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = true},
                                               true, rg));
                    uint32_t checked = 0u;
                    float minVis = 1.0f;
                    // Slope spans py in [51, 142], px in [71, 185] at the top edge; restrict strictly inside slope.
                    for (uint32_t py = 100u; py <= 138u; ++py) {
                        for (uint32_t px = 96u; px <= 160u; ++px) {
                            const float v = static_cast<float>(rg[(size_t{py} * kS8W + px) * 2u]) / 255.0f;
                            minVis = std::min(minVis, v);
                            ++checked;
                        }
                    }
                    std::printf("world_depth_test: %s Suite8.2a 45deg slope minVis=%.4f (%u px)\n", backendName, minVis, checked);
                    CHECK(checked > 0u && minVis > 0.98f);
                }

                // 8.2b: Flat horizontal ground lit at exact 10 deg grazing elevation.
                {
                    const float sun10Deg[3]{0.0f, 0.17364818f, 0.98480775f};
                    std::vector<uint8_t> bytes;
                    luciora_terrain_section_desc secFlat{};
                    const QuadSpec qFlat{
                        .Pos = {{{-8.0f, 0.0f, -4.0f}, {8.0f, 0.0f, -4.0f}, {8.0f, 0.0f, -16.0f}, {-8.0f, 0.0f, -16.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    CHECK(makeLitSection(bytes, 1u, {-8, 0, -16}, {&qFlat, 1u}, 0u, 240u, secFlat));
                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    const uint32_t visFlat[]{1u};
                    const auto sceneBytes = makeS8SceneBytes(821u, 3.0f, sun10Deg, &pageBuf, {&secFlat, 1u}, visFlat);
                    std::vector<uint8_t> rg;
                    CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = true},
                                               true, rg));
                    uint32_t checked = 0u;
                    float minVis = 1.0f;
                    for (uint32_t py = 60u; py <= 96u; ++py) {
                        for (uint32_t px = 64u; px <= 192u; ++px) {
                            const float v = static_cast<float>(rg[(size_t{py} * kS8W + px) * 2u]) / 255.0f;
                            minVis = std::min(minVis, v);
                            ++checked;
                        }
                    }
                    std::printf("world_depth_test: %s Suite8.2b 10deg grazing minVis=%.4f (%u px)\n", backendName, minVis, checked);
                    CHECK(checked > 0u && minVis > 0.98f);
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
                    // Off-camera vertical wall at z = -3.0, x in [-2.0, 2.0], y in [0.0, 3.0] casts long shadow along -Z
                    // while leaving side ground (x <= -3.5 and x >= +3.5) fully sunlit at 3.5 deg grazing elevation.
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
                    CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                               {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = true},
                                               true, rg));
                    auto samplePairAt = [&](float wx, float wz) {
                        const float d = -wz;
                        const float ndcX = wx / d;
                        const float ndcY = -3.0f / d;
                        const uint32_t px = static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                        const uint32_t py = static_cast<uint32_t>(std::clamp((ndcY * 0.5f + 0.5f) * float(kS8H), 0.0f, float(kS8H - 1u)));
                        const size_t idx = (size_t{py} * kS8W + px) * 2u;
                        return std::pair<float, float>{float(rg[idx]) / 255.0f, float(rg[idx + 1u]) / 255.0f};
                    };
                    uint32_t litChecked = 0u;
                    float minLitVis = 1.0f;
                    float minContact = 1.0f;
                    float failX = 0.0f, failZ = 0.0f;
                    for (float wz : {-8.0f, -9.0f, -10.0f, -11.0f, -12.0f}) {
                        for (float wx = -7.0f; wx <= -4.0f; wx += 0.25f) {
                            const auto [v, c] = samplePairAt(wx, wz);
                            if (v < minLitVis) {
                                minLitVis = v;
                                minContact = c;
                                failX = wx;
                                failZ = wz;
                            }
                            ++litChecked;
                        }
                        for (float wx = 4.0f; wx <= 7.0f; wx += 0.25f) {
                            const auto [v, c] = samplePairAt(wx, wz);
                            if (v < minLitVis) {
                                minLitVis = v;
                                minContact = c;
                                failX = wx;
                                failZ = wz;
                            }
                            ++litChecked;
                        }
                    }
                    const float umbraVis = samplePairAt(0.0f, -10.0f).first;
                    std::printf("world_depth_test: %s Suite8.2c 3.5deg sunrise minLitVis=%.4f contact=%.4f at (%.2f,%.2f) (%u px) umbraVis=%.4f\n",
                                backendName, minLitVis, minContact, failX, failZ, litChecked, umbraVis);
                    CHECK(litChecked > 0u && minLitVis > 0.98f);
                    CHECK(umbraVis < 0.05f);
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

            // 8.5: Halo page dilation across an unrendered virtual page boundary ([P1-2]).
            // Receiver sits strictly inside page wy=-1 (x in [0.5, 2.80], boundary lightY=-2.0 is x=2.828427).
            // The elevated blocker lies entirely in neighbor page wy=-2 (shadow x in [2.85, 4.50]) with ZERO
            // main-camera pixels in wy=-2; PCSS near x=2.77 must still pull shadow across the border.
            {
                const float s = 0.70710678f;
                const float sunSide[3]{s, s, 0.0f};
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secRecv{}, secOffPageBlocker{};
                const QuadSpec qRecv{
                    .Pos = {{{0.5f, 0.0f, -9.0f}, {2.80f, 0.0f, -9.0f}, {2.80f, 0.0f, -11.0f}, {0.5f, 0.0f, -11.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const float dFar = 18.0f * s;
                const QuadSpec qBlocker{
                    .Pos = {{{2.85f + dFar, dFar, -6.0f}, {4.50f + dFar, dFar, -6.0f}, {4.50f + dFar, dFar, -14.0f}, {2.85f + dFar, dFar, -14.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 180u,
                    .G = 180u,
                    .B = 180u,
                    .Alpha = 255u};
                CHECK(makeLitSection(bytes, 1u, {0, 0, -11}, {&qRecv, 1u}, 0u, 240u, secRecv));
                CHECK(makeLitSection(bytes, 2u, {15, 12, -14}, {&qBlocker, 1u}, 0u, 240u, secOffPageBlocker));
                auto pageBuf = makePageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc secs[]{secRecv, secOffPageBlocker};
                const uint32_t visRecv[]{1u};
                const auto sceneBytes = makeS8SceneBytes(850u, 4.0f, sunSide, &pageBuf, secs, visRecv);
                std::vector<uint8_t> rg;
                CHECK(runShadowResolveCase(bytes, &pageBuf, sceneBytes,
                                           {.EnableVsm = true, .EnablePcss = true, .EnableContactShadows = false},
                                           true, rg));
                auto sampleAt = [&](float wx, float wz) {
                    const float d = -wz;
                    const float ndcX = wx / d;
                    const float ndcY = -4.0f / d;
                    const uint32_t px = static_cast<uint32_t>(std::clamp((ndcX * 0.5f + 0.5f) * float(kS8W), 0.0f, float(kS8W - 1u)));
                    const uint32_t py = static_cast<uint32_t>(std::clamp((ndcY * 0.5f + 0.5f) * float(kS8H), 0.0f, float(kS8H - 1u)));
                    return static_cast<float>(rg[(size_t{py} * kS8W + px) * 2u]) / 255.0f;
                };
                const float interiorLit = sampleAt(1.0f, -10.0f);
                const float borderPenumbra = sampleAt(2.77f, -10.0f);
                std::printf("world_depth_test: %s Suite8.5 halo border interiorLit=%.3f borderPenumbra=%.3f\n",
                            backendName, interiorLit, borderPenumbra);
                CHECK(interiorLit == 1.0f);
                CHECK(borderPenumbra < 0.85f);
            }

            // 8.6: Twilight sun + moon isolation ([P1-3]).
            // Sun at +2 deg is blocked by behind-camera tower; moon at +20 deg shines from opposite side (-Z).
            // The untracked moon must use skyVis rather than inheriting the sun's directShadow == 0.
            {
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

                auto runTwilightFrame = [&](uint64_t epoch, bool moonEnabled, float& outShadowLuma) -> bool {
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
                    float sum = 0.0f;
                    uint32_t count = 0u;
                    for (uint32_t px = 28u; px <= 35u; ++px) {
                        const size_t idx = (size_t{22u} * kWidth + px) * 4u;
                        sum += (0.2126f * float(ro.Color[idx + 0u]) +
                                0.7152f * float(ro.Color[idx + 1u]) +
                                0.0722f * float(ro.Color[idx + 2u])) /
                               255.0f;
                        ++count;
                    }
                    outShadowLuma = sum / float(count);
                    return true;
                };

                float moonOffLuma = 0.0f;
                float moonOnLuma = 0.0f;
                CHECK(runTwilightFrame(860u, false, moonOffLuma));
                CHECK(runTwilightFrame(861u, true, moonOnLuma));
                titanPipe.OnDeactivate();
                std::printf("world_depth_test: %s Suite8.6 twilight moonOff=%.4f moonOn=%.4f delta=%.4f\n",
                            backendName, moonOffLuma, moonOnLuma, moonOnLuma - moonOffLuma);
                CHECK(moonOnLuma > moonOffLuma + 0.005f);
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
                                        std::span<const uint32_t> visible) -> std::vector<radray::byte> {
                for (float f : camFrac) {
                    if (!(std::isfinite(f) && f >= 0.0f && f < 1.0f)) {
                        std::fprintf(stderr, "world_depth_test: Suite 9 invalid camera_fraction %.6f (must be in [0, 1))\n", double(f));
                        return {};
                    }
                }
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
                // VSM's snapped rear slab zOrigin - ZHalfExtent = 0 - 384 = -384 m, yet inside Level 1 [-510, +510)).
                // Step front crest tier qCrest0 (y = 63.6 at t = 444..460 m, 8.11..7.83 deg) up to qCrest1
                // (y = 65.2 at t = 460..476 m, 8.025..7.76 deg) so both tiers lie physically inside the
                // 8.0 +- 0.265 deg solar penumbra disk even at full L1-window march resolution.
                const auto qPeak0 = makeFlatQuad(-20.0f, -8.0f, -480.0f, -464.0f, 85.0f, 180u);
                const auto qPeak1 = makeFlatQuad(-20.0f, -8.0f, -496.0f, -480.0f, 85.0f, 180u);
                const auto qCrest0 = makeFlatQuad(-4.0f, 4.0f, -480.0f, -464.0f, 63.6f, 180u);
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
                const auto f0Bytes = makeS9SceneBytes(910u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, allSecs, {}, visGround);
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
                const auto f1Bytes = makeS9SceneBytes(910u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, {}, {}, visGround);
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
                    const auto s320Bytes = makeS9SceneBytes(911u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &page320, secs320, {}, visGround);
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
                    auto pipeSceneBytes = makeS9SceneBytes(912u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &h->HeapBuf, allSecs, {}, visGround);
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

            auto decodeS9Half = [](uint16_t bits) noexcept -> float {
                const uint32_t sign = (uint32_t(bits) & 0x8000u) << 16u;
                const uint32_t exp = (uint32_t(bits) >> 10u) & 0x1Fu;
                const uint32_t mant = uint32_t(bits) & 0x03FFu;
                uint32_t fBits = 0u;
                if (exp == 0u) {
                    if (mant == 0u) {
                        fBits = sign;
                    } else {
                        const float val = std::ldexp(static_cast<float>(mant), -24);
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

            constexpr uint32_t kS9HmW = shaders::kTitanHmapAtlasWidth;
            constexpr uint32_t kS9HmH = shaders::kTitanHmapAtlasHeight;
            const uint64_t s9HmRowBytes = uint64_t{kS9HmW} * 4u;  // RG16_FLOAT
            const uint64_t s9HmPitchAlign = std::lcm(uint64_t{4u}, std::max<uint64_t>(4u, h->Pipeline->Luisa().Caps().TextureDataPitchAlignment));
            const uint64_t s9HmPitch = (s9HmRowBytes + s9HmPitchAlign - 1u) / s9HmPitchAlign * s9HmPitchAlign;
            const uint64_t s9HmRbBytes = s9HmPitch * kS9HmH;
            auto rbS9Hmap = device
                                .CreateBuffer({.Size = s9HmRbBytes,
                                               .Memory = radray::gpu::MemoryType::HostReadBack,
                                               .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                .Release();
            CHECK(rbS9Hmap);

            auto runHmapReadbackStep = [&](S9Context& ctx,
                                           const std::vector<uint8_t>& pageBytes,
                                           luciora_gpu_buffer* pageBufPtr,
                                           const std::vector<radray::byte>& sceneBytes,
                                           bool uploadPage,
                                           uint32_t maxSplatBatch,
                                           std::vector<uint16_t>& outRg16,
                                           std::array<int32_t, 4>& outAnchor) -> bool {
                struct Step {
                    TestHarness* Harness{};
                    S9Context* Ctx{};
                    luciora_gpu_buffer* PageBuf{};
                    std::span<const uint8_t> PageBytes;
                    std::span<const radray::byte> SceneBytes;
                    bool UploadPage{};
                    uint32_t MaxSplatBatch{};
                    radray::gpu::Buffer* Rb{};
                    WorldRenderer World{};
                    std::array<int32_t, 4> Anchor{};
                } step{h.get(), &ctx, pageBufPtr, pageBytes, sceneBytes, uploadPage, maxSplatBatch, rbS9Hmap.get(), {}, {}};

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
                    if (!st->Ctx->Heightmap.Build(
                            wg,
                            frame,
                            TitanHeightmapSettings{.AllowReadback = true, .MaxClustersPerSplatBatch = st->MaxSplatBatch},
                            hmOut) ||
                        !hmOut.Active) {
                        return false;
                    }
                    st->Ctx->Heightmap.CommitState();
                    std::copy_n(hmOut.AnchorBlock, 4u, st->Anchor.data());
                    const auto dst = graph.ImportBuffer(st->Rb, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                    struct Cpy {
                        radray::RDGTextureHandle Src;
                        radray::RDGBufferHandle Dst;
                        radray::gpu::Texture* Img{};
                    };
                    auto cp = graph.AddCopyPass(
                        "Suite9.CopyHmap",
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
                if (!rbS9Hmap->InvalidateMappedRange({0u, s9HmRbBytes})) return false;
                outRg16.assign(size_t{kS9HmW} * kS9HmH * 2u, 0u);
                const auto* src = static_cast<const uint8_t*>(rbS9Hmap->GetMappedData().Get());
                for (uint32_t y = 0u; y < kS9HmH; ++y) {
                    std::memcpy(reinterpret_cast<uint8_t*>(outRg16.data()) + size_t{y} * s9HmRowBytes,
                                src + size_t{y} * s9HmPitch, s9HmRowBytes);
                }
                outAnchor = step.Anchor;
                return true;
            };

            auto sampleS9CellWorldY = [&](const std::vector<uint16_t>& rg16,
                                          int32_t anchorY,
                                          uint32_t level,
                                          int32_t cellX,
                                          int32_t cellZ) -> std::pair<float, float> {
                const uint32_t tx = static_cast<uint32_t>(cellX) & (shaders::kTitanHmapGridDim - 1u);
                const uint32_t ty = static_cast<uint32_t>(cellZ) & (shaders::kTitanHmapGridDim - 1u);
                const uint32_t px = level * shaders::kTitanHmapGridDim + tx;
                const size_t idx = (size_t{ty} * kS9HmW + px) * 2u;
                const float relSolid = decodeS9Half(rg16[idx + 0u]);
                const float relCanopy = decodeS9Half(rg16[idx + 1u]);
                const float worldSolid = (relSolid <= -16000.0f) ? relSolid : (float(anchorY) + relSolid);
                const float worldCanopy = (relCanopy <= -16000.0f) ? relCanopy : (float(anchorY) + relCanopy);
                return {worldSolid, worldCanopy};
            };

            // 9.2: Toroidal camera scroll (+32 X strip + diagonal -32 X/-32 Z corner) with direct
            // reused-slot height replacement & empty-slot clearing readback, plus section removal.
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

                // Pre-populate resident geometry in evicted vs newly-scrolled-in toroidal slots for L0 & L1:
                // +32 X scroll (0,6,0)->(32,6,0) wraps L0 [-256,-224) -> [256,288) and L1 [-512,-480) -> [512,544).
                auto addScrollSec = [&](uint32_t id, int32_t ox, int32_t oy, int32_t oz,
                                        float x0, float x1, float z0, float z1, float y) -> bool {
                    const auto q = makeFlatQuad(x0, x1, z0, z1, y, 180u);
                    luciora_terrain_section_desc s{};
                    if (!makeS9Section(bytes, id, {ox, oy, oz}, {&q, 1u}, s)) return false;
                    secs.push_back(s);
                    return true;
                };
                CHECK(addScrollSec(20u, -248, 88, -20, -248.0f, -244.0f, -20.0f, -16.0f, 92.0f));  // L0 evicted -> overwritten by id 21
                CHECK(addScrollSec(21u, 264, 32, -20, 264.0f, 268.0f, -20.0f, -16.0f, 38.0f));     // L0 new [256,288), same texel as id 20
                CHECK(addScrollSec(22u, -236, 88, -20, -236.0f, -232.0f, -20.0f, -16.0f, 92.0f));  // L0 evicted -> becomes empty at +278
                CHECK(addScrollSec(23u, -504, 88, -40, -504.0f, -496.0f, -40.0f, -32.0f, 96.0f));  // L1 evicted -> overwritten by id 24
                CHECK(addScrollSec(24u, 520, 40, -40, 520.0f, 528.0f, -40.0f, -32.0f, 44.0f));     // L1 new [512,544), same texel as id 23
                CHECK(addScrollSec(25u, -492, 88, -40, -492.0f, -484.0f, -40.0f, -32.0f, 96.0f));  // L1 evicted -> becomes empty at cell 267
                // Diagonal (-32 X, -32 Z) scroll (32,6,0)->(0,6,-32) wraps (+X,+Z) corner into (-X,-Z) corner:
                CHECK(addScrollSec(26u, 264, 72, 234, 264.0f, 268.0f, 234.0f, 238.0f, 77.0f));  // L0 old (+266,+236) -> overwritten by id 27
                CHECK(addScrollSec(27u, -248, 48, -278, -248.0f, -244.0f, -278.0f, -274.0f, 51.0f));
                CHECK(addScrollSec(28u, 520, 80, 488, 520.0f, 528.0f, 488.0f, 496.0f, 88.0f));  // L1 old (261,245) -> overwritten by id 29
                CHECK(addScrollSec(29u, -504, 56, -536, -504.0f, -496.0f, -536.0f, -528.0f, 63.0f));
                CHECK(addScrollSec(30u, 532, 80, 488, 532.0f, 540.0f, 488.0f, 496.0f, 88.0f));  // L1 old (267,245) -> cleared at (-245,-267)

                auto pageBuf = makePageBuf(bytes);
                CHECK(pageBuf.Gpu);
                S9Context ctx{};
                std::vector<uint8_t> rg;
                std::vector<uint16_t> hmRg16;
                std::array<int32_t, 4> hmAnchor{};

                // Frame 0: initial build at (0, 6, 0).
                CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                     makeS9SceneBytes(920u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, secs, {}, visGround),
                                     true, true, rg));
                CHECK(ctx.Heightmap.LastUpdatedCells() == shaders::kTitanHmapTotalCells);

                // Frame 1: stationary -> 0 updated cells, verify initial evicted-slot heights are resident.
                CHECK(runHmapReadbackStep(ctx, bytes, &pageBuf,
                                          makeS9SceneBytes(920u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, {}, {}, visGround),
                                          false, 0u, hmRg16, hmAnchor));
                CHECK(!ctx.Heightmap.WasUpdatedThisFrame() && ctx.Heightmap.LastUpdatedCells() == 0u);
                CHECK(hmAnchor[1] == 6);
                CHECK(std::abs(sampleS9CellWorldY(hmRg16, hmAnchor[1], 0u, -246, -18).first - 92.0f) <= 0.1f);
                CHECK(std::abs(sampleS9CellWorldY(hmRg16, hmAnchor[1], 0u, -234, -18).first - 92.0f) <= 0.1f);
                CHECK(std::abs(sampleS9CellWorldY(hmRg16, hmAnchor[1], 1u, -251, -18).first - 96.0f) <= 0.1f);
                CHECK(std::abs(sampleS9CellWorldY(hmRg16, hmAnchor[1], 1u, -245, -18).first - 96.0f) <= 0.1f);

                // Frame 2: scroll +32 blocks in X -> exact (32 + 16) * 512 = 24576 toroidal strip update.
                CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                     makeS9SceneBytes(920u, {32, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, {}, {}, visGround),
                                     false, true, rg));
                const uint32_t scrollCells = ctx.Heightmap.LastUpdatedCells();
                CHECK(ctx.Heightmap.WasUpdatedThisFrame() && scrollCells == (32u + 16u) * shaders::kTitanHmapGridDim);
                const float scrollShadowVis = sampleWorldVis(rg, {32.0f, 6.0f, 0.0f}, 20.0f, 0.0f, -20.0f);
                const float scrollLitVis = sampleWorldVis(rg, {32.0f, 6.0f, 0.0f}, 40.0f, 0.0f, -20.0f);
                CHECK(scrollShadowVis < 0.10f);
                CHECK(scrollLitVis > 0.95f);

                // Stationary readback at (32, 6, 0): verify reused toroidal slots hold newly scrolled-in heights / empty sentinel.
                CHECK(runHmapReadbackStep(ctx, bytes, &pageBuf,
                                          makeS9SceneBytes(920u, {32, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, {}, {}, visGround),
                                          false, 0u, hmRg16, hmAnchor));
                CHECK(!ctx.Heightmap.WasUpdatedThisFrame() && ctx.Heightmap.LastUpdatedCells() == 0u);
                CHECK(std::abs(sampleS9CellWorldY(hmRg16, hmAnchor[1], 0u, 266, -18).first - 38.0f) <= 0.1f);
                CHECK(sampleS9CellWorldY(hmRg16, hmAnchor[1], 0u, 278, -18).first <= -16000.0f);
                CHECK(std::abs(sampleS9CellWorldY(hmRg16, hmAnchor[1], 1u, 261, -18).first - 44.0f) <= 0.1f);
                CHECK(sampleS9CellWorldY(hmRg16, hmAnchor[1], 1u, 267, -18).first <= -16000.0f);
                // Also verify (+X, +Z) corner slots prior to negative diagonal scroll.
                CHECK(std::abs(sampleS9CellWorldY(hmRg16, hmAnchor[1], 0u, 266, 236).first - 77.0f) <= 0.1f);
                CHECK(std::abs(sampleS9CellWorldY(hmRg16, hmAnchor[1], 1u, 261, 245).first - 88.0f) <= 0.1f);
                CHECK(std::abs(sampleS9CellWorldY(hmRg16, hmAnchor[1], 1u, 267, 245).first - 88.0f) <= 0.1f);

                // Frame 3: remove mountain peak sections (10, 11) -> dirty-column clear restores visibility to 1.0.
                const uint32_t removePeak[]{10u, 11u};
                CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                     makeS9SceneBytes(920u, {32, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, {}, removePeak, visGround),
                                     false, true, rg));
                const uint32_t removeCells = ctx.Heightmap.LastUpdatedCells();
                const float afterRemoveVis = sampleWorldVis(rg, {32.0f, 6.0f, 0.0f}, 20.0f, 0.0f, -20.0f);
                CHECK(ctx.Heightmap.WasUpdatedThisFrame() && removeCells > 0u && removeCells < 2048u);
                CHECK(afterRemoveVis > 0.95f);

                // Frame 4: negative two-axis diagonal scroll (32, 6, 0) -> (0, 6, -32) -> exact union cell count + (-X,-Z) corner rebuild.
                CHECK(runHmapReadbackStep(ctx, bytes, &pageBuf,
                                          makeS9SceneBytes(920u, {0, 6, -32}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, {}, {}, visGround),
                                          false, 0u, hmRg16, hmAnchor));
                const uint32_t diagCells = ctx.Heightmap.LastUpdatedCells();
                constexpr uint32_t kExpectedDiagCells =
                    (32u * 512u + 32u * 512u - 32u * 32u) + (16u * 512u + 16u * 512u - 16u * 16u);
                std::printf("world_depth_test: %s Suite9.2 scrollCells=%u diagCells=%u shadow=%.3f lit=%.3f removeCells=%u afterRemove=%.3f\n",
                            backendName, scrollCells, diagCells, scrollShadowVis, scrollLitVis, removeCells, afterRemoveVis);
                CHECK(ctx.Heightmap.WasUpdatedThisFrame() && diagCells == kExpectedDiagCells);
                CHECK(std::abs(sampleS9CellWorldY(hmRg16, hmAnchor[1], 0u, -246, -276).first - 51.0f) <= 0.1f);
                CHECK(std::abs(sampleS9CellWorldY(hmRg16, hmAnchor[1], 1u, -251, -267).first - 63.0f) <= 0.1f);
                CHECK(sampleS9CellWorldY(hmRg16, hmAnchor[1], 1u, -245, -267).first <= -16000.0f);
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
                const auto sceneBytes = makeS9SceneBytes(930u, {0, 2, 0}, {0.0f, 0.5f, 0.0f}, sun25, &pageBuf, allSecs, {}, visFloor);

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
                                     makeS9SceneBytes(940u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, secs, {}, visGround),
                                     true, true, rg0));
                const float posF0 = sampleWorldVis(rg0, camPos, 14.5f, 0.0f, -20.0f);
                const float negF0 = sampleWorldVis(rg0, camPos, -15.5f, 0.0f, -20.0f);
                CHECK(posF0 == 0.0f && negF0 == 0.0f);

                const uint32_t removeNeighbors[]{12u, 13u, 22u, 23u};
                CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                     makeS9SceneBytes(940u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, {}, removeNeighbors, visGround),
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
                                     makeS9SceneBytes(950u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, secs, {}, visGround),
                                     true, true, rg));
                const float solidVis = sampleWorldVis(rg, camPos, -14.0f, 0.0f, -20.0f);
                const float canopyVis = sampleWorldVis(rg, camPos, 14.0f, 0.0f, -20.0f);
                std::printf("world_depth_test: %s Suite9.5 canopy solidVis=%.3f canopyVis=%.3f\n",
                            backendName, solidVis, canopyVis);
                CHECK(solidVis < 0.05f);
                CHECK(canopyVis > 0.10f && canopyVis < 0.25f);

                // [P2-1]: Night/no-light standalone ResolveScreenShadows returns true with empty handle.
                const float noLightDir[3]{0.0f, -1.0f, 0.0f};
                const auto nightBytes = makeS9SceneBytes(951u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, noLightDir, &pageBuf, secs, {}, visGround);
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

            // 9.6: Regressions for skipped-Heightmap dirty generation loss (ISSUE-1), multi-batch
            // SOLID/CUTOUT HmapSplat & exact half-open integer boundaries (ISSUE-2 & ISSUE-4),
            // VSM Z-slab exit handoff & floating bridge preservation (ISSUE-3), below-horizon
            // neutral 1.0 gate (ISSUE-5), and steep-elevation 0.53 deg penumbra bounds (ISSUE-6).
            {
                // 9.6a [ISSUE-1]: 3-submission skipped-Heightmap dirty-box loss regression.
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
                    const auto qPeak0 = makeFlatQuad(-20.0f, -8.0f, -480.0f, -464.0f, 85.0f, 180u);
                    const auto qPeak1 = makeFlatQuad(-20.0f, -8.0f, -496.0f, -480.0f, 85.0f, 180u);
                    luciora_terrain_section_desc sP0{}, sP1{};
                    CHECK(makeS9Section(bytes, 10u, {-20, 72, -480}, {&qPeak0, 1u}, sP0));
                    CHECK(makeS9Section(bytes, 11u, {-20, 72, -496}, {&qPeak1, 1u}, sP1));
                    secs.push_back(sP0);
                    secs.push_back(sP1);

                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    S9Context ctx{};
                    std::vector<uint8_t> rg0, rg2, rg3;
                    const std::array<float, 3> camPos{0.0f, 6.0f, 0.0f};

                    // Sub 1: cache peak at generation G.
                    CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                         makeS9SceneBytes(960u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, secs, {}, visGround),
                                         true, true, rg0));
                    CHECK(sampleWorldVis(rg0, camPos, -14.0f, 0.0f, -20.0f) < 0.10f);

                    // Sub 2: pure Scene capture removes peak without running Heightmap (gen advances to G+1).
                    const uint32_t removePeak[]{10u, 11u};
                    {
                        WorldRenderer skippedWorld{};
                        std::pmr::monotonic_buffer_resource scratchMem;
                        const auto skipBytes = makeS9SceneBytes(960u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, {}, removePeak, visGround);
                        CHECK(skippedWorld.Capture(scratchMem, skipBytes, ctx.Scene, h->FakeOwner, h->Pipeline->Luisa()));
                    }

                    // Sub 3: empty-delta submission clears DirtySections at gen G+1 -> must trigger fullRebuild and clear peak.
                    CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                         makeS9SceneBytes(960u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, {}, {}, visGround),
                                         false, true, rg2));
                    const float recoveredVis = sampleWorldVis(rg2, camPos, -14.0f, 0.0f, -20.0f);
                    CHECK(ctx.Heightmap.WasUpdatedThisFrame() && ctx.Heightmap.LastUpdatedCells() == shaders::kTitanHmapTotalCells);
                    CHECK(recoveredVis > 0.95f);

                    // Sub 4: stationary follow-up frame hits 0-cell cache cleanly.
                    CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                         makeS9SceneBytes(960u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun8, &pageBuf, {}, {}, visGround),
                                         false, true, rg3));
                    CHECK(!ctx.Heightmap.WasUpdatedThisFrame() && ctx.Heightmap.LastUpdatedCells() == 0u);
                    std::printf("world_depth_test: %s Suite9.6a skipped-gen recoveredVis=%.3f PASS\n", backendName, recoveredVis);
                }

                // 9.6b [ISSUE-2 & ISSUE-4]: MaxClustersPerSplatDispatch limits, multi-batch SOLID/CUTOUT splat
                // parity, and exact integer-boundary half-open projection (zero neighbor bleed on 6-face cubes).
                {
                    DeviceCaps caps128{};
                    caps128.MaxStorageBufferRange = uint64_t{128} << 20;
                    caps128.StorageBufferOffsetAlignment = 256u;
                    const uint32_t max128 = TitanHeightmap::MaxClustersPerSplatDispatch(caps128);
                    CHECK(max128 > 0u && max128 <= 2097152u && (max128 % 64u) == 0u);
                    CHECK(uint64_t{max128} * sizeof(shaders::TitanClusterInstanceData) + 260u <= caps128.MaxStorageBufferRange);

                    DeviceCaps capsD3d{};
                    capsD3d.MaxStorageBufferRange = 0u;
                    const uint32_t maxD3d = TitanHeightmap::MaxClustersPerSplatDispatch(capsD3d);
                    CHECK(maxD3d == 65535u * 64u);

                    auto makeBoxQuads = [](float x0, float y0, float z0, float x1, float y1, float z1) {
                        const std::array<std::array<float, 2>, 4> uv{{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}};
                        return std::array<QuadSpec, 6>{
                            QuadSpec{.Pos = {{{x1, y1, z1}, {x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}}}, .Uv = uv},   // +X (bucket 0)
                            QuadSpec{.Pos = {{{x0, y1, z0}, {x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}}}, .Uv = uv},   // -X (bucket 1)
                            QuadSpec{.Pos = {{{x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {x0, y1, z0}}}, .Uv = uv},   // +Y (bucket 2)
                            QuadSpec{.Pos = {{{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}}}, .Uv = uv},   // -Y (bucket 3)
                            QuadSpec{.Pos = {{{x0, y1, z1}, {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}}}, .Uv = uv},   // +Z (bucket 4)
                            QuadSpec{.Pos = {{{x1, y1, z0}, {x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}}}, .Uv = uv}};  // -Z (bucket 5)
                    };

                    std::vector<uint8_t> bytes;
                    std::vector<luciora_terrain_section_desc> secs;
                    // Unit 6-face cube [0, 1] x [10, 11] x [0, 1] (6 clusters across buckets 0..5).
                    const auto cube1 = makeBoxQuads(0.0f, 10.0f, 0.0f, 1.0f, 11.0f, 1.0f);
                    luciora_terrain_section_desc sCube1{};
                    CHECK(makeS9Section(bytes, 1u, {0, 0, 0}, cube1, sCube1, LUCIORA_SOLID));
                    for (uint32_t b = 0u; b < 6u; ++b) {
                        CHECK(sCube1.layers[0].buckets[b].quad_count == 1u);
                    }
                    secs.push_back(sCube1);

                    // Even-aligned 2x2 6-face block [4, 6] x [18, 20] x [4, 6] (exact 1 Level-1 cell (2, 2)).
                    const auto cube2 = makeBoxQuads(4.0f, 18.0f, 4.0f, 6.0f, 20.0f, 6.0f);
                    luciora_terrain_section_desc sCube2{};
                    CHECK(makeS9Section(bytes, 2u, {0, 16, 0}, cube2, sCube2, LUCIORA_SOLID));
                    secs.push_back(sCube2);

                    // Zero-width vertical panel inside cell (8, 8) at x = 8.25, z in [8, 9], y in [10, 15].
                    const std::array<std::array<float, 2>, 4> defUv{{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}};
                    const QuadSpec qPanel{.Pos = {{{8.25f, 15.0f, 9.0f}, {8.25f, 10.0f, 9.0f}, {8.25f, 10.0f, 8.0f}, {8.25f, 15.0f, 8.0f}}}, .Uv = defUv};
                    luciora_terrain_section_desc sPanel{};
                    CHECK(makeS9Section(bytes, 3u, {0, 0, 0}, {&qPanel, 1u}, sPanel, LUCIORA_SOLID));
                    secs.push_back(sPanel);

                    // Multiple CUTOUT canopy sections (including 6-face cutout leaves [12, 13] x [24, 25] x [12, 13])
                    // so maxSplatBatch = 3u splits across SOLID, across the SOLID/CUTOUT boundary, and across CUTOUT.
                    const auto cutLeaves = makeBoxQuads(12.0f, 24.0f, 12.0f, 13.0f, 25.0f, 13.0f);
                    luciora_terrain_section_desc sCutLeaves{}, sCutOverlap{};
                    CHECK(makeS9Section(bytes, 4u, {0, 16, 0}, cutLeaves, sCutLeaves, LUCIORA_CUTOUT));
                    const auto qCutOver = makeFlatQuad(4.0f, 6.0f, 4.0f, 6.0f, 31.0f, 180u);
                    CHECK(makeS9Section(bytes, 5u, {0, 16, 0}, {&qCutOver, 1u}, sCutOverlap, LUCIORA_CUTOUT));
                    secs.push_back(sCutLeaves);
                    secs.push_back(sCutOverlap);

                    // Same-section, same-bucket multi-plane vertical panels across positive (+X/-X) and negative (+Z/-Z)
                    // integer planes so qMin != qMax inside one cluster never drops outer boundary columns in L0 or L1.
                    const QuadSpec multiPosQuads[]{
                        {.Pos = {{{18.0f, 17.0f, 18.0f}, {18.0f, 10.0f, 18.0f}, {18.0f, 10.0f, 16.0f}, {18.0f, 17.0f, 16.0f}}}, .Uv = defUv},   // +X at x=18
                        {.Pos = {{{20.0f, 17.0f, 18.0f}, {20.0f, 10.0f, 18.0f}, {20.0f, 10.0f, 16.0f}, {20.0f, 17.0f, 16.0f}}}, .Uv = defUv},   // +X at x=20
                        {.Pos = {{{18.0f, 19.0f, 20.0f}, {18.0f, 10.0f, 20.0f}, {18.0f, 10.0f, 22.0f}, {18.0f, 19.0f, 22.0f}}}, .Uv = defUv},   // -X at x=18
                        {.Pos = {{{20.0f, 19.0f, 20.0f}, {20.0f, 10.0f, 20.0f}, {20.0f, 10.0f, 22.0f}, {20.0f, 19.0f, 22.0f}}}, .Uv = defUv}};  // -X at x=20
                    luciora_terrain_section_desc sMultiPos{};
                    CHECK(makeS9Section(bytes, 6u, {16, 8, 16}, multiPosQuads, sMultiPos, LUCIORA_SOLID));
                    CHECK(sMultiPos.layers[0].buckets[0].quad_count == 2u && sMultiPos.layers[0].buckets[1].quad_count == 2u);
                    secs.push_back(sMultiPos);

                    const QuadSpec multiNegQuads[]{
                        {.Pos = {{{-24.0f, 21.0f, -20.0f}, {-24.0f, 10.0f, -20.0f}, {-22.0f, 10.0f, -20.0f}, {-22.0f, 21.0f, -20.0f}}}, .Uv = defUv},   // +Z at z=-20
                        {.Pos = {{{-24.0f, 21.0f, -18.0f}, {-24.0f, 10.0f, -18.0f}, {-22.0f, 10.0f, -18.0f}, {-22.0f, 21.0f, -18.0f}}}, .Uv = defUv},   // +Z at z=-18
                        {.Pos = {{{-18.0f, 23.0f, -20.0f}, {-18.0f, 10.0f, -20.0f}, {-20.0f, 10.0f, -20.0f}, {-20.0f, 23.0f, -20.0f}}}, .Uv = defUv},   // -Z at z=-20
                        {.Pos = {{{-18.0f, 23.0f, -18.0f}, {-18.0f, 10.0f, -18.0f}, {-20.0f, 10.0f, -18.0f}, {-20.0f, 23.0f, -18.0f}}}, .Uv = defUv}};  // -Z at z=-18
                    luciora_terrain_section_desc sMultiNeg{};
                    CHECK(makeS9Section(bytes, 7u, {-24, 8, -24}, multiNegQuads, sMultiNeg, LUCIORA_SOLID));
                    CHECK(sMultiNeg.layers[0].buckets[4].quad_count == 2u && sMultiNeg.layers[0].buckets[5].quad_count == 2u);
                    secs.push_back(sMultiNeg);

                    auto pageBuf = makePageBuf(bytes);
                    CHECK(pageBuf.Gpu);
                    const float sunNoon[3]{0.0f, 1.0f, 0.0f};
                    const auto sBytes = makeS9SceneBytes(961u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sunNoon, &pageBuf, secs, {}, {});

                    S9Context ctxUnbatched{}, ctxBatched{};
                    std::vector<uint16_t> rgUnbatched, rgBatched;
                    std::array<int32_t, 4> ancU{}, ancB{};
                    CHECK(runHmapReadbackStep(ctxUnbatched, bytes, &pageBuf, sBytes, true, 0u, rgUnbatched, ancU));
                    CHECK(runHmapReadbackStep(ctxBatched, bytes, &pageBuf, sBytes, false, 3u, rgBatched, ancB));
                    CHECK(ancU == ancB && rgUnbatched == rgBatched);

                    // Unit cube [0, 1] x [0, 1] -> L0 (0, 0) = 11.0, all 8 surrounding L0 cells = empty.
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 0, 0).first - 11.0f) <= 0.05f);
                    for (int32_t dz = -1; dz <= 1; ++dz) {
                        for (int32_t dx = -1; dx <= 1; ++dx) {
                            if (dx == 0 && dz == 0) continue;
                            const auto [sN, cN] = sampleS9CellWorldY(rgBatched, ancB[1], 0u, dx, dz);
                            CHECK(sN <= -16000.0f && cN <= -16000.0f);
                        }
                    }

                    // 2x2 block [4, 6] x [4, 6] -> L1 (2, 2) solid=20.0, canopy=31.0; all 8 surrounding L1 cells = empty.
                    const auto [l1Solid, l1Canopy] = sampleS9CellWorldY(rgBatched, ancB[1], 1u, 2, 2);
                    CHECK(std::abs(l1Solid - 20.0f) <= 0.05f && std::abs(l1Canopy - 31.0f) <= 0.05f);
                    for (int32_t dz = 1; dz <= 3; ++dz) {
                        for (int32_t dx = 1; dx <= 3; ++dx) {
                            if (dx == 2 && dz == 2) continue;
                            const auto [sN, cN] = sampleS9CellWorldY(rgBatched, ancB[1], 1u, dx, dz);
                            CHECK(sN <= -16000.0f && cN <= -16000.0f);
                        }
                    }

                    // Zero-width vertical panel at x = 8.25, z in [8, 9] -> L0 (8, 8) = 15.0, neighbors (7, 8) & (9, 8) empty.
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 8, 8).first - 15.0f) <= 0.05f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 7, 8).first <= -16000.0f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 9, 8).first <= -16000.0f);

                    // Cutout 6-face leaves [12, 13] x [12, 13] -> L0 (12, 12) solid=empty, canopy=25.0, neighbors empty.
                    const auto [cutS, cutC] = sampleS9CellWorldY(rgBatched, ancB[1], 0u, 12, 12);
                    CHECK(cutS <= -16000.0f && std::abs(cutC - 25.0f) <= 0.05f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 13, 12).second <= -16000.0f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 12, 13).second <= -16000.0f);

                    // Multi-plane +X (x=18,20, z in [16,18]) -> L0 x={17,19} & L1 x={8,9} = 17.0, outer x=16,20 / L1 x=7,10 empty.
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 17, 16).first - 17.0f) <= 0.05f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 19, 16).first - 17.0f) <= 0.05f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 16, 16).first <= -16000.0f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 20, 16).first <= -16000.0f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 1u, 8, 8).first - 17.0f) <= 0.05f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 1u, 9, 8).first - 17.0f) <= 0.05f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 1u, 7, 8).first <= -16000.0f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 1u, 10, 8).first <= -16000.0f);

                    // Multi-plane -X (x=18,20, z in [20,22]) -> L0 x={18,20} & L1 x={9,10} = 19.0, outer x=17,21 / L1 x=8,11 empty.
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 18, 20).first - 19.0f) <= 0.05f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 20, 20).first - 19.0f) <= 0.05f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 17, 20).first <= -16000.0f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, 21, 20).first <= -16000.0f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 1u, 9, 10).first - 19.0f) <= 0.05f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 1u, 10, 10).first - 19.0f) <= 0.05f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 1u, 8, 10).first <= -16000.0f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 1u, 11, 10).first <= -16000.0f);

                    // Negative-coord multi-plane +Z (z=-20,-18, x in [-24,-22]) -> L0 z={-21,-19} & L1 z={-11,-10} = 21.0.
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 0u, -24, -21).first - 21.0f) <= 0.05f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 0u, -24, -19).first - 21.0f) <= 0.05f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, -24, -22).first <= -16000.0f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, -24, -18).first <= -16000.0f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 1u, -12, -11).first - 21.0f) <= 0.05f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 1u, -12, -10).first - 21.0f) <= 0.05f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 1u, -12, -12).first <= -16000.0f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 1u, -12, -9).first <= -16000.0f);

                    // Negative-coord multi-plane -Z (z=-20,-18, x in [-20,-18]) -> L0 z={-20,-18} & L1 z={-10,-9} = 23.0.
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 0u, -20, -20).first - 23.0f) <= 0.05f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 0u, -20, -18).first - 23.0f) <= 0.05f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, -20, -21).first <= -16000.0f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 0u, -20, -17).first <= -16000.0f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 1u, -10, -10).first - 23.0f) <= 0.05f);
                    CHECK(std::abs(sampleS9CellWorldY(rgBatched, ancB[1], 1u, -10, -9).first - 23.0f) <= 0.05f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 1u, -10, -11).first <= -16000.0f);
                    CHECK(sampleS9CellWorldY(rgBatched, ancB[1], 1u, -10, -8).first <= -16000.0f);
                    std::printf("world_depth_test: %s Suite9.6b splat-batch3 & multi-plane exact-bounds PASS (max128=%u)\n", backendName, max128);
                }

                // 9.6c [ISSUE-3]: VSM Z-slab exit handoff (far slab-edge ridge at 32..44 m beyond receiver,
                // plus 240..288 m floating bridge at y = 104 inside VSM coverage preserved unshadowed).
                {
                    const float elev5 = 5.0f * 3.14159265f / 180.0f;
                    const float sun5[3]{0.0f, std::sin(elev5), -std::cos(elev5)};
                    const std::array<float, 3> cam70{0.0f, 70.0f, 0.0f};

                    // Part 1: Receiver at z = -368, y = 34 (inside VSM C2, ~20.5 m horizontal slab reach remaining)
                    // + 10 m ridge (y = 44) at z in [-412, -396] (28..44 m past receiver: outside VSM yet < old 48 m floor).
                    {
                        std::vector<uint8_t> bytes;
                        std::vector<luciora_terrain_section_desc> secs;
                        std::vector<uint32_t> visIds;
                        uint32_t nextId = 1u;
                        for (int32_t xi = -2; xi < 2; ++xi) {
                            for (int32_t zi = 0; zi < 3; ++zi) {
                                const float x0 = float(xi * 16);
                                const float z0 = -384.0f + float(zi * 16);
                                const auto qg = makeFlatQuad(x0, x0 + 16.0f, z0, z0 + 16.0f, 34.0f);
                                luciora_terrain_section_desc sg{};
                                const uint32_t id = nextId++;
                                CHECK(makeS9Section(bytes, id, {xi * 16, 32, -384 + zi * 16}, {&qg, 1u}, sg));
                                secs.push_back(sg);
                                visIds.push_back(id);
                            }
                        }
                        const auto qRidgeL = makeFlatQuad(-28.0f, -16.0f, -412.0f, -396.0f, 44.0f, 180u);
                        const auto qRidgeR = makeFlatQuad(-16.0f, -4.0f, -412.0f, -396.0f, 44.0f, 180u);
                        luciora_terrain_section_desc sRL{}, sRR{};
                        CHECK(makeS9Section(bytes, 20u, {-32, 32, -412}, {&qRidgeL, 1u}, sRL));
                        CHECK(makeS9Section(bytes, 21u, {-16, 32, -412}, {&qRidgeR, 1u}, sRR));
                        secs.push_back(sRL);
                        secs.push_back(sRR);

                        auto pageBuf = makePageBuf(bytes);
                        CHECK(pageBuf.Gpu);
                        S9Context ctx{};
                        std::vector<uint8_t> rg;
                        CHECK(runHorizonStep(ctx, bytes, &pageBuf,
                                             makeS9SceneBytes(962u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sun5, &pageBuf, secs, {}, visIds),
                                             true, true, rg));
                        const float slabEdgeShadow = sampleWorldVis(rg, cam70, -16.0f, 34.0f, -368.0f);
                        const float slabEdgeLit = sampleWorldVis(rg, cam70, 16.0f, 34.0f, -368.0f);
                        CHECK(slabEdgeShadow < 0.10f);
                        CHECK(slabEdgeLit > 0.95f);

                        // Part 2: Near-camera ground z in [-28, -12] at y = 64 + floating bridge deck at z in [-308, -260] (240..288 m away)
                        // at y = 104 (5 deg ray passes underneath at y ~= 85..89 -> VSM lit, Horizon must NOT truncate at 230.4 m and crush it),
                        // paired with a distant mountain beyond VSM's -384 slab on x in [6, 20], z in [-464, -432] at y = 120.
                        std::vector<uint8_t> bytesB;
                        std::vector<luciora_terrain_section_desc> secsB;
                        std::vector<uint32_t> visB;
                        uint32_t idB = 1u;
                        for (int32_t xi = -2; xi < 2; ++xi) {
                            const float x0 = float(xi * 16);
                            const auto qg = makeFlatQuad(x0, x0 + 16.0f, -28.0f, -12.0f, 64.0f);
                            luciora_terrain_section_desc sg{};
                            const uint32_t id = idB++;
                            CHECK(makeS9Section(bytesB, id, {xi * 16, 64, -28}, {&qg, 1u}, sg));
                            secsB.push_back(sg);
                            visB.push_back(id);
                        }
                        for (int32_t zi = 0; zi < 3; ++zi) {
                            const float z0 = -308.0f + float(zi * 16);
                            const auto qBrL = makeFlatQuad(-20.0f, -4.0f, z0, z0 + 16.0f, 104.0f, 180u);
                            luciora_terrain_section_desc sBr{};
                            CHECK(makeS9Section(bytesB, uint32_t(20 + zi), {-20, 96, static_cast<int32_t>(z0)}, {&qBrL, 1u}, sBr));
                            secsB.push_back(sBr);
                        }
                        const auto qFarMtn0 = makeFlatQuad(6.0f, 20.0f, -448.0f, -432.0f, 120.0f, 180u);
                        const auto qFarMtn1 = makeFlatQuad(6.0f, 20.0f, -464.0f, -448.0f, 120.0f, 180u);
                        luciora_terrain_section_desc sFM0{}, sFM1{};
                        CHECK(makeS9Section(bytesB, 30u, {6, 112, -448}, {&qFarMtn0, 1u}, sFM0));
                        CHECK(makeS9Section(bytesB, 31u, {6, 112, -464}, {&qFarMtn1, 1u}, sFM1));
                        secsB.push_back(sFM0);
                        secsB.push_back(sFM1);

                        auto pageB = makePageBuf(bytesB);
                        CHECK(pageB.Gpu);
                        S9Context ctxB{};
                        std::vector<uint8_t> rgB;
                        CHECK(runHorizonStep(ctxB, bytesB, &pageB,
                                             makeS9SceneBytes(963u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sun5, &pageB, secsB, {}, visB),
                                             true, true, rgB));
                        const float underBridgeVis = sampleWorldVis(rgB, cam70, -12.0f, 64.0f, -20.0f);
                        const float farMtnVis = sampleWorldVis(rgB, cam70, 13.0f, 64.0f, -20.0f);
                        CHECK(underBridgeVis > 0.95f);
                        CHECK(farMtnVis < 0.10f);

                        // Part 3: Floating bridge deck right against VSM Z-slab exit at z in [-382, -366], y = 104
                        // (still inside |lz| < 384 while 5 deg ray passes underneath at y ~= 95.8) must remain unshadowed
                        // across IGN phases without blocking the distant mountain at z in [-464, -432].
                        std::vector<uint8_t> bytesC;
                        std::vector<luciora_terrain_section_desc> secsC;
                        std::vector<uint32_t> visC;
                        uint32_t idC = 1u;
                        for (int32_t xi = -2; xi < 2; ++xi) {
                            const float x0 = float(xi * 16);
                            const auto qg = makeFlatQuad(x0, x0 + 16.0f, -28.0f, -12.0f, 64.0f);
                            luciora_terrain_section_desc sg{};
                            const uint32_t id = idC++;
                            CHECK(makeS9Section(bytesC, id, {xi * 16, 64, -28}, {&qg, 1u}, sg));
                            secsC.push_back(sg);
                            visC.push_back(id);
                        }
                        const auto qEdgeBridge = makeFlatQuad(-20.0f, -4.0f, -382.0f, -366.0f, 104.0f, 180u);
                        luciora_terrain_section_desc sEdgeBridge{}, sFM0C{}, sFM1C{};
                        CHECK(makeS9Section(bytesC, 20u, {-20, 96, -382}, {&qEdgeBridge, 1u}, sEdgeBridge));
                        CHECK(makeS9Section(bytesC, 30u, {6, 112, -448}, {&qFarMtn0, 1u}, sFM0C));
                        CHECK(makeS9Section(bytesC, 31u, {6, 112, -464}, {&qFarMtn1, 1u}, sFM1C));
                        secsC.push_back(sEdgeBridge);
                        secsC.push_back(sFM0C);
                        secsC.push_back(sFM1C);

                        auto pageC = makePageBuf(bytesC);
                        CHECK(pageC.Gpu);
                        S9Context ctxC{};
                        std::vector<uint8_t> rgC;
                        CHECK(runHorizonStep(ctxC, bytesC, &pageC,
                                             makeS9SceneBytes(9630u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sun5, &pageC, secsC, {}, visC),
                                             true, true, rgC));
                        float minEdgeBridgeVis = 1.0f;
                        for (float dx = -2.0f; dx <= 2.0f; dx += 0.5f) {
                            for (float dz = -1.5f; dz <= 1.5f; dz += 0.5f) {
                                minEdgeBridgeVis = std::min(minEdgeBridgeVis, sampleWorldVis(rgC, cam70, -12.0f + dx, 64.0f, -20.0f + dz));
                            }
                        }
                        const float edgeFarMtnVis = sampleWorldVis(rgC, cam70, 13.0f, 64.0f, -20.0f);
                        CHECK(minEdgeBridgeVis > 0.95f);
                        CHECK(edgeFarMtnVis < 0.10f);

                        // Part 4: Extreme VSM Z-slab edge receiver at y = 16.75 (pixel (122, 110) -> z ~= -389.486,
                        // ~0.674 m remaining slab reach, ign ~= 0.9533) with a 1 m tall wall at z in [-392, -391]
                        // immediately outside the slab (L1 cell -196).
                        const auto makeWallQuads = [](float x0, float y0, float z0, float x1, float y1, float z1) {
                            const std::array<std::array<float, 2>, 4> uv{{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}};
                            return std::array<QuadSpec, 6>{
                                QuadSpec{.Pos = {{{x1, y1, z1}, {x1, y0, z1}, {x1, y0, z0}, {x1, y1, z0}}}, .Uv = uv},
                                QuadSpec{.Pos = {{{x0, y1, z0}, {x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}}}, .Uv = uv},
                                QuadSpec{.Pos = {{{x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {x0, y1, z0}}}, .Uv = uv},
                                QuadSpec{.Pos = {{{x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}}}, .Uv = uv},
                                QuadSpec{.Pos = {{{x0, y1, z1}, {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}}}, .Uv = uv},
                                QuadSpec{.Pos = {{{x1, y1, z0}, {x1, y0, z0}, {x0, y0, z0}, {x0, y1, z0}}}, .Uv = uv}};
                        };
                        std::vector<uint8_t> bytesD;
                        std::vector<luciora_terrain_section_desc> secsD;
                        std::vector<uint32_t> visD;
                        uint32_t idD = 1u;
                        for (int32_t xi = -2; xi < 2; ++xi) {
                            const float x0 = float(xi * 16);
                            const auto qg = makeFlatQuad(x0, x0 + 16.0f, -391.0f, -375.0f, 16.75f);
                            luciora_terrain_section_desc sg{};
                            const uint32_t id = idD++;
                            CHECK(makeS9Section(bytesD, id, {xi * 16, 16, -391}, {&qg, 1u}, sg));
                            secsD.push_back(sg);
                            visD.push_back(id);
                        }
                        const auto wallL = makeWallQuads(-28.0f, 16.75f, -392.0f, -16.0f, 32.0f, -391.0f);
                        const auto wallR = makeWallQuads(-16.0f, 16.75f, -392.0f, -4.0f, 32.0f, -391.0f);
                        luciora_terrain_section_desc sWallL{}, sWallR{};
                        CHECK(makeS9Section(bytesD, 20u, {-28, 16, -392}, wallL, sWallL));
                        CHECK(makeS9Section(bytesD, 21u, {-16, 16, -392}, wallR, sWallR));
                        secsD.push_back(sWallL);
                        secsD.push_back(sWallR);

                        auto pageD = makePageBuf(bytesD);
                        CHECK(pageD.Gpu);
                        S9Context ctxD{};
                        std::vector<uint8_t> rgD;
                        CHECK(runHorizonStep(ctxD, bytesD, &pageD,
                                             makeS9SceneBytes(9631u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sun5, &pageD, secsD, {}, visD),
                                             true, true, rgD));
                        const float px122_110Vis = static_cast<float>(rgD[(size_t{110u} * kS9W + 122u) * 2u]) / 255.0f;
                        float maxExtremeEdgeShadow = 0.0f;
                        for (uint32_t px = 119u; px <= 125u; ++px) {
                            const float v = static_cast<float>(rgD[(size_t{110u} * kS9W + px) * 2u]) / 255.0f;
                            maxExtremeEdgeShadow = std::max(maxExtremeEdgeShadow, v);
                        }
                        const float extremeEdgeLit = static_cast<float>(rgD[(size_t{110u} * kS9W + 134u) * 2u]) / 255.0f;
                        CHECK(px122_110Vis < 0.10f);
                        CHECK(maxExtremeEdgeShadow < 0.10f);
                        CHECK(extremeEdgeLit > 0.95f);

                        // Part 5: [ISSUE-3-r3-1] 3.4 deg sun with floating bridge z in [-383, -367], y = 94
                        // (|lz| <= 383.75 < 384 inside VSM, ray passes underneath at y ~= 85.8, while L1 cell -192
                        // [-384, -382) straddles the slab exit): pixels (51, 89) and (51, 97) and the entire lit
                        // ground patch must stay seamlessly unshadowed (> 0.95) while the far mountain still shadows.
                        const float elev34 = 3.4f * 3.14159265f / 180.0f;
                        const float sun34[3]{0.0f, std::sin(elev34), -std::cos(elev34)};
                        std::vector<uint8_t> bytesE;
                        std::vector<luciora_terrain_section_desc> secsE;
                        std::vector<uint32_t> visE;
                        uint32_t idE = 1u;
                        for (int32_t xi = -2; xi < 2; ++xi) {
                            for (int32_t zi = -2; zi < 0; ++zi) {
                                const float x0 = float(xi * 16);
                                const float z0 = float(zi * 16);
                                const auto qg = makeFlatQuad(x0, x0 + 16.0f, z0, z0 + 16.0f, 64.0f);
                                luciora_terrain_section_desc sg{};
                                const uint32_t id = idE++;
                                CHECK(makeS9Section(bytesE, id, {xi * 16, 64, zi * 16}, {&qg, 1u}, sg));
                                secsE.push_back(sg);
                                visE.push_back(id);
                            }
                        }
                        const auto qMixedBridge = makeFlatQuad(-20.0f, -4.0f, -383.0f, -367.0f, 94.0f, 180u);
                        luciora_terrain_section_desc sMixedBridge{}, sFM0E{}, sFM1E{};
                        CHECK(makeS9Section(bytesE, 20u, {-20, 88, -383}, {&qMixedBridge, 1u}, sMixedBridge));
                        CHECK(makeS9Section(bytesE, 30u, {6, 112, -448}, {&qFarMtn0, 1u}, sFM0E));
                        CHECK(makeS9Section(bytesE, 31u, {6, 112, -464}, {&qFarMtn1, 1u}, sFM1E));
                        secsE.push_back(sMixedBridge);
                        secsE.push_back(sFM0E);
                        secsE.push_back(sFM1E);

                        auto pageE = makePageBuf(bytesE);
                        CHECK(pageE.Gpu);
                        S9Context ctxE{};
                        std::vector<uint8_t> rgE;
                        CHECK(runHorizonStep(ctxE, bytesE, &pageE,
                                             makeS9SceneBytes(9632u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sun34, &pageE, secsE, {}, visE),
                                             true, true, rgE));
                        const float px51_89Bridge34 = static_cast<float>(rgE[(size_t{89u} * kS9W + 51u) * 2u]) / 255.0f;
                        const float px51_97Bridge34 = static_cast<float>(rgE[(size_t{97u} * kS9W + 51u) * 2u]) / 255.0f;
                        float minMixedBridge34 = 1.0f;
                        for (uint32_t py = 87u; py <= 99u; ++py) {
                            for (uint32_t px = 47u; px <= 55u; ++px) {
                                const float v = static_cast<float>(rgE[(size_t{py} * kS9W + px) * 2u]) / 255.0f;
                                minMixedBridge34 = std::min(minMixedBridge34, v);
                            }
                        }
                        const float mtn34Vis = sampleWorldVis(rgE, cam70, 13.0f, 64.0f, -20.0f);
                        CHECK(px51_89Bridge34 > 0.95f && px51_97Bridge34 > 0.95f);
                        CHECK(minMixedBridge34 > 0.95f);
                        CHECK(mtn34Vis < 0.10f);

                        // Part 6: [ISSUE-3-r3-2 & ISSUE-10] Extreme slab-edge receiver at y = 29 (pixel (123, 114) ~= (-13.667, 29, -388.741)
                        // in L1 cell (-7, -195)) with:
                        // (a) lateral 29.5 m half-slab at x in [-13, -12), z in [-389, -388) inside the same L1 cell;
                        // (b) lateral 44.0 m narrow pillar at the same horizontal position (maxCellTopLz ~= -384.228 < -384.02,
                        //     which passes isHeightOutsideVsmSlab and casts real +Z shadow, independently exercising receiver
                        //     self-cell exclusion while remaining horizontally separated from the true -Z sun ray).
                        std::vector<uint8_t> bytesF;
                        std::vector<luciora_terrain_section_desc> secsF;
                        std::vector<uint32_t> visF;
                        uint32_t idF = 1u;
                        for (int32_t xi = -2; xi < 2; ++xi) {
                            const float x0 = float(xi * 16);
                            const auto qg = makeFlatQuad(x0, x0 + 16.0f, -396.0f, -380.0f, 29.0f);
                            luciora_terrain_section_desc sg{};
                            const uint32_t id = idF++;
                            CHECK(makeS9Section(bytesF, id, {xi * 16, 28, -396}, {&qg, 1u}, sg));
                            secsF.push_back(sg);
                            visF.push_back(id);
                        }
                        std::vector<uint8_t> bytesF2 = bytesF;
                        std::vector<luciora_terrain_section_desc> secsF2 = secsF;

                        const auto sideSlab = makeWallQuads(-13.0f, 29.0f, -389.0f, -12.0f, 29.5f, -388.0f);
                        luciora_terrain_section_desc sSideSlab{};
                        CHECK(makeS9Section(bytesF, 20u, {-16, 28, -392}, sideSlab, sSideSlab));
                        secsF.push_back(sSideSlab);

                        auto pageF = makePageBuf(bytesF);
                        CHECK(pageF.Gpu);
                        S9Context ctxF{};
                        std::vector<uint8_t> rgF;
                        CHECK(runHorizonStep(ctxF, bytesF, &pageF,
                                             makeS9SceneBytes(9633u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sun5, &pageF, secsF, {}, visF),
                                             true, true, rgF));
                        const float px123_114SelfCellVis = static_cast<float>(rgF[(size_t{114u} * kS9W + 123u) * 2u]) / 255.0f;
                        const float px122_114SelfCellVis = static_cast<float>(rgF[(size_t{114u} * kS9W + 122u) * 2u]) / 255.0f;
                        CHECK(px123_114SelfCellVis > 0.95f && px122_114SelfCellVis > 0.95f);

                        const auto sidePillar = makeWallQuads(-13.0f, 29.0f, -389.0f, -12.0f, 44.0f, -388.0f);
                        luciora_terrain_section_desc sSidePillar{};
                        CHECK(makeS9Section(bytesF2, 20u, {-16, 28, -392}, sidePillar, sSidePillar));
                        secsF2.push_back(sSidePillar);

                        auto pageF2 = makePageBuf(bytesF2);
                        CHECK(pageF2.Gpu);
                        S9Context ctxF2{};
                        std::vector<uint8_t> rgF2;
                        CHECK(runHorizonStep(ctxF2, bytesF2, &pageF2,
                                             makeS9SceneBytes(9635u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sun5, &pageF2, secsF2, {}, visF),
                                             true, true, rgF2));
                        const float px123_114SelfPillarVis = static_cast<float>(rgF2[(size_t{114u} * kS9W + 123u) * 2u]) / 255.0f;
                        const float px122_114SelfPillarVis = static_cast<float>(rgF2[(size_t{114u} * kS9W + 122u) * 2u]) / 255.0f;
                        std::vector<uint16_t> hmF2;
                        std::array<int32_t, 4> ancF2{};
                        CHECK(runHmapReadbackStep(ctxF2, bytesF2, &pageF2,
                                                  makeS9SceneBytes(9635u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sun5, &pageF2, {}, {}, visF),
                                                  false, 0u, hmF2, ancF2));
                        CHECK(std::abs(sampleS9CellWorldY(hmF2, ancF2[1], 1u, -7, -195).first - 44.0f) <= 0.05f);
                        CHECK(px123_114SelfPillarVis > 0.95f && px122_114SelfPillarVis > 0.95f);

                        // Part 7: [ISSUE-3-r3-3] 5 deg sun with 12 m solid mountain ridge z in [-396, -384], y in [90, 105]
                        // immediately outside VSM's -384 Z-slab (|lz| >= 384.276): probe pixel (51, 89) (ign ~= 0.9176) and
                        // surrounding patch across all IGN phases must deterministically hit the outer L1 cells (< 0.05).
                        std::vector<uint8_t> bytesG;
                        std::vector<luciora_terrain_section_desc> secsG;
                        std::vector<uint32_t> visG;
                        uint32_t idG = 1u;
                        for (int32_t xi = -2; xi < 2; ++xi) {
                            const float x0 = float(xi * 16);
                            const auto qg = makeFlatQuad(x0, x0 + 16.0f, -28.0f, -12.0f, 64.0f);
                            luciora_terrain_section_desc sg{};
                            const uint32_t id = idG++;
                            CHECK(makeS9Section(bytesG, id, {xi * 16, 64, -28}, {&qg, 1u}, sg));
                            secsG.push_back(sg);
                            visG.push_back(id);
                        }
                        const auto outerRidge = makeWallQuads(-20.0f, 90.0f, -396.0f, -4.0f, 105.0f, -384.0f);
                        luciora_terrain_section_desc sOuterRidge{};
                        CHECK(makeS9Section(bytesG, 20u, {-20, 88, -396}, outerRidge, sOuterRidge));
                        secsG.push_back(sOuterRidge);

                        auto pageG = makePageBuf(bytesG);
                        CHECK(pageG.Gpu);
                        S9Context ctxG{};
                        std::vector<uint8_t> rgG;
                        CHECK(runHorizonStep(ctxG, bytesG, &pageG,
                                             makeS9SceneBytes(9634u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sun5, &pageG, secsG, {}, visG),
                                             true, true, rgG));
                        const float px51_89OuterRidge = static_cast<float>(rgG[(size_t{89u} * kS9W + 51u) * 2u]) / 255.0f;
                        float maxOuterRidgeVis = 0.0f;
                        for (uint32_t py = 86u; py <= 94u; ++py) {
                            for (uint32_t px = 47u; px <= 55u; ++px) {
                                const float v = static_cast<float>(rgG[(size_t{py} * kS9W + px) * 2u]) / 255.0f;
                                maxOuterRidgeVis = std::max(maxOuterRidgeVis, v);
                            }
                        }
                        const float outerRidgeLitRight = sampleWorldVis(rgG, cam70, 12.0f, 64.0f, -20.0f);
                        CHECK(px51_89OuterRidge < 0.05f);
                        CHECK(maxOuterRidgeVis < 0.05f);
                        CHECK(outerRidgeLitRight > 0.95f);

                        // Part 8: [ISSUE-9] Extreme slab-edge receiver at y = 16.75 (pixels (122..125, 110), z ~= -389.486,
                        // ~120.5 m remaining L1 window reach) with a 16 m continuous solid ridge z in [-432, -416], y in [16.75, 32]
                        // (26.5..42.5 m beyond receiver): tightening tEnd to the L1 window exit must hit all IGN phases cleanly.
                        std::vector<uint8_t> bytesH;
                        std::vector<luciora_terrain_section_desc> secsH;
                        std::vector<uint32_t> visH;
                        uint32_t idH = 1u;
                        for (int32_t xi = -2; xi < 2; ++xi) {
                            const float x0 = float(xi * 16);
                            const auto qg = makeFlatQuad(x0, x0 + 16.0f, -391.0f, -375.0f, 16.75f);
                            luciora_terrain_section_desc sg{};
                            const uint32_t id = idH++;
                            CHECK(makeS9Section(bytesH, id, {xi * 16, 16, -391}, {&qg, 1u}, sg));
                            secsH.push_back(sg);
                            visH.push_back(id);
                        }
                        const auto ridge16L = makeWallQuads(-28.0f, 16.75f, -432.0f, -16.0f, 32.0f, -416.0f);
                        const auto ridge16R = makeWallQuads(-16.0f, 16.75f, -432.0f, -4.0f, 32.0f, -416.0f);
                        luciora_terrain_section_desc sRidge16L{}, sRidge16R{};
                        CHECK(makeS9Section(bytesH, 20u, {-28, 16, -432}, ridge16L, sRidge16L));
                        CHECK(makeS9Section(bytesH, 21u, {-16, 16, -432}, ridge16R, sRidge16R));
                        secsH.push_back(sRidge16L);
                        secsH.push_back(sRidge16R);

                        auto pageH = makePageBuf(bytesH);
                        CHECK(pageH.Gpu);
                        S9Context ctxH{};
                        std::vector<uint8_t> rgH;
                        CHECK(runHorizonStep(ctxH, bytesH, &pageH,
                                             makeS9SceneBytes(9636u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sun5, &pageH, secsH, {}, visH),
                                             true, true, rgH));
                        float maxEdge16mRidgeVis = 0.0f;
                        for (uint32_t px = 119u; px <= 125u; ++px) {
                            const float v = static_cast<float>(rgH[(size_t{110u} * kS9W + px) * 2u]) / 255.0f;
                            maxEdge16mRidgeVis = std::max(maxEdge16mRidgeVis, v);
                        }
                        const float edge16mRidgeLit = static_cast<float>(rgH[(size_t{110u} * kS9W + 134u) * 2u]) / 255.0f;
                        CHECK(maxEdge16mRidgeVis < 0.05f);
                        CHECK(edge16mRidgeLit > 0.95f);

                        // Part 9: [ISSUE-3-r4] L0->L1 cascade-boundary handoff at +-255 m:
                        // Camera (0, 6, 0), ground y = 0, 50 deg sun along +X (pixel (177, 89) -> t0 in empty L0 cell 254,
                        // t1 in L1 cell 127 covering solid wall x in [255, 256], y in [294, 303]) and mirror -X (pixel (78, 89)
                        // -> t0 in empty L0 cell -255, t1 in L1 cell -128 covering solid wall x in [-256, -255], y in [294, 303]).
                        const float elev50 = 50.0f * 3.14159265f / 180.0f;
                        const float sunPosX50[3]{std::cos(elev50), std::sin(elev50), 0.0f};
                        const float sunNegX50[3]{-std::cos(elev50), std::sin(elev50), 0.0f};
                        std::vector<uint8_t> bytesI;
                        std::vector<luciora_terrain_section_desc> secsI;
                        std::vector<uint32_t> visI;
                        uint32_t idI = 1u;
                        for (int32_t xi = -2; xi < 2; ++xi) {
                            const float x0 = float(xi * 16);
                            const auto qg = makeFlatQuad(x0, x0 + 16.0f, -32.0f, -16.0f, 0.0f);
                            luciora_terrain_section_desc sg{};
                            const uint32_t id = idI++;
                            CHECK(makeS9Section(bytesI, id, {xi * 16, 0, -32}, {&qg, 1u}, sg));
                            secsI.push_back(sg);
                            visI.push_back(id);
                        }
                        const auto pos255Wall = makeWallQuads(255.0f, 294.0f, -32.0f, 256.0f, 303.0f, -16.0f);
                        const auto neg255Wall = makeWallQuads(-256.0f, 294.0f, -32.0f, -255.0f, 303.0f, -16.0f);
                        luciora_terrain_section_desc sPos255Wall{}, sNeg255Wall{};
                        CHECK(makeS9Section(bytesI, 20u, {240, 288, -32}, pos255Wall, sPos255Wall));
                        CHECK(makeS9Section(bytesI, 21u, {-256, 288, -32}, neg255Wall, sNeg255Wall));
                        secsI.push_back(sPos255Wall);
                        secsI.push_back(sNeg255Wall);

                        auto pageI = makePageBuf(bytesI);
                        CHECK(pageI.Gpu);
                        S9Context ctxI{};
                        std::vector<uint8_t> rgIPos, rgINeg;
                        CHECK(runHorizonStep(ctxI, bytesI, &pageI,
                                             makeS9SceneBytes(9637u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sunPosX50, &pageI, secsI, {}, visI),
                                             true, true, rgIPos));
                        CHECK(runHorizonStep(ctxI, bytesI, &pageI,
                                             makeS9SceneBytes(9637u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sunNegX50, &pageI, {}, {}, visI),
                                             false, true, rgINeg));
                        const float pos255HandoffShadow = static_cast<float>(rgIPos[(size_t{89u} * kS9W + 177u) * 2u]) / 255.0f;
                        const float pos255HandoffLit = static_cast<float>(rgIPos[(size_t{89u} * kS9W + 78u) * 2u]) / 255.0f;
                        const float neg255HandoffShadow = static_cast<float>(rgINeg[(size_t{89u} * kS9W + 78u) * 2u]) / 255.0f;
                        const float neg255HandoffLit = static_cast<float>(rgINeg[(size_t{89u} * kS9W + 177u) * 2u]) / 255.0f;

                        std::printf("world_depth_test: %s Suite9.6c slabEdgeShadow=%.3f slabEdgeLit=%.3f underBridge=%.3f edgeBridgeMin=%.3f extremePx122=%.3f extremeLit=%.3f br34Min=%.3f selfSlab=%.3f selfPillar=%.3f outerRidgeMax=%.3f edge16mMax=%.3f pos255=%.3f neg255=%.3f farMtn=%.3f\n",
                                    backendName, slabEdgeShadow, slabEdgeLit, underBridgeVis, minEdgeBridgeVis, px122_110Vis, extremeEdgeLit, minMixedBridge34, px123_114SelfCellVis, px123_114SelfPillarVis, maxOuterRidgeVis, maxEdge16mRidgeVis, pos255HandoffShadow, neg255HandoffShadow, farMtnVis);
                        CHECK(pos255HandoffShadow < 0.05f && pos255HandoffLit > 0.95f);
                        CHECK(neg255HandoffShadow < 0.05f && neg255HandoffLit > 0.95f);
                    }
                }

                // 9.6d [ISSUE-5 & ISSUE-6]: Below-horizon solar disk (lightDir.y = -0.01) returns neutral 1.0
                // instead of darkening flat 400 m ground, and steep 60 deg sun uses exact tan(60 deg +- 0.265 deg).
                {
                    // ISSUE-5: lightDir.y = -0.01 (~-0.573 deg, full 0.53 deg disk below horizon, still > -0.02 VSM gate).
                    const float sunBelowY = -0.01f;
                    const float sunBelowZ = -std::sqrt(1.0f - sunBelowY * sunBelowY);
                    const float sunBelow[3]{0.0f, sunBelowY, sunBelowZ};
                    std::vector<uint8_t> bytes5;
                    std::vector<luciora_terrain_section_desc> secs5;
                    std::vector<uint32_t> vis5;
                    for (int32_t xi = -2; xi < 2; ++xi) {
                        const float x0 = float(xi * 16);
                        const auto qg = makeFlatQuad(x0, x0 + 16.0f, -28.0f, -12.0f, 64.0f);
                        luciora_terrain_section_desc sg{};
                        const uint32_t id = uint32_t(3 + xi);
                        CHECK(makeS9Section(bytes5, id, {xi * 16, 64, -28}, {&qg, 1u}, sg));
                        secs5.push_back(sg);
                        vis5.push_back(id);
                    }
                    // Same-height distant terrain at z in [-464, -384] (364..444 m away, y = 64.0) + tall mountain at y = 120.
                    for (int32_t zi = 0; zi < 5; ++zi) {
                        const float z0 = -464.0f + float(zi * 16);
                        const auto qFlat = makeFlatQuad(-20.0f, -4.0f, z0, z0 + 16.0f, 64.0f);
                        const auto qMtn = makeFlatQuad(4.0f, 20.0f, z0, z0 + 16.0f, 120.0f);
                        luciora_terrain_section_desc sf{}, sm{};
                        CHECK(makeS9Section(bytes5, uint32_t(20 + zi), {-20, 64, static_cast<int32_t>(z0)}, {&qFlat, 1u}, sf));
                        CHECK(makeS9Section(bytes5, uint32_t(30 + zi), {4, 112, static_cast<int32_t>(z0)}, {&qMtn, 1u}, sm));
                        secs5.push_back(sf);
                        secs5.push_back(sm);
                    }
                    auto page5 = makePageBuf(bytes5);
                    CHECK(page5.Gpu);
                    S9Context ctxBelow{};
                    std::vector<uint8_t> rgBelow;
                    const std::array<float, 3> cam70{0.0f, 70.0f, 0.0f};
                    CHECK(runHorizonStep(ctxBelow, bytes5, &page5,
                                         makeS9SceneBytes(964u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sunBelow, &page5, secs5, {}, vis5),
                                         true, false, rgBelow));
                    const float belowFlatVis = sampleWorldVis(rgBelow, cam70, -12.0f, 64.0f, -20.0f);
                    const float belowMtnVis = sampleWorldVis(rgBelow, cam70, 12.0f, 64.0f, -20.0f);
                    CHECK(belowFlatVis == 1.0f && belowMtnVis == 1.0f);

                    // VSM-enabled sunset hillside facing -Z (y=64 at z=-12 sloping to y=60 at z=-28, N ~= (0, 0.970, -0.243),
                    // front-facing to setting sun with y=-20 at wy=62) + distant y=62 plain and y=120 mountain outside VSM slab:
                    // - sunDir.y = -0.01 (full disk below horizon): neutral 1.0 on both plain and mountain;
                    // - sunDir.y = -0.004 (+0.036 deg upper crescent above horizon despite VSM quantizing LightForward.y to +0.005):
                    //   plain stays unshadowed (> 0.98) while distant mountain occludes the remaining solar crescent (< 0.05).
                    std::vector<uint8_t> bytes5Vsm;
                    std::vector<luciora_terrain_section_desc> secs5Vsm;
                    std::vector<uint32_t> vis5Vsm;
                    for (int32_t xi = -2; xi < 2; ++xi) {
                        const float x0 = float(xi * 16);
                        const QuadSpec qSlope{
                            .Pos = {{{x0, 64.0f, -12.0f}, {x0 + 16.0f, 64.0f, -12.0f}, {x0 + 16.0f, 60.0f, -28.0f}, {x0, 60.0f, -28.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}}};
                        luciora_terrain_section_desc sg{};
                        const uint32_t id = uint32_t(3 + xi);
                        CHECK(makeS9Section(bytes5Vsm, id, {xi * 16, 56, -28}, {&qSlope, 1u}, sg));
                        secs5Vsm.push_back(sg);
                        vis5Vsm.push_back(id);
                    }
                    for (int32_t zi = 0; zi < 5; ++zi) {
                        const float z0 = -464.0f + float(zi * 16);
                        const auto qFlat = makeFlatQuad(-20.0f, -4.0f, z0, z0 + 16.0f, 62.0f);
                        const auto qMtn = makeFlatQuad(4.0f, 20.0f, z0, z0 + 16.0f, 120.0f);
                        luciora_terrain_section_desc sf{}, sm{};
                        CHECK(makeS9Section(bytes5Vsm, uint32_t(20 + zi), {-20, 56, static_cast<int32_t>(z0)}, {&qFlat, 1u}, sf));
                        CHECK(makeS9Section(bytes5Vsm, uint32_t(30 + zi), {4, 112, static_cast<int32_t>(z0)}, {&qMtn, 1u}, sm));
                        secs5Vsm.push_back(sf);
                        secs5Vsm.push_back(sm);
                    }
                    auto page5Vsm = makePageBuf(bytes5Vsm);
                    CHECK(page5Vsm.Gpu);
                    S9Context ctxBelowVsm{};
                    std::vector<uint8_t> rgBelowVsm;
                    CHECK(runHorizonStep(ctxBelowVsm, bytes5Vsm, &page5Vsm,
                                         makeS9SceneBytes(9640u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sunBelow, &page5Vsm, secs5Vsm, {}, vis5Vsm),
                                         true, true, rgBelowVsm));
                    CHECK(sampleWorldVis(rgBelowVsm, cam70, -12.0f, 62.0f, -20.0f) == 1.0f);
                    CHECK(sampleWorldVis(rgBelowVsm, cam70, 12.0f, 62.0f, -20.0f) == 1.0f);

                    const float sunCrescentY = -0.004f;
                    const float sunCrescent[3]{0.0f, sunCrescentY, -std::sqrt(1.0f - sunCrescentY * sunCrescentY)};
                    S9Context ctxCrescent{};
                    std::vector<uint8_t> rgCrescent;
                    CHECK(runHorizonStep(ctxCrescent, bytes5Vsm, &page5Vsm,
                                         makeS9SceneBytes(9641u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sunCrescent, &page5Vsm, secs5Vsm, {}, vis5Vsm),
                                         false, true, rgCrescent));
                    const float crescentFlatVis = sampleWorldVis(rgCrescent, cam70, -12.0f, 62.0f, -20.0f);
                    const float crescentMtnVis = sampleWorldVis(rgCrescent, cam70, 12.0f, 62.0f, -20.0f);
                    CHECK(crescentFlatVis > 0.98f && crescentMtnVis < 0.05f);

                    // Half-set sun straddling horizon standalone (lightDir.y = -0.002, ~-0.115 deg): flat ground stays 1.0, tall mountain still occludes.
                    const float sunHalfY = -0.002f;
                    const float sunHalf[3]{0.0f, sunHalfY, -std::sqrt(1.0f - sunHalfY * sunHalfY)};
                    S9Context ctxHalf{};
                    std::vector<uint8_t> rgHalf;
                    CHECK(runHorizonStep(ctxHalf, bytes5, &page5,
                                         makeS9SceneBytes(965u, {0, 70, 0}, {0.0f, 0.0f, 0.0f}, sunHalf, &page5, secs5, {}, vis5),
                                         false, false, rgHalf));
                    const float halfFlatVis = sampleWorldVis(rgHalf, cam70, -12.0f, 64.0f, -20.0f);
                    const float halfMtnVis = sampleWorldVis(rgHalf, cam70, 12.0f, 64.0f, -20.0f);
                    CHECK(halfFlatVis > 0.98f && halfMtnVis < 0.05f);

                    // ISSUE-6: Steep 60 deg sun (tan = 1.73205, physical [tan(59.735), tan(60.265)] = [1.7136, 1.7509];
                    // old tanElev +- 0.004625 gave [1.7274, 1.7367], which misclassifies slopes 1.721 as 1.0 and 1.743 as 0.0).
                    const float elev60 = 60.0f * 3.14159265f / 180.0f;
                    const float sun60[3]{0.0f, std::sin(elev60), -std::cos(elev60)};
                    std::vector<uint8_t> bytes6;
                    std::vector<luciora_terrain_section_desc> secs6;
                    std::vector<uint32_t> vis6;
                    for (int32_t xi = -2; xi < 2; ++xi) {
                        const float x0 = float(xi * 16);
                        const auto qg = makeFlatQuad(x0, x0 + 16.0f, -28.0f, -12.0f, 0.0f);
                        luciora_terrain_section_desc sg{};
                        const uint32_t id = uint32_t(3 + xi);
                        CHECK(makeS9Section(bytes6, id, {xi * 16, 0, -28}, {&qg, 1u}, sg));
                        secs6.push_back(sg);
                        vis6.push_back(id);
                    }
                    // 48 m deep 2m-stepped constant-slope ramps (one section/cluster per 2 m L1 cell) spanning
                    // z in [-468, -420] (t = 400..448 m from z = -20; VSM 60 deg slab reach ~190 m -> ~36 m step):
                    // Left ramp S_lo = 1.7220 (max slope <= 1.7263 < old 1.7274 -> old bug gave 1.000 on every pixel);
                    // Right ramp S_hi = 1.7420 (min slope >= 1.7376 > old 1.7367 -> old bug gave 0.000 on every pixel).
                    uint32_t rampId = 20u;
                    for (int32_t c = 0; c < 24; ++c) {
                        const int32_t zCell = -468 + c * 2;
                        const float z0 = float(zCell);
                        const float tCenter = -20.0f - (z0 + 1.0f);
                        const float yLo = 0.35f + tCenter * 1.7220f;
                        const float yHi = 0.35f + tCenter * 1.7420f;
                        const auto qLo = makeFlatQuad(-20.0f, -4.0f, z0, z0 + 2.0f, yLo, 180u);
                        const auto qHi = makeFlatQuad(4.0f, 20.0f, z0, z0 + 2.0f, yHi, 180u);
                        luciora_terrain_section_desc sLo{}, sHi{};
                        CHECK(makeS9Section(bytes6, rampId++, {-20, static_cast<int32_t>(std::floor(yLo)), zCell}, {&qLo, 1u}, sLo));
                        CHECK(makeS9Section(bytes6, rampId++, {4, static_cast<int32_t>(std::floor(yHi)), zCell}, {&qHi, 1u}, sHi));
                        secs6.push_back(sLo);
                        secs6.push_back(sHi);
                    }
                    auto page6 = makePageBuf(bytes6);
                    CHECK(page6.Gpu);
                    S9Context ctx60{};
                    std::vector<uint8_t> rg60;
                    const std::array<float, 3> cam6{0.0f, 6.0f, 0.0f};
                    CHECK(runHorizonStep(ctx60, bytes6, &page6,
                                         makeS9SceneBytes(966u, {0, 6, 0}, {0.0f, 0.0f, 0.0f}, sun60, &page6, secs6, {}, vis6),
                                         true, true, rg60));
                    float loSum = 0.0f, hiSum = 0.0f;
                    uint32_t patchCount = 0u;
                    for (float dx = -3.0f; dx <= 3.0f; dx += 0.25f) {
                        loSum += sampleWorldVis(rg60, cam6, -12.0f + dx, 0.0f, -20.0f);
                        hiSum += sampleWorldVis(rg60, cam6, 12.0f + dx, 0.0f, -20.0f);
                        ++patchCount;
                    }
                    const float penumbraLoVis = loSum / float(patchCount);
                    const float penumbraHiVis = hiSum / float(patchCount);
                    std::printf("world_depth_test: %s Suite9.6d belowFlat=%.3f crescentFlat=%.3f crescentMtn=%.3f halfMtn=%.3f 60degLo=%.3f 60degHi=%.3f\n",
                                backendName, belowFlatVis, crescentFlatVis, crescentMtnVis, halfMtnVis, penumbraLoVis, penumbraHiVis);
                    CHECK(penumbraLoVis > 0.72f && penumbraLoVis < 0.96f);
                    CHECK(penumbraHiVis > 0.04f && penumbraHiVis < 0.28f);
                }
            }
        }

        // ---------------------------------------------------------------------
        // Suite 10: [CP-6] CORTAO 2D-Hemisphere AO, BentNormal, Thin-Strip
        // Zero Halo, Slanted 70 deg Wall, Temporal Convergence/Reset, & GTSO
        // ---------------------------------------------------------------------
        {
            constexpr uint32_t kS10W = 256u;
            constexpr uint32_t kS10H = 256u;
            const uint64_t aoPitchAlign = std::lcm(uint64_t(8u), std::max<uint64_t>(8u, h->Pipeline->Luisa().Caps().TextureDataPitchAlignment));
            const uint32_t aoRowBytes = kS10W * 8u;  // RGBA16_FLOAT
            const uint32_t aoPitch = static_cast<uint32_t>((uint64_t{aoRowBytes} + aoPitchAlign - 1u) / aoPitchAlign * aoPitchAlign);
            const uint64_t aoReadbackBytes = uint64_t{aoPitch} * kS10H;
            const uint32_t packedRowBytes = kS10W * 4u;  // R32_UINT
            const uint32_t packedPitch = static_cast<uint32_t>((uint64_t{packedRowBytes} + aoPitchAlign - 1u) / aoPitchAlign * aoPitchAlign);
            const uint64_t packedReadbackBytes = uint64_t{packedPitch} * kS10H;

            auto& device = h->DeviceCtx->GetDevice();
            auto rbAo = device
                            .CreateBuffer({.Size = aoReadbackBytes,
                                           .Memory = radray::gpu::MemoryType::HostReadBack,
                                           .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                            .Release();
            auto rbPacked = device
                                .CreateBuffer({.Size = packedReadbackBytes,
                                               .Memory = radray::gpu::MemoryType::HostReadBack,
                                               .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                .Release();
            CHECK(rbAo);
            CHECK(rbPacked);

            auto halfBitsToFloat = [](uint16_t bits) noexcept -> float {
                const uint32_t sign = (uint32_t{bits} & 0x8000u) << 16u;
                const uint32_t exp = (uint32_t{bits} >> 10u) & 0x1Fu;
                const uint32_t mant = uint32_t{bits} & 0x03FFu;
                uint32_t fBits = 0u;
                if (exp == 0u) {
                    if (mant == 0u) {
                        fBits = sign;
                    } else {
                        uint32_t m = mant;
                        uint32_t e = 127u - 14u;
                        while ((m & 0x0400u) == 0u) {
                            m <<= 1u;
                            --e;
                        }
                        fBits = sign | (e << 23u) | ((m & 0x03FFu) << 13u);
                    }
                } else if (exp == 31u) {
                    fBits = sign | 0x7F800000u | (mant << 13u);
                } else {
                    fBits = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
                }
                return std::bit_cast<float>(fBits);
            };

            auto splitCameraCoord = [](std::array<float, 3> worldPos, int32_t (&outBlock)[3], float (&outFrac)[3]) noexcept -> bool {
                for (int a = 0; a < 3; ++a) {
                    const float fl = std::floor(worldPos[a]);
                    outBlock[a] = static_cast<int32_t>(fl);
                    outFrac[a] = std::min(worldPos[a] - fl, std::nextafter(1.0f, 0.0f));
                    if (!(outFrac[a] >= 0.0f && outFrac[a] < 1.0f)) return false;
                }
                return true;
            };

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

            struct S10SceneOptions {
                const float* BaseProjection{nullptr};
                std::array<float, 2> JitterNdc{0.0f, 0.0f};
                bool IncludeEnvironment{true};
                uint32_t EnvelopeOptions{0u};
            };

            auto makeS10SceneBytesPoseEx = [&](uint64_t epoch,
                                               std::array<float, 3> camPos,
                                               float yawRad,
                                               std::array<float, 3> prevCamPos,
                                               float prevYawRad,
                                               uint32_t hasHistory,
                                               luciora_gpu_buffer* pageBufPtr,
                                               std::span<const luciora_terrain_section_desc> updates,
                                               std::span<const uint32_t> removed,
                                               std::span<const uint32_t> visibleIds,
                                               const S10SceneOptions& opts) {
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
                float unjitteredProj[16]{};
                if (opts.BaseProjection != nullptr) {
                    std::copy_n(opts.BaseProjection, 16u, unjitteredProj);
                } else {
                    std::copy_n(view.projection, 16u, unjitteredProj);
                }
                std::copy_n(unjitteredProj, 16u, view.projection);
                for (int col = 0; col < 16; col += 4) {
                    view.projection[col + 0] += opts.JitterNdc[0] * unjitteredProj[col + 3];
                    view.projection[col + 1] += opts.JitterNdc[1] * unjitteredProj[col + 3];
                }
                if (!splitCameraCoord(camPos, view.camera_block, view.camera_fraction)) {
                    return std::vector<radray::byte>{};
                }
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
                if (opts.IncludeEnvironment) {
                    luciora_environment_desc envDesc{};
                    envDesc.struct_size = sizeof(envDesc);
                    envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                    envDesc.sun_direction[1] = 1.0f;
                    std::copy_n(unjitteredProj, 16u, envDesc.unjittered_projection);
                    std::copy_n(unjitteredProj, 16u, envDesc.prev_unjittered_projection);
                    makeYawMat(prevYawRad, envDesc.prev_view_rotation);
                    envDesc.prev_camera_delta[0] = prevCamPos[0] - camPos[0];
                    envDesc.prev_camera_delta[1] = prevCamPos[1] - camPos[1];
                    envDesc.prev_camera_delta[2] = prevCamPos[2] - camPos[2];
                    envDesc.jitter_ndc[0] = opts.JitterNdc[0];
                    envDesc.jitter_ndc[1] = opts.JitterNdc[1];
                    envDesc.has_temporal_history = hasHistory;
                    std::vector<radray::byte> envPayload;
                    AppendPod(envPayload, envDesc);
                    appendChunk(4u, envPayload);
                    chunkCount = 4u;
                }

                struct SceneEnvelope {
                    uint32_t Op, TotalSize;
                    uint64_t Epoch;
                    uint32_t Options, ChunkCount;
                    int64_t Now, Fade;
                } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, opts.EnvelopeOptions, chunkCount, 1000, 0};
                std::vector<radray::byte> out;
                AppendPod(out, env);
                out.insert(out.end(), sceneBody.begin(), sceneBody.end());
                return out;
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
                return makeS10SceneBytesPoseEx(epoch, camPos, yawRad, prevCamPos, prevYawRad, hasHistory,
                                               pageBufPtr, updates, removed, visibleIds, S10SceneOptions{});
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
                                     std::vector<float>& outRgba,
                                     uint32_t vpW = kS10W,
                                     uint32_t vpH = kS10H,
                                     std::vector<uint32_t>* outPackedMip0 = nullptr,
                                     bool* outAoActive = nullptr) -> bool {
                const uint32_t vpRowBytes = vpW * 8u;
                const uint32_t vpPitch = static_cast<uint32_t>((uint64_t{vpRowBytes} + aoPitchAlign - 1u) / aoPitchAlign * aoPitchAlign);
                const uint64_t vpReadbackBytes = uint64_t{vpPitch} * vpH;
                const uint32_t pkRowBytes = vpW * 4u;
                const uint32_t pkPitch = static_cast<uint32_t>((uint64_t{pkRowBytes} + aoPitchAlign - 1u) / aoPitchAlign * aoPitchAlign);
                const uint64_t pkReadbackBytes = uint64_t{pkPitch} * vpH;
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
                    radray::gpu::Buffer* RbPacked{};
                    bool WantPacked{};
                    bool AoActive{};
                } state{
                    h.get(), &ctxObj, {}, pageBytes, whitePixels, sceneBytes, pageBufPtr, &whiteTex, uploadPage, sampleCount, vpW, vpH, rbAo.get(), rbPacked.get(), outPackedMip0 != nullptr, false};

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
                    st->AoActive = aoOut.Active && aoOut.Cortao.IsValid();
                    if (!st->AoActive) {
                        return world.WireframeEnabled();
                    }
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

                    if (st->WantPacked && aoOut.PackedMip0.IsValid()) {
                        const auto pkDst = graph.ImportBuffer(st->RbPacked, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                        auto pkCp = graph.AddCopyPass(
                            "Suite10.CopyPacked",
                            Cpy{aoOut.PackedMip0, pkDst},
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
                        pkCp.ReadTexture(aoOut.PackedMip0, {0u, 1u, 0u, 1u}).WriteBuffer(pkDst);
                        graph.MarkOutput(pkDst);
                    }
                    return true;
                };

                h->Scheduler->BeginFrame();
                h->Pipeline->Active = &rp;
                const auto run = h->Scheduler->RunFrame();
                h->Scheduler->WaitIdle();
                h->Pipeline->Active = nullptr;
                if (run == radray::FrameRunResult::DeviceLost || !rp.Ok) return false;
                if (outAoActive != nullptr) *outAoActive = state.AoActive;
                if (!state.AoActive) {
                    outRgba.clear();
                    if (outPackedMip0 != nullptr) outPackedMip0->clear();
                    return true;
                }
                if (!rbAo->InvalidateMappedRange({0u, vpReadbackBytes})) return false;
                outRgba.assign(size_t{vpW} * vpH * 4u, 0.0f);
                const auto* src = static_cast<const uint8_t*>(rbAo->GetMappedData().Get());
                for (uint32_t y = 0u; y < vpH; ++y) {
                    const auto* rowBytes = src + size_t{y} * vpPitch;
                    for (uint32_t x = 0u; x < vpW * 4u; ++x) {
                        uint16_t hWord = 0u;
                        std::memcpy(&hWord, rowBytes + size_t{x} * sizeof(uint16_t), sizeof(uint16_t));
                        outRgba[size_t{y} * vpW * 4u + x] = halfBitsToFloat(hWord);
                    }
                }
                if (outPackedMip0 != nullptr) {
                    if (!rbPacked->InvalidateMappedRange({0u, pkReadbackBytes})) return false;
                    outPackedMip0->assign(size_t{vpW} * vpH, 0u);
                    const auto* pkSrc = static_cast<const uint8_t*>(rbPacked->GetMappedData().Get());
                    for (uint32_t y = 0u; y < vpH; ++y) {
                        std::memcpy(outPackedMip0->data() + size_t{y} * vpW,
                                    pkSrc + size_t{y} * pkPitch,
                                    pkRowBytes);
                    }
                }
                return true;
            };

            auto decodeAoPixel = [&](const std::vector<float>& rgba, uint32_t px, uint32_t py,
                                     float& outAo, float& outConf, std::array<float, 3>& outBent,
                                     uint32_t strideW = kS10W) {
                const size_t idx = (size_t{py} * strideW + px) * 4u;
                const float ex = rgba[idx + 0u] * 2.0f - 1.0f;
                const float ey = rgba[idx + 1u] * 2.0f - 1.0f;
                outAo = rgba[idx + 2u];
                outConf = rgba[idx + 3u];
                float vz = 1.0f - std::abs(ex) - std::abs(ey);
                const float t = std::max(-vz, 0.0f);
                const float vx = ex + (ex >= 0.0f ? -t : t);
                const float vy = ey + (ey >= 0.0f ? -t : t);
                const float invLen = 1.0f / std::max(std::sqrt(vx * vx + vy * vy + vz * vz), 1e-6f);
                outBent = {vx * invLen, vy * invLen, vz * invLen};
            };

            auto unpackPackedViewZ = [](uint32_t packed) noexcept -> float {
                if (packed == 0u) return 0.0f;
                return std::bit_cast<float>(((packed >> 10u) << 9u) | (1u << 8u));
            };

            // 10.1: 90 deg orthogonal corner AO, 45 deg 3D BentNormal accuracy, and bobView translated projection.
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
                std::vector<float> rgba;
                CHECK(runCortaoStep(ctx, bytes, &pageBuf, sceneBytes, true, 12u, rgba));

                auto pxAt = [](float wx, float wy, float wz, float bobY = 0.0f) -> std::pair<uint32_t, uint32_t> {
                    const float d = -wz;
                    const float ndcX = (wx - 1.5f) / d;
                    const float ndcY = (wy - 1.8f + bobY) / d;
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
                CHECK(openConf > 0.05f);
                CHECK(creaseConf > 0.05f);
                CHECK(openAo > 0.96f);
                CHECK(creaseAo < 0.72f);
                CHECK(bisectorDot > 0.92f);
                CHECK(creaseBent[0] > 0.35f);

                // View-bobbing translated projection P_bob = P_base * T(0, -0.40, 0) must reconstruct exact view positions.
                luciora_world_view_desc bobView = MakeBaseView();
                bobView.projection[13] = -0.40f;
                S10SceneOptions bobOpts{};
                bobOpts.BaseProjection = bobView.projection;
                const auto bobBytes = makeS10SceneBytesPoseEx(1011u, {1.5f, 1.8f, 0.0f}, 0.0f, {1.5f, 1.8f, 0.0f}, 0.0f,
                                                              0u, &pageBuf, secs, {}, vis, bobOpts);
                std::vector<float> rgbaBob;
                CHECK(runCortaoStep(ctx, bytes, &pageBuf, bobBytes, false, 12u, rgbaBob));
                const auto [bobOpenX, bobOpenY] = pxAt(4.2f, 0.0f, -5.0f, -0.40f);
                const auto [bobCreaseX, bobCreaseY] = pxAt(0.15f, 0.0f, -5.0f, -0.40f);
                float bobOpenAo = 0.0f, bobOpenConf = 0.0f, bobCreaseAo = 0.0f, bobCreaseConf = 0.0f;
                std::array<float, 3> bobOpenBent{}, bobCreaseBent{};
                decodeAoPixel(rgbaBob, bobOpenX, bobOpenY, bobOpenAo, bobOpenConf, bobOpenBent);
                decodeAoPixel(rgbaBob, bobCreaseX, bobCreaseY, bobCreaseAo, bobCreaseConf, bobCreaseBent);
                const float bobBisDot = bobCreaseBent[0] * invSqrt2 + bobCreaseBent[1] * invSqrt2;
                std::printf("world_depth_test: %s Suite10.1 bobView openAo=%.3f creaseAo=%.3f bisDot=%.3f\n",
                            backendName, bobOpenAo, bobCreaseAo, bobBisDot);
                CHECK(bobOpenConf > 0.05f);
                CHECK(bobCreaseConf > 0.05f);
                CHECK(bobOpenAo > 0.96f);
                CHECK(bobCreaseAo < 0.72f);
                CHECK(bobBisDot > 0.90f);
            }

            // 10.2: 1-pixel thin vertical strip centered on px=128 (x in [0, 104/2048] at z=-6.5 -> [128.0, 129.0]), zero background halo.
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
                constexpr float kStripRightX = 104.0f / 2048.0f;
                const QuadSpec qStrip{
                    .Pos = {{{0.0f, -1.0f, -6.5f}, {kStripRightX, -1.0f, -6.5f}, {kStripRightX, 5.0f, -6.5f}, {0.0f, 5.0f, -6.5f}}},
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
                std::vector<float> rgbaBase, rgbaStrip;
                std::vector<uint32_t> packedStrip;
                CHECK(runCortaoStep(ctxBase, bytes, &pageBuf, baseBytes, true, 12u, rgbaBase));
                CHECK(runCortaoStep(ctxStrip, bytes, &pageBuf, stripBytes, false, 12u, rgbaStrip, kS10W, kS10H, &packedStrip));

                const float z127 = unpackPackedViewZ(packedStrip[128u * kS10W + 127u]);
                const float z128 = unpackPackedViewZ(packedStrip[128u * kS10W + 128u]);
                const float z129 = unpackPackedViewZ(packedStrip[128u * kS10W + 129u]);
                CHECK(z128 > 6.45f && z128 < 6.55f);
                CHECK(z127 > 7.95f && z127 < 8.05f);
                CHECK(z129 > 7.95f && z129 < 8.05f);

                float baseSum = 0.0f, stripSum = 0.0f;
                uint32_t count = 0u;
                for (int32_t side = -1; side <= 1; side += 2) {
                    for (uint32_t off = 4u; off <= 16u; ++off) {
                        const uint32_t px = static_cast<uint32_t>(128 + side * static_cast<int32_t>(off));
                        float bAo = 0.0f, bC = 0.0f, sAo = 0.0f, sC = 0.0f;
                        std::array<float, 3> bN{}, sN{};
                        decodeAoPixel(rgbaBase, px, 128u, bAo, bC, bN);
                        decodeAoPixel(rgbaStrip, px, 128u, sAo, sC, sN);
                        CHECK(bC > 0.05f && sC > 0.05f);
                        baseSum += bAo;
                        stripSum += sAo;
                        ++count;
                    }
                }
                const float baseMean = baseSum / float(count);
                const float stripMean = stripSum / float(count);
                std::printf("world_depth_test: %s Suite10.2 thin-strip z=(%.2f,%.2f,%.2f) baseMean=%.3f stripMean=%.3f drop=%.3f\n",
                            backendName, z127, z128, z129, baseMean, stripMean, baseMean - stripMean);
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
                std::vector<float> rgba;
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

            // 10.4A: Temporal convergence, RGBA16_FLOAT full recovery to 1.0 on occluder removal, & has_temporal_history=0 reset.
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
                auto measureLine = [&](const std::vector<float>& rgba, float& outMean, float& outStd, float& outConf, uint32_t& outValid) {
                    float sum = 0.0f, confSum = 0.0f;
                    uint32_t valid = 0u;
                    constexpr uint32_t kY0 = 96u, kY1 = 160u;
                    constexpr uint32_t kN = kY1 - kY0 + 1u;
                    for (uint32_t py = kY0; py <= kY1; ++py) {
                        float ao = 0.0f, c = 0.0f;
                        std::array<float, 3> b{};
                        decodeAoPixel(rgba, linePx, py, ao, c, b);
                        if (c > 0.05f) ++valid;
                        sum += ao;
                        confSum += c;
                    }
                    outValid = valid;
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
                std::vector<float> rgbaF1, rgbaF8, rgbaReset, rgbaRecovered;
                float mean1 = 0.0f, std1 = 0.0f, conf1 = 0.0f;
                float mean8 = 0.0f, std8 = 0.0f, conf8 = 0.0f;
                float meanR = 0.0f, stdR = 0.0f, confR = 0.0f;
                float meanRec = 0.0f, stdRec = 0.0f, confRec = 0.0f;
                uint32_t valid1 = 0u, valid8 = 0u, validR = 0u, validRec = 0u;
                for (uint32_t f = 0u; f < 12u; ++f) {
                    const auto sb = makeS10SceneBytes(1040u, {1.5f, 1.5f, 0.0f}, 1u, &pageBuf,
                                                      (f == 0u) ? std::span<const luciora_terrain_section_desc>(secs) : std::span<const luciora_terrain_section_desc>{},
                                                      {}, visBoth);
                    std::vector<float> tmp;
                    CHECK(runCortaoStep(ctx, bytes, &pageBuf, sb, f == 0u, 12u, tmp));
                    if (f == 0u) rgbaF1 = std::move(tmp);
                    if (f == 7u) rgbaF8 = std::move(tmp);
                }
                measureLine(rgbaF1, mean1, std1, conf1, valid1);
                measureLine(rgbaF8, mean8, std8, conf8, valid8);

                // Same epoch + has_temporal_history = 1 after removing side wall: must converge all the way to 1.0 (not stall at 250/255).
                for (uint32_t f = 0u; f < 48u; ++f) {
                    const auto sb = makeS10SceneBytes(1040u, {1.5f, 1.5f, 0.0f}, 1u, &pageBuf, {}, {}, visBackOnly);
                    CHECK(runCortaoStep(ctx, bytes, &pageBuf, sb, false, 12u, rgbaRecovered));
                }
                measureLine(rgbaRecovered, meanRec, stdRec, confRec, validRec);

                // Re-occlude for 4 frames, then set has_temporal_history = 0 -> immediate 1-frame reset (conf ~= 1/12).
                for (uint32_t f = 0u; f < 4u; ++f) {
                    const auto sb = makeS10SceneBytes(1040u, {1.5f, 1.5f, 0.0f}, 1u, &pageBuf, {}, {}, visBoth);
                    std::vector<float> tmp;
                    CHECK(runCortaoStep(ctx, bytes, &pageBuf, sb, false, 12u, tmp));
                }
                const auto resetBytes = makeS10SceneBytes(1040u, {1.5f, 1.5f, 0.0f}, 0u, &pageBuf, {}, {}, visBackOnly);
                CHECK(runCortaoStep(ctx, bytes, &pageBuf, resetBytes, false, 12u, rgbaReset));
                measureLine(rgbaReset, meanR, stdR, confR, validR);

                std::printf("world_depth_test: %s Suite10.4A temporal f1(mean=%.3f,std=%.4f,c=%.3f) f8(mean=%.3f,std=%.4f,c=%.3f) rec(mean=%.4f,c=%.3f) reset(mean=%.3f,c=%.3f)\n",
                            backendName, mean1, std1, conf1, mean8, std8, conf8, meanRec, confRec, meanR, confR);
                CHECK(valid1 == 65u && valid8 == 65u && validRec == 65u && validR == 65u);
                CHECK(mean8 < 0.78f);
                CHECK(std8 < std1);
                CHECK(conf8 > 0.60f);
                CHECK(confRec > 0.95f);
                CHECK(meanRec > 0.998f);
                CHECK(confR > 0.06f && confR < 0.11f);
                CHECK(meanR > 0.94f);

                // BentNormal RGBA16_FLOAT octahedral convergence in the (+,+,+) octant (oct > 0.5, fp16 ULP = 1/2048):
                // after 12 occluded frames build full history, removing the side occluder must converge all the way
                // to the unoccluded tilted wall's oct-encoded normal instead of stalling ~0.65 deg away.
                std::vector<uint8_t> tiltBytes;
                luciora_terrain_section_desc secTilt{}, secTiltOcc{};
                const QuadSpec qTilt{
                    .Pos = {{{-2.0f, -2.0f, -2.13f}, {5.0f, -2.0f, -4.93f}, {5.0f, 5.0f, -7.87f}, {-2.0f, 5.0f, -5.07f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qTiltOcc{
                    .Pos = {{{0.85f, -2.0f, -2.5f}, {0.85f, -2.0f, -5.5f}, {0.85f, 5.0f, -5.5f}, {0.85f, 5.0f, -2.5f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                CHECK(makeS10Section(tiltBytes, 1u, {-2, -2, -8}, {&qTilt, 1u}, secTilt));
                CHECK(makeS10Section(tiltBytes, 2u, {0, -2, -6}, {&qTiltOcc, 1u}, secTiltOcc));
                auto tiltPageBuf = makeS10PageBuf(tiltBytes);
                CHECK(tiltPageBuf.Gpu);
                const luciora_terrain_section_desc tiltSecs[]{secTilt, secTiltOcc};
                const uint32_t visTiltOnly[]{1u};
                const uint32_t visTiltOcc[]{1u, 2u};

                S10AoContext ctxTilt{};
                std::vector<float> rgbaTiltRef, rgbaTiltOcc, rgbaTiltRec;
                const auto sbTiltRef = makeS10SceneBytes(1041u, {1.5f, 1.5f, 0.0f}, 0u, &tiltPageBuf, tiltSecs, {}, visTiltOnly);
                CHECK(runCortaoStep(ctxTilt, tiltBytes, &tiltPageBuf, sbTiltRef, true, 12u, rgbaTiltRef));
                const size_t cIdx = (size_t{128u} * kS10W + 128u) * 4u;
                const float refOctX = rgbaTiltRef[cIdx + 0u];
                const float refOctY = rgbaTiltRef[cIdx + 1u];
                CHECK(refOctX > 0.55f && refOctY > 0.55f);

                for (uint32_t f = 0u; f < 12u; ++f) {
                    const auto sb = makeS10SceneBytes(1041u, {1.5f, 1.5f, 0.0f}, f > 0u ? 1u : 0u, &tiltPageBuf, {}, {}, visTiltOcc);
                    CHECK(runCortaoStep(ctxTilt, tiltBytes, &tiltPageBuf, sb, false, 12u, rgbaTiltOcc));
                }
                const float occShift = std::hypot(rgbaTiltOcc[cIdx + 0u] - refOctX, rgbaTiltOcc[cIdx + 1u] - refOctY);
                CHECK(occShift > 0.015f);
                CHECK(rgbaTiltOcc[cIdx + 3u] > 0.90f);

                for (uint32_t f = 0u; f < 32u; ++f) {
                    const auto sb = makeS10SceneBytes(1041u, {1.5f, 1.5f, 0.0f}, 1u, &tiltPageBuf, {}, {}, visTiltOnly);
                    CHECK(runCortaoStep(ctxTilt, tiltBytes, &tiltPageBuf, sb, false, 12u, rgbaTiltRec));
                }
                const float errOctX = std::abs(rgbaTiltRec[cIdx + 0u] - refOctX);
                const float errOctY = std::abs(rgbaTiltRec[cIdx + 1u] - refOctY);
                std::printf("world_depth_test: %s Suite10.4A bent-fp16 ref=(%.5f,%.5f) occShift=%.5f recErr=(%.6f,%.6f)\n",
                            backendName, refOctX, refOctY, occShift, errOctX, errOctY);
                CHECK(errOctX <= (1.0f / 2048.0f + 1e-5f));
                CHECK(errOctY <= (1.0f / 2048.0f + 1e-5f));
            }

            // 10.4B: End-to-end TitanWorldPipeline::SetupGraph GTSO specular anti-leaking
            // and neutral unoccluded rough/grazing specular response when CORTAO is off or unoccluded.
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

                auto runPipelineCase = [&](const char* configJson, float roughness, std::span<const uint32_t> visIds,
                                           float& outCornerLuma, float& outOpenLuma,
                                           float camY = 1.5f, float bobTransY = 0.0f,
                                           float* outMidLuma = nullptr) -> bool {
                    luciora_material_desc mat{};
                    mat.struct_size = sizeof(mat);
                    mat.roughness = roughness;
                    mat.metallic = 1.0f;
                    mat.reflectance = 0.5f;
                    std::vector<uint8_t> matBytes(64u, 0u);
                    std::memcpy(matBytes.data(), &mat, sizeof(mat));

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
                    view.projection[13] += bobTransY;
                    if (!splitCameraCoord({0.0f, camY, 0.0f}, view.camera_block, view.camera_fraction)) return false;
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
                    const uint32_t updatedBytes = static_cast<uint32_t>(sizeof(allSecs));
                    const uint32_t visibleBytes = static_cast<uint32_t>(visIds.size() * sizeof(uint32_t));
                    const uint32_t zero = 0u;
                    std::vector<radray::byte> deltaPayload;
                    AppendPod(deltaPayload, updatedBytes);
                    AppendPod(deltaPayload, visibleBytes);
                    AppendPod(deltaPayload, zero);
                    AppendPod(deltaPayload, zero);
                    AppendBytes(deltaPayload, allSecs, updatedBytes);
                    AppendBytes(deltaPayload, visIds.data(), visibleBytes);

                    luciora_environment_desc envDesc{};
                    envDesc.struct_size = sizeof(envDesc);
                    envDesc.dimension_flags = LUCIORA_DIM_OVERWORLD | LUCIORA_DIM_HAS_SKYLIGHT;
                    envDesc.sun_direction[0] = 0.0f;
                    envDesc.sun_direction[1] = 0.35f;
                    envDesc.sun_direction[2] = 0.9367497f;
                    std::copy_n(view.projection, 16u, envDesc.unjittered_projection);
                    std::copy_n(view.projection, 16u, envDesc.prev_unjittered_projection);
                    std::copy_n(view.view_rotation, 16u, envDesc.prev_view_rotation);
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
                        const float ndcY = (-camY + bobTransY) / d;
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
                    if (outMidLuma != nullptr) {
                        *outMidLuma = lumaAtWorld(-1.45f, -3.80f);
                    }
                    return true;
                };

                const uint32_t visCorner[]{1u, 2u, 3u};
                const uint32_t visShadedCorner[]{1u, 2u, 3u, 4u};
                const uint32_t visFloorOnly[]{1u};
                float cornerAoOn = 0.0f, openAoOn = 0.0f;
                float cornerAoOff = 0.0f, openAoOff = 0.0f;
                CHECK(runPipelineCase(R"({"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})", 0.12f, visCorner, cornerAoOn, openAoOn));
                CHECK(runPipelineCase(R"({"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})", 0.12f, visCorner, cornerAoOff, openAoOff));
                float roughCornerOn = 0.0f, roughOpenOn = 0.0f;
                float roughCornerOff = 0.0f, roughOpenOff = 0.0f;
                CHECK(runPipelineCase(R"({"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})", 0.95f, visFloorOnly, roughCornerOn, roughOpenOn));
                CHECK(runPipelineCase(R"({"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})", 0.95f, visFloorOnly, roughCornerOff, roughOpenOff));

                // Translated bobView projection (camY=1.5, proj[13]=-0.40) is geometrically identical in world space
                // to an unbobbed camera at camY=1.9, proj[13]=0.0: GTSO reflection direction and shaded luma must match.
                float bobCornerLuma = 0.0f, bobMidLuma = 0.0f, bobOpenLuma = 0.0f;
                float eqCornerLuma = 0.0f, eqMidLuma = 0.0f, eqOpenLuma = 0.0f;
                CHECK(runPipelineCase(R"({"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})", 0.35f, visShadedCorner, bobCornerLuma, bobOpenLuma, 1.5f, -0.40f, &bobMidLuma));
                CHECK(runPipelineCase(R"({"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})", 0.35f, visShadedCorner, eqCornerLuma, eqOpenLuma, 1.9f, 0.0f, &eqMidLuma));
                std::printf("world_depth_test: %s Suite10.4B GTSO metallic corner(on=%.4f,off=%.4f) open(on=%.4f,off=%.4f) roughOpen(on=%.4f,off=%.4f) bob(c=%.4f,m=%.4f,o=%.4f) eq(c=%.4f,m=%.4f,o=%.4f)\n",
                            backendName, cornerAoOn, cornerAoOff, openAoOn, openAoOff, roughOpenOn, roughOpenOff,
                            bobCornerLuma, bobMidLuma, bobOpenLuma, eqCornerLuma, eqMidLuma, eqOpenLuma);
                CHECK(openAoOn > cornerAoOn * 1.15f);
                CHECK(cornerAoOff > cornerAoOn * 1.10f);
                CHECK(roughOpenOff > 0.20f);
                CHECK(std::abs(roughOpenOn - roughOpenOff) < 0.015f);
                CHECK(eqOpenLuma > 0.08f);
                CHECK(eqMidLuma > eqCornerLuma + 0.03f && eqMidLuma < eqOpenLuma - 0.03f);
                CHECK(std::abs(bobOpenLuma - eqOpenLuma) < 0.015f);
                CHECK(std::abs(bobMidLuma - eqMidLuma) < 0.015f);
                CHECK(std::abs(bobCornerLuma - eqCornerLuma) < 0.015f);

                // Near-unoccluded GTSO continuity with divergent normal-mapped shading normal (+40 deg) and
                // spatially filtered BentNormal (-34 deg, 114 deg cone separation at roughness = 0.04):
                // alternating AO across 1.0, 2047/2048, 2046/2048, and 254/255 must not cause a specular step flash.
                {
                    constexpr uint32_t kStripW = 5u;
                    const uint32_t stripRowBytes = kStripW * 8u;
                    const uint32_t stripPitch = static_cast<uint32_t>((uint64_t{stripRowBytes} + aoPitchAlign - 1u) / aoPitchAlign * aoPitchAlign);
                    auto rbHdr = device
                                     .CreateBuffer({.Size = stripPitch,
                                                    .Memory = radray::gpu::MemoryType::HostReadBack,
                                                    .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead})
                                     .Release();
                    CHECK(rbHdr);

                    struct GtsoContState {
                        TestHarness* Harness{};
                        radray::gpu::Buffer* RbHdr{};
                    } gState{h.get(), rbHdr.get()};

                    TestFramePipeline::RunParams grp{};
                    grp.HookData = &gState;
                    grp.SetupHook = +[](void* ud, radray::RDGBuilder& graph, radray::FrameSlot&) -> bool {
                        auto* st = static_cast<GtsoContState*>(ud);
                        auto& luisa = st->Harness->Pipeline->Luisa();
                        auto lightProg = luisa.Acquire(shaders::TitanDeferredLightingShaderDesc());
                        if (!lightProg) return false;

                        using radray::gpu::TextureDimension;
                        using radray::gpu::TextureFormat;
                        using radray::gpu::TextureUse;
                        const auto kUploadSrv = TextureUse::Resource | TextureUse::CopyDestination;
                        const auto make2D = [&](uint32_t w, uint32_t hh, TextureFormat fmt, radray::gpu::TextureUses u) {
                            return graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                                        .Width = w,
                                                        .Height = hh,
                                                        .DepthOrArraySize = 1u,
                                                        .MipLevels = 1u,
                                                        .SampleCount = 1u,
                                                        .Format = fmt,
                                                        .Usage = u});
                        };
                        const auto upload2D = [&](radray::RDGTextureHandle tex, uint32_t w, uint32_t hh, const auto& pod) {
                            graph.UploadTexture(
                                tex, {0u, 0u, 0u, 0u, w, hh},
                                radray::RDGTextureUploadSource::Generated(
                                    sizeof(pod), pod,
                                    +[](const std::remove_cvref_t<decltype(pod)>& val, radray::RDGUploadWriteContext& c) noexcept {
                                        if (c.Bytes.size() != sizeof(val)) return false;
                                        std::memcpy(c.Bytes.data(), &val, sizeof(val));
                                        return true;
                                    }));
                        };

                        const auto gbufA = make2D(kStripW, 1u, TextureFormat::RGBA8_UNORM, kUploadSrv);
                        const auto gbufB = make2D(kStripW, 1u, TextureFormat::RGBA16_UINT, kUploadSrv);
                        const auto gbufC = make2D(kStripW, 1u, TextureFormat::RGBA16_UINT, kUploadSrv);
                        const auto depthTex = make2D(kStripW, 1u, TextureFormat::R32_FLOAT, kUploadSrv);
                        const auto tileMask = make2D(1u, 1u, TextureFormat::R32_UINT, kUploadSrv);
                        const auto oneHalfTex = make2D(1u, 1u, TextureFormat::RGBA16_FLOAT, kUploadSrv);
                        const auto zeroHalfTex = make2D(1u, 1u, TextureFormat::RGBA16_FLOAT, kUploadSrv);
                        const auto shadowTex = make2D(1u, 1u, TextureFormat::RGBA8_UNORM, kUploadSrv);
                        const auto cortaoTex = make2D(kStripW, 1u, TextureFormat::RGBA16_FLOAT, kUploadSrv);
                        const auto hdrOut = make2D(kStripW, 1u, TextureFormat::RGBA16_FLOAT,
                                                   TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource);
                        const auto aerialVol = graph.CreateTexture({.Dim = TextureDimension::Dim3D,
                                                                    .Width = 1u,
                                                                    .Height = 1u,
                                                                    .DepthOrArraySize = 1u,
                                                                    .MipLevels = 1u,
                                                                    .SampleCount = 1u,
                                                                    .Format = TextureFormat::RGBA16_FLOAT,
                                                                    .Usage = kUploadSrv});

                        std::array<uint32_t, kStripW> gaData{};
                        gaData.fill(230u | (230u << 8u) | (230u << 16u) | (255u << 24u));
                        upload2D(gbufA, kStripW, 1u, gaData);

                        // Shading normal N tilted +40 deg in XZ: oct01 ~= (0.7281278, 0.5), roughness = 10/255 (~0.04), metallic = 1.0.
                        std::array<std::array<uint16_t, 4>, kStripW> gbData{};
                        gbData.fill({47718u, 32768u, 128u | (128u << 8u), uint16_t(10u | (255u << 8u))});
                        upload2D(gbufB, kStripW, 1u, gbData);

                        std::array<std::array<uint16_t, 4>, kStripW> gcData{};
                        gcData.fill({0u, uint16_t((shaders::kTitanSurfaceValid | shaders::kTitanSurfaceMetallic) << 4u), uint16_t(255u << 8u), 0u});
                        upload2D(gbufC, kStripW, 1u, gcData);

                        std::array<float, kStripW> depthData{};
                        depthData.fill(0.9f);
                        upload2D(depthTex, kStripW, 1u, depthData);

                        const uint32_t tileVal = shaders::kTitanTileMetallic;
                        upload2D(tileMask, 1u, 1u, tileVal);
                        const std::array<uint16_t, 4> oneHalf{0x3C00u, 0x3C00u, 0x3C00u, 0x3C00u};
                        const std::array<uint16_t, 4> zeroHalf{0u, 0u, 0u, 0u};
                        const uint32_t white8 = 0xFFFFFFFFu;
                        upload2D(oneHalfTex, 1u, 1u, oneHalf);
                        upload2D(zeroHalfTex, 1u, 1u, zeroHalf);
                        upload2D(shadowTex, 1u, 1u, white8);

                        const std::array<uint16_t, 4> aerialIdentity{0u, 0u, 0u, 0x3C00u};
                        graph.UploadTexture(
                            aerialVol, {0u, 0u, 0u, 0u, 1u, 1u, 0u, 1u},
                            radray::RDGTextureUploadSource::Generated(
                                sizeof(aerialIdentity), aerialIdentity,
                                +[](const std::array<uint16_t, 4>& val, radray::RDGUploadWriteContext& c) noexcept {
                                    if (c.Bytes.size() != sizeof(val)) return false;
                                    std::memcpy(c.Bytes.data(), &val, sizeof(val));
                                    return true;
                                }));

                        // BentNormal tilted -34 deg in XZ: oct01 ~= (0.298595, 0.5) -> fp16 (0x34C7, 0x3800).
                        // Pixels 0..4 test AO = 1.0 (0x3C00), 2047/2048 (0x3BFF), 2046/2048 (0x3BFE), 2040/2048 (~254/255, 0x3BF8), and 0.5 (0x3800).
                        const std::array<std::array<uint16_t, 4>, kStripW> cortaoData{{
                            {0x34C7u, 0x3800u, 0x3C00u, 0x3C00u},
                            {0x34C7u, 0x3800u, 0x3BFFu, 0x3C00u},
                            {0x34C7u, 0x3800u, 0x3BFEu, 0x3C00u},
                            {0x34C7u, 0x3800u, 0x3BF8u, 0x3C00u},
                            {0x34C7u, 0x3800u, 0x3800u, 0x3C00u},
                        }};
                        upload2D(cortaoTex, kStripW, 1u, cortaoData);

                        // Reversed-Z orthographic InvProj so all 5 pixels share exact view ray (0, 0, -1) and V = (0, 0, 1).
                        shaders::TitanLightingParams lp{};
                        lp.InvProj[0] = 1.0f;
                        lp.InvProj[5] = 1.0f;
                        lp.InvProj[10] = 10.0f;
                        lp.InvProj[14] = -10.1f;
                        lp.InvProj[15] = 1.0f;
                        lp.InvViewRot[0] = lp.InvViewRot[5] = lp.InvViewRot[10] = lp.InvViewRot[15] = 1.0f;
                        lp.AerialMaxDistM = 1000.0f;
                        lp.ScreenWidth = kStripW;
                        lp.ScreenHeight = 1u;
                        lp.DimensionFlags = 1u << 1u;
                        lp.PlanetRadiusKm = 6360.0f;
                        lp.AtmosphereRadiusKm = 6460.0f;
                        lp.CameraAltitudeKm = 0.06f;
                        lp.VsmFlags = shaders::kTitanLightingFlagHasCortao;

                        const LuisaTextureInput aerialSrv{
                            .Texture = aerialVol,
                            .View = {.Dim = TextureDimension::Dim3D,
                                     .Range = radray::gpu::SubresourceRange::AllSub(),
                                     .Usage = radray::gpu::TextureViewUsage::Resource}};
                        if (!AddLuisaComputePass(
                                graph, "Suite10.GtsoContinuity",
                                BindLuisaArgs(lightProg, lp,
                                              LuisaTextureInput{.Texture = gbufA},
                                              LuisaTextureInput{.Texture = gbufB},
                                              LuisaTextureInput{.Texture = gbufC},
                                              LuisaTextureInput{.Texture = depthTex},
                                              LuisaTextureInput{.Texture = tileMask},
                                              LuisaTextureInput{.Texture = zeroHalfTex},
                                              LuisaTextureInput{.Texture = oneHalfTex},
                                              LuisaTextureInput{.Texture = oneHalfTex},
                                              LuisaTextureInput{.Texture = oneHalfTex},
                                              aerialSrv,
                                              LuisaTextureInput{.Texture = shadowTex},
                                              LuisaTextureInput{.Texture = cortaoTex},
                                              LuisaTextureInput{.Texture = hdrOut}),
                                kStripW, 1u, 1u)) {
                            return false;
                        }

                        const auto dst = graph.ImportBuffer(st->RbHdr, radray::gpu::BufferSyncState::Undefined(), radray::gpu::BufferSyncState::HostRead());
                        struct Cpy {
                            radray::RDGTextureHandle Src;
                            radray::RDGBufferHandle Dst;
                            radray::gpu::Texture* Image{};
                        };
                        auto cp = graph.AddCopyPass(
                            "Suite10.CopyGtsoHdr",
                            Cpy{hdrOut, dst},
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
                        cp.ReadTexture(hdrOut, {0u, 1u, 0u, 1u}).WriteBuffer(dst);
                        graph.MarkOutput(dst);
                        return true;
                    };

                    h->Scheduler->BeginFrame();
                    h->Pipeline->Active = &grp;
                    const auto run = h->Scheduler->RunFrame();
                    h->Scheduler->WaitIdle();
                    h->Pipeline->Active = nullptr;
                    CHECK(run != radray::FrameRunResult::DeviceLost && grp.Ok);
                    CHECK(rbHdr->InvalidateMappedRange({0u, stripPitch}));
                    const auto* raw = static_cast<const uint8_t*>(rbHdr->GetMappedData().Get());
                    std::array<float, kStripW> hdrSpec{};
                    for (uint32_t x = 0u; x < kStripW; ++x) {
                        uint16_t hw = 0u;
                        std::memcpy(&hw, raw + size_t{x} * 8u, sizeof(uint16_t));
                        hdrSpec[x] = halfBitsToFloat(hw);
                    }
                    std::printf("world_depth_test: %s Suite10.4B GTSO-continuity hdr=(%.5f,%.5f,%.5f,%.5f,%.5f)\n",
                                backendName, hdrSpec[0], hdrSpec[1], hdrSpec[2], hdrSpec[3], hdrSpec[4]);
                    CHECK(hdrSpec[0] > 0.20f);
                    CHECK(std::abs(hdrSpec[1] - hdrSpec[0]) / hdrSpec[0] < 0.005f);
                    CHECK(std::abs(hdrSpec[2] - hdrSpec[0]) / hdrSpec[0] < 0.005f);
                    CHECK(std::abs(hdrSpec[3] - hdrSpec[0]) / hdrSpec[0] < 0.03f);
                    CHECK(hdrSpec[4] < hdrSpec[0] * 0.10f);
                }
            }

            // 10.4C: Cross-block lateral + forward + yaw motion on a narrow (~10 px) depth island
            // moving ~15 px/frame (> 1.5x island width, falsifying zero or sign-inverted velocity & missing block deltas).
            {
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secBack{}, secPillar{};
                const QuadSpec qBack{
                    .Pos = {{{-6.0f, -3.0f, -8.5f}, {10.0f, -3.0f, -8.5f}, {10.0f, 7.0f, -8.5f}, {-6.0f, 7.0f, -8.5f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qPillar{
                    .Pos = {{{2.30f, -1.0f, -5.0f}, {2.70f, -1.0f, -5.0f}, {2.70f, 4.0f, -5.0f}, {2.30f, 4.0f, -5.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                CHECK(makeS10Section(bytes, 1u, {-6, -3, -9}, {&qBack, 1u}, secBack));
                CHECK(makeS10Section(bytes, 2u, {2, -1, -5}, {&qPillar, 1u}, secPillar));
                auto pageBuf = makeS10PageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc secs[]{secBack, secPillar};
                const uint32_t visBoth[]{1u, 2u};

                S10AoContext ctx{};
                std::vector<float> rgbaLast;
                std::array<float, 3> prevPos{0.80f, 1.50f, 0.30f};
                float prevYaw = 0.0f;
                std::array<float, 3> lastPos = prevPos;
                float lastYaw = 0.0f;
                for (uint32_t f = 0u; f < 5u; ++f) {
                    const std::array<float, 3> curPos{0.80f + 0.42f * float(f), 1.50f, 0.30f - 0.40f * float(f)};
                    const float curYaw = -0.04f * float(f);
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
                // Project tracked narrow pillar center (2.5, 1.5, -5.0) into frame 4 pixel coords.
                const float rx = 2.5f - lastPos[0];
                const float ry = 1.5f - lastPos[1];
                const float rz = -5.0f - lastPos[2];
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
                CHECK(conf >= 0.35f);
                CHECK(ao > 0.90f);

                // Without Environment TLV, velocity is zero so temporal history must not be reused.
                S10SceneOptions noEnvOpts{};
                noEnvOpts.IncludeEnvironment = false;
                const auto noEnv0 = makeS10SceneBytesPoseEx(1049u, {0.80f, 1.50f, 0.30f}, 0.0f, {0.80f, 1.50f, 0.30f}, 0.0f,
                                                            0u, &pageBuf, secs, {}, visBoth, noEnvOpts);
                const auto noEnv1 = makeS10SceneBytesPoseEx(1049u, {1.22f, 1.50f, 0.30f}, 0.0f, {0.80f, 1.50f, 0.30f}, 0.0f,
                                                            1u, &pageBuf, {}, {}, visBoth, noEnvOpts);
                std::vector<float> rgbaNoEnv;
                CHECK(runCortaoStep(ctx, bytes, &pageBuf, noEnv0, false, 12u, rgbaNoEnv));
                CHECK(runCortaoStep(ctx, bytes, &pageBuf, noEnv1, false, 12u, rgbaNoEnv));
                float noEnvAo = 0.0f, noEnvConf = 0.0f;
                std::array<float, 3> noEnvBent{};
                decodeAoPixel(rgbaNoEnv, 128u, 128u, noEnvAo, noEnvConf, noEnvBent);
                CHECK(noEnvConf > 0.06f && noEnvConf < 0.11f);

                // Wireframe frame skips CORTAO and invalidates history so the following solid frame starts fresh.
                for (uint32_t f = 0u; f < 4u; ++f) {
                    const auto sb = makeS10SceneBytes(
                        1051u, {1.50f, 1.50f, 0.0f}, f > 0u ? 1u : 0u, &pageBuf,
                        (f == 0u) ? std::span<const luciora_terrain_section_desc>(secs) : std::span<const luciora_terrain_section_desc>{},
                        {}, visBoth);
                    CHECK(runCortaoStep(ctx, bytes, &pageBuf, sb, false, 12u, rgbaNoEnv));
                }
                S10SceneOptions wireOpts{};
                wireOpts.EnvelopeOptions = 1024u;
                bool wireActive = true;
                const auto wireSb = makeS10SceneBytesPoseEx(1051u, {1.50f, 1.50f, 0.0f}, 0.0f, {1.50f, 1.50f, 0.0f}, 0.0f,
                                                            1u, &pageBuf, {}, {}, visBoth, wireOpts);
                CHECK(runCortaoStep(ctx, bytes, &pageBuf, wireSb, false, 12u, rgbaNoEnv, kS10W, kS10H, nullptr, &wireActive));
                CHECK(!wireActive);
                const auto postWireSb = makeS10SceneBytes(1051u, {1.50f, 1.50f, 0.0f}, 1u, &pageBuf, {}, {}, visBoth);
                CHECK(runCortaoStep(ctx, bytes, &pageBuf, postWireSb, false, 12u, rgbaNoEnv));
                float postWireAo = 0.0f, postWireConf = 0.0f;
                decodeAoPixel(rgbaNoEnv, 128u, 128u, postWireAo, postWireConf, noEnvBent);
                CHECK(postWireConf > 0.06f && postWireConf < 0.11f);
            }

            // 10.4D: Subpixel jitter_ndc temporal tracking & 57 m -> 60 m (> AO radius) disocclusion rejection.
            {
                std::vector<uint8_t> bytes;
                luciora_terrain_section_desc secBack{}, secThin{}, secFg57Back{}, secFg57Side{}, secBg60{};
                const QuadSpec qBack{
                    .Pos = {{{-6.0f, -3.0f, -8.5f}, {6.0f, -3.0f, -8.5f}, {6.0f, 7.0f, -8.5f}, {-6.0f, 7.0f, -8.5f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                constexpr float kJitterHalfW = 18.0f / 2048.0f;
                const QuadSpec qThin{
                    .Pos = {{{-kJitterHalfW, -1.0f, -5.0f}, {kJitterHalfW, -1.0f, -5.0f}, {kJitterHalfW, 4.0f, -5.0f}, {-kJitterHalfW, 4.0f, -5.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qFg57Back{
                    .Pos = {{{0.0f, -6.0f, -57.0f}, {8.0f, -6.0f, -57.0f}, {8.0f, 9.0f, -57.0f}, {0.0f, 9.0f, -57.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qFg57Side{
                    .Pos = {{{-1.8f, -6.0f, -55.2f}, {0.0f, -6.0f, -57.0f}, {0.0f, 9.0f, -57.0f}, {-1.8f, 9.0f, -55.2f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                const QuadSpec qBg60{
                    .Pos = {{{-8.0f, -6.0f, -60.0f}, {8.0f, -6.0f, -60.0f}, {8.0f, 9.0f, -60.0f}, {-8.0f, 9.0f, -60.0f}}},
                    .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                    .R = 255u,
                    .G = 255u,
                    .B = 255u,
                    .Alpha = 255u};
                CHECK(makeS10Section(bytes, 1u, {-6, -3, -9}, {&qBack, 1u}, secBack));
                CHECK(makeS10Section(bytes, 2u, {-1, -1, -5}, {&qThin, 1u}, secThin));
                CHECK(makeS10Section(bytes, 3u, {0, 0, -57}, {&qFg57Back, 1u}, secFg57Back));
                CHECK(makeS10Section(bytes, 4u, {0, 0, -57}, {&qFg57Side, 1u}, secFg57Side));
                CHECK(makeS10Section(bytes, 5u, {0, 0, -60}, {&qBg60, 1u}, secBg60));
                auto pageBuf = makeS10PageBuf(bytes);
                CHECK(pageBuf.Gpu);
                const luciora_terrain_section_desc secs[]{secBack, secThin, secFg57Back, secFg57Side, secBg60};
                const uint32_t visJitter[]{1u, 2u};
                const uint32_t visFg57[]{3u, 4u, 5u};
                const uint32_t visBg60[]{5u};

                S10AoContext ctxJitter{};
                std::vector<float> rgbaJit;
                std::vector<uint32_t> packedJitEven, packedJitOdd;
                for (uint32_t f = 0u; f < 6u; ++f) {
                    S10SceneOptions jitOpts{};
                    jitOpts.JitterNdc = {(f % 2u == 0u) ? (1.0f / 256.0f) : (-1.0f / 256.0f), 0.0f};
                    const auto sb = makeS10SceneBytesPoseEx(
                        1052u, {0.0f, 1.5f, 0.0f}, 0.0f, {0.0f, 1.5f, 0.0f}, 0.0f, f > 0u ? 1u : 0u, &pageBuf,
                        (f == 0u) ? std::span<const luciora_terrain_section_desc>(secs) : std::span<const luciora_terrain_section_desc>{},
                        {}, visJitter, jitOpts);
                    std::vector<uint32_t>* pkOut = (f == 4u) ? &packedJitEven : ((f == 5u) ? &packedJitOdd : nullptr);
                    CHECK(runCortaoStep(ctxJitter, bytes, &pageBuf, sb, f == 0u, 12u, rgbaJit, kS10W, kS10H, pkOut));
                }
                // Verify PackedMip0 proves the subpixel strip actually rasterized at z ~= 5 m on px=128 (+jitter)
                // and px=127 (-jitter), flanked by the z ~= 8.5 m background wall on adjacent columns.
                const float zEven127 = unpackPackedViewZ(packedJitEven[128u * kS10W + 127u]);
                const float zEven128 = unpackPackedViewZ(packedJitEven[128u * kS10W + 128u]);
                const float zEven129 = unpackPackedViewZ(packedJitEven[128u * kS10W + 129u]);
                const float zOdd126 = unpackPackedViewZ(packedJitOdd[128u * kS10W + 126u]);
                const float zOdd127 = unpackPackedViewZ(packedJitOdd[128u * kS10W + 127u]);
                const float zOdd128 = unpackPackedViewZ(packedJitOdd[128u * kS10W + 128u]);
                CHECK(zEven128 > 4.95f && zEven128 < 5.05f);
                CHECK(zEven127 > 8.45f && zEven127 < 8.55f);
                CHECK(zEven129 > 8.45f && zEven129 < 8.55f);
                CHECK(zOdd127 > 4.95f && zOdd127 < 5.05f);
                CHECK(zOdd126 > 8.45f && zOdd126 < 8.55f);
                CHECK(zOdd128 > 8.45f && zOdd128 < 8.55f);

                // Frame 5 has jitterNdc.x = -1/256 (-0.5 px), landing the 1-px strip squarely on px = 127.
                float jitAo = 0.0f, jitConf = 0.0f;
                std::array<float, 3> jitBent{};
                decodeAoPixel(rgbaJit, 127u, 128u, jitAo, jitConf, jitBent);
                std::printf("world_depth_test: %s Suite10.4D jitter-reproj zEven=(%.2f,%.2f,%.2f) zOdd=(%.2f,%.2f,%.2f) px=127 ao=%.3f conf=%.3f\n",
                            backendName, zEven127, zEven128, zEven129, zOdd126, zOdd127, zOdd128, jitAo, jitConf);
                CHECK(jitConf >= 0.45f);

                S10AoContext ctxDisocc{};
                std::vector<float> rgbaFg, rgbaBg;
                for (uint32_t f = 0u; f < 8u; ++f) {
                    const auto sb = makeS10SceneBytes(
                        1053u, {0.0f, 1.5f, 0.0f}, f > 0u ? 1u : 0u, &pageBuf,
                        (f == 0u) ? std::span<const luciora_terrain_section_desc>(secs) : std::span<const luciora_terrain_section_desc>{},
                        {}, visFg57);
                    CHECK(runCortaoStep(ctxDisocc, bytes, &pageBuf, sb, false, 12u, rgbaFg));
                }
                float fgAo = 0.0f, fgConf = 0.0f, bgAo = 0.0f, bgConf = 0.0f;
                std::array<float, 3> fgBent{}, bgBent{};
                decodeAoPixel(rgbaFg, 128u, 128u, fgAo, fgConf, fgBent);
                CHECK(fgConf > 0.60f);
                CHECK(fgAo < 0.88f);
                CHECK(fgBent[0] > 0.12f);

                // Remove 57 m corner -> expose 60 m flat wall (5% rel depth diff, 3 m > 2.5 m AO radius): must reject stale 57 m history.
                const auto sbDisocc = makeS10SceneBytes(1053u, {0.0f, 1.5f, 0.0f}, 1u, &pageBuf, {}, {}, visBg60);
                CHECK(runCortaoStep(ctxDisocc, bytes, &pageBuf, sbDisocc, false, 12u, rgbaBg));
                decodeAoPixel(rgbaBg, 128u, 128u, bgAo, bgConf, bgBent);
                std::printf("world_depth_test: %s Suite10.4D disocc-57to60 fg(ao=%.3f,bx=%.3f,c=%.3f) bg(ao=%.3f,bx=%.3f,c=%.3f)\n",
                            backendName, fgAo, fgBent[0], fgConf, bgAo, bgBent[0], bgConf);
                CHECK(bgConf > 0.06f && bgConf < 0.12f);
                CHECK(bgAo > 0.97f);
                CHECK(std::abs(bgBent[0]) < 0.05f);

                // Near-field disocclusion 0.21875 m -> 0.25 m (12.5% relative depth jump, 3.125 cm):
                // relative error bounds must not be overridden by multi-centimeter fixed floors.
                {
                    std::vector<uint8_t> nearBytes;
                    luciora_terrain_section_desc secNearFgBack{}, secNearFgSide{}, secNearBg{};
                    const QuadSpec qNearFgBack{
                        .Pos = {{{-0.01f, 1.0f, -0.21875f}, {0.50f, 1.0f, -0.21875f}, {0.50f, 2.0f, -0.21875f}, {-0.01f, 2.0f, -0.21875f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qNearFgSide{
                        .Pos = {{{-0.01f, 1.0f, -0.12f}, {-0.01f, 1.0f, -0.21875f}, {-0.01f, 2.0f, -0.21875f}, {-0.01f, 2.0f, -0.12f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qNearBg{
                        .Pos = {{{-1.0f, 0.5f, -0.25f}, {1.0f, 0.5f, -0.25f}, {1.0f, 2.5f, -0.25f}, {-1.0f, 2.5f, -0.25f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    CHECK(makeS10Section(nearBytes, 1u, {-1, 1, -1}, {&qNearFgBack, 1u}, secNearFgBack));
                    CHECK(makeS10Section(nearBytes, 2u, {-1, 1, -1}, {&qNearFgSide, 1u}, secNearFgSide));
                    CHECK(makeS10Section(nearBytes, 3u, {-1, 0, -1}, {&qNearBg, 1u}, secNearBg));
                    auto nearPageBuf = makeS10PageBuf(nearBytes);
                    CHECK(nearPageBuf.Gpu);
                    const luciora_terrain_section_desc nearSecs[]{secNearFgBack, secNearFgSide, secNearBg};
                    const uint32_t visNearFg[]{1u, 2u, 3u};
                    const uint32_t visNearBg[]{3u};

                    S10AoContext ctxNear{};
                    std::vector<float> rgbaNearFg, rgbaNearBg;
                    std::vector<uint32_t> pkNearFg, pkNearBg;
                    for (uint32_t f = 0u; f < 12u; ++f) {
                        const auto sb = makeS10SceneBytes(
                            1054u, {0.0f, 1.5f, 0.0f}, f > 0u ? 1u : 0u, &nearPageBuf,
                            (f == 0u) ? std::span<const luciora_terrain_section_desc>(nearSecs) : std::span<const luciora_terrain_section_desc>{},
                            {}, visNearFg);
                        CHECK(runCortaoStep(ctxNear, nearBytes, &nearPageBuf, sb, f == 0u, 12u, rgbaNearFg, kS10W, kS10H, (f == 11u) ? &pkNearFg : nullptr));
                    }
                    float nFgAo = 0.0f, nFgConf = 0.0f, nBgAo = 0.0f, nBgConf = 0.0f;
                    std::array<float, 3> nFgBent{}, nBgBent{};
                    decodeAoPixel(rgbaNearFg, 128u, 128u, nFgAo, nFgConf, nFgBent);
                    const float zNearFg = unpackPackedViewZ(pkNearFg[128u * kS10W + 128u]);
                    CHECK(zNearFg > 0.215f && zNearFg < 0.222f);
                    CHECK(nFgConf > 0.85f);
                    CHECK(nFgAo < 0.88f);

                    const auto sbNearBg = makeS10SceneBytes(1054u, {0.0f, 1.5f, 0.0f}, 1u, &nearPageBuf, {}, {}, visNearBg);
                    CHECK(runCortaoStep(ctxNear, nearBytes, &nearPageBuf, sbNearBg, false, 12u, rgbaNearBg, kS10W, kS10H, &pkNearBg));
                    decodeAoPixel(rgbaNearBg, 128u, 128u, nBgAo, nBgConf, nBgBent);
                    const float zNearBg = unpackPackedViewZ(pkNearBg[128u * kS10W + 128u]);
                    std::printf("world_depth_test: %s Suite10.4D disocc-near z=(%.5f->%.5f) fg(ao=%.3f,c=%.3f) bg(ao=%.3f,c=%.3f)\n",
                                backendName, zNearFg, zNearBg, nFgAo, nFgConf, nBgAo, nBgConf);
                    CHECK(zNearBg > 0.246f && zNearBg < 0.254f);
                    CHECK(nBgConf > 0.06f && nBgConf < 0.12f);
                    CHECK(nBgAo > 0.98f);
                }

                // Far-field 215 m 70 deg slanted continuous plane under alternating 0.5-pixel horizontal jitter:
                // adjacent taps span ~2.3 m depth difference along the slope (> 2.125 m uncompensated cap)
                // and must retain temporal history via ray-plane predicted depth residual.
                {
                    std::vector<uint8_t> slantBytes;
                    luciora_terrain_section_desc secSlantL{}, secSlantR{};
                    constexpr float kTx = 0.34202014f;
                    constexpr float kTz = -0.93969262f;
                    constexpr float kSpan = 13.0f;
                    const QuadSpec qSlantL{
                        .Pos = {{{-kSpan * kTx, -5.0f, -215.0f - kSpan * kTz},
                                 {0.0f, -5.0f, -215.0f},
                                 {0.0f, 8.0f, -215.0f},
                                 {-kSpan * kTx, 8.0f, -215.0f - kSpan * kTz}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    const QuadSpec qSlantR{
                        .Pos = {{{0.0f, -5.0f, -215.0f},
                                 {kSpan * kTx, -5.0f, -215.0f + kSpan * kTz},
                                 {kSpan * kTx, 8.0f, -215.0f + kSpan * kTz},
                                 {0.0f, 8.0f, -215.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 255u,
                        .G = 255u,
                        .B = 255u,
                        .Alpha = 255u};
                    CHECK(makeS10Section(slantBytes, 1u, {-5, -5, -215}, {&qSlantL, 1u}, secSlantL));
                    CHECK(makeS10Section(slantBytes, 2u, {0, -5, -228}, {&qSlantR, 1u}, secSlantR));
                    auto slantPageBuf = makeS10PageBuf(slantBytes);
                    CHECK(slantPageBuf.Gpu);
                    const luciora_terrain_section_desc slantSecs[]{secSlantL, secSlantR};
                    const uint32_t visSlant[]{1u, 2u};

                    S10AoContext ctxSlant{};
                    std::vector<float> rgbaSlant;
                    std::vector<uint32_t> pkSlant;
                    for (uint32_t f = 0u; f < 8u; ++f) {
                        S10SceneOptions sOpts{};
                        sOpts.JitterNdc = {(f % 2u == 0u) ? 0.0f : (1.0f / 256.0f), 0.0f};
                        const auto sb = makeS10SceneBytesPoseEx(
                            1055u, {0.0f, 1.5f, 0.0f}, 0.0f, {0.0f, 1.5f, 0.0f}, 0.0f, f > 0u ? 1u : 0u, &slantPageBuf,
                            (f == 0u) ? std::span<const luciora_terrain_section_desc>(slantSecs) : std::span<const luciora_terrain_section_desc>{},
                            {}, visSlant, sOpts);
                        CHECK(runCortaoStep(ctxSlant, slantBytes, &slantPageBuf, sb, f == 0u, 12u, rgbaSlant, kS10W, kS10H, (f == 7u) ? &pkSlant : nullptr));
                    }
                    const float zS127 = unpackPackedViewZ(pkSlant[128u * kS10W + 127u]);
                    const float zS128 = unpackPackedViewZ(pkSlant[128u * kS10W + 128u]);
                    float slantAo = 0.0f, slantConf = 0.0f;
                    std::array<float, 3> slantBent{};
                    decodeAoPixel(rgbaSlant, 128u, 128u, slantAo, slantConf, slantBent);
                    std::printf("world_depth_test: %s Suite10.4D slant-215m-70deg z=(%.2f,%.2f) ao=%.3f conf=%.3f\n",
                                backendName, zS127, zS128, slantAo, slantConf);
                    CHECK(zS127 > 209.0f && zS128 > zS127 + 4.0f);
                    CHECK(slantConf >= 0.38f);
                    CHECK(slantAo > 0.93f);
                }
            }

            // 10.5: Odd (127x71) and tiny (1x1) viewport safety (mipCount < 6, odd mip sizes, partial edge filter tiles).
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
                    std::vector<float> rgba;
                    const auto sb = makeS10SceneBytes(1050u, {0.0f, 1.5f, 0.0f}, 0u, &pageBuf, secs, {}, vis);
                    CHECK(runCortaoStep(ctx, bytes, &pageBuf, sb, true, 8u, rgba, dims.first, dims.second));
                    uint32_t validPx = 0u;
                    float minAo = 1.0f;
                    for (uint32_t y = 0u; y < dims.second; ++y) {
                        for (uint32_t x = 0u; x < dims.first; ++x) {
                            const size_t idx = (size_t{y} * dims.first + x) * 4u;
                            const float ao = rgba[idx + 2u];
                            const float conf = rgba[idx + 3u];
                            if (conf > 0.01f) {
                                ++validPx;
                                minAo = std::min(minAo, ao);
                            }
                        }
                    }
                    std::printf("world_depth_test: %s Suite10.5 viewport %ux%u valid=%u minAo=%.3f\n",
                                backendName, dims.first, dims.second, validPx, minAo);
                    if (dims.first == 127u) {
                        CHECK(validPx > 4500u);
                        float edgeAo = 0.0f, edgeConf = 0.0f;
                        std::array<float, 3> edgeBent{};
                        decodeAoPixel(rgba, 126u, 35u, edgeAo, edgeConf, edgeBent, dims.first);
                        CHECK(edgeConf > 0.05f);
                        CHECK(edgeAo > 0.93f);
                    } else {
                        CHECK(validPx == 1u);
                    }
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
                                     FrameReadout& outRo,
                                     bool resident360 = true,
                                     luciora_gpu_buffer* transIdxBuf = nullptr,
                                     bool includeTranslucentDraw = false,
                                     uint32_t extraOptions = 0u) -> bool {
                std::vector<radray::byte> cmds;
                struct PhaseCmd {
                    uint32_t Op, Size, Phase, Reserved;
                } p{25u, sizeof(PhaseCmd), 1u, 0u};
                AppendPod(cmds, p);

                luciora_world_view_desc view = MakeBaseView();
                view.camera_block[1] = 1;
                view.camera_fraction[1] = 0.5f;
                const uint32_t terrainCaps = resident360
                                                 ? uint32_t{LUCIORA_CAP_RESIDENT_360_SCENE}
                                                 : uint32_t{LUCIORA_CAP_SHADER_REPLACEABLE | LUCIORA_CAP_VERTEX_POSITION_KNOWN};
                WorldFrameContext ctx{};
                ctx.Block = &whiteTex;
                ctx.Lightmap = &h->LightTex;
                ctx.MainDepth = &h->DepthTex;
                ctx.Capabilities = terrainCaps;
                ctx.Takeover = resident360 ? LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT : LUCIORA_TAKEOVER_L2_PREP_ELISION;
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
                if (transIdxBuf != nullptr) {
                    AppendPod(resPayload, ResEntry{2u, transIdxBuf});
                }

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

                const uint32_t sceneOptions = (includeTranslucentDraw ? 512u : 0u) | extraOptions;
                struct SceneEnvelope {
                    uint32_t Op, TotalSize;
                    uint64_t Epoch;
                    uint32_t Options, ChunkCount;
                    int64_t Now, Fade;
                } env{26u, static_cast<uint32_t>(sizeof(SceneEnvelope) + sceneBody.size()), epoch, sceneOptions, 4u, 1000, 0};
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
                    domain.Capabilities = terrainCaps;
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

                if (includeTranslucentDraw) {
                    appendTerrainLayer(3u);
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
            luciora_terrain_section_desc secGroundW{}, secGroundE{}, secTower{}, secWall{}, secTowerMoved{};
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
                // Shifted behind-camera tower (same section_id=3) casting shadow onto x in [-5.0, -2.0], z in [-8, +4].
                const QuadSpec qTowerMoved{
                    .Pos = {{{-5.0f, 0.0f, 4.0f}, {-5.0f, 12.0f, 4.0f}, {-2.0f, 12.0f, 4.0f}, {-2.0f, 0.0f, 4.0f}}},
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
                CHECK(makeS11Section(sceneHeap, 3u, {-5, 0, 4}, {&qTowerMoved, 1u}, secTowerMoved));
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

            // 11.2: End-to-end shadows true -> false (with behind-camera tower move + temporal AO continuity) -> true
            // cache-invalidation proof, independent pcss / vsmCascades / horizonShadows proofs, and full-SetupGraph
            // non-L3 standalone contactShadows + dynamic rigid VSM regressions with 0 validation warnings.
            {
                TitanWorldPipeline pipe;
                CHECK(h->UploadHeap(pipe, sceneHeap));

                const auto [shX, shY] = pixelAtWorld(0.0f, 0.0f, -5.0f);
                const auto [litX, litY] = pixelAtWorld(-3.5f, 0.0f, -5.0f);
                const auto [crX, crY] = pixelAtWorld(2.85f, 0.0f, -5.0f);

                // Frame 1 & 1b (hasTemporalHistory=1): shadows=true, ao=cortao -> tower casts shadow at (0, 0, -5), (-3.5, 0, -5) is lit.
                CHECK(pipe.Configure(
                    R"({"shadows":true,"vsmCascades":4,"pcss":true,"contactShadows":true,"horizonShadows":true,"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":-1.5,"bloomStrength":0.0})"));
                FrameReadout roOn1{}, roOn1Hist{};
                CHECK(runTitanFrame(pipe, 1120u, sun45, commonSecs, commonVis, false, 0u, nullptr, roOn1));
                CHECK(runTitanFrame(pipe, 1120u, sun45, {}, commonVis, false, 1u, nullptr, roOn1Hist));
                const float shOn1 = lumaAt(roOn1Hist, shX, shY);
                const float litOn1 = lumaAt(roOn1Hist, litX, litY);

                // Frame 2 (hasTemporalHistory=1): hot-toggle shadows=false while moving behind-camera tower to [-5, -2].
                // Both ground probes become unshadowed while temporal CORTAO remains active on the wall crease.
                CHECK(pipe.Configure(
                    R"({"shadows":false,"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":-1.5,"bloomStrength":0.0})"));
                FrameReadout roOffAoOn{};
                const luciora_terrain_section_desc movedUpdate[]{secTowerMoved};
                CHECK(runTitanFrame(pipe, 1120u, sun45, movedUpdate, commonVis, false, 1u, nullptr, roOffAoOn));
                const float shOff = lumaAt(roOffAoOn, shX, shY);
                const float litOff = lumaAt(roOffAoOn, litX, litY);
                const float crOffAoOn = lumaAt(roOffAoOn, crX, crY);

                // Frame 2b (hasTemporalHistory=1, empty delta clears rawScene->DirtySections while VSM is still disabled):
                // ao=off brightens the crease, proving CORTAO bit 4 remained active in Frame 2.
                CHECK(pipe.Configure(
                    R"({"shadows":false,"ao":"off","autoExposure":false,"exposureEv":-1.5,"bloomStrength":0.0})"));
                FrameReadout roOffAoOff{};
                CHECK(runTitanFrame(pipe, 1120u, sun45, {}, commonVis, false, 1u, nullptr, roOffAoOff));
                const float crOffAoOff = lumaAt(roOffAoOff, crX, crY);

                // Frame 3 & 3b (hasTemporalHistory=1, empty delta): hot-toggle shadows=true + ao=cortao back on.
                // Stale VSM pages from Frame 1 MUST have been invalidated: (0, 0, -5) is now LIT and (-3.5, 0, -5) is SHADOWED,
                // while temporal CORTAO cleanly recovers without stale history corruption.
                CHECK(pipe.Configure(
                    R"({"shadows":true,"vsmCascades":4,"pcss":true,"contactShadows":true,"horizonShadows":true,"ao":"cortao","aoQuality":"medium","aoRadius":2.5,"autoExposure":false,"exposureEv":-1.5,"bloomStrength":0.0})"));
                FrameReadout roOn2{}, roOn2Hist{};
                CHECK(runTitanFrame(pipe, 1120u, sun45, {}, commonVis, false, 1u, nullptr, roOn2));
                CHECK(runTitanFrame(pipe, 1120u, sun45, {}, commonVis, false, 1u, nullptr, roOn2Hist));
                const float oldSpotLit = lumaAt(roOn2Hist, shX, shY);
                const float newSpotShadow = lumaAt(roOn2Hist, litX, litY);
                const float crReOnAo = lumaAt(roOn2Hist, crX, crY);

                // Direct vsm_pages proof across shadows=false -> shadows=true: re-enable Frame A is Red (dirty redraw),
                // stationary Frame B is Green (static cache hit).
                const auto [vpToggleX, vpToggleY] = pixelAtWorld(-1.0f, 0.0f, -5.25f);
                CHECK(pipe.Configure(
                    R"({"shadows":false,"debugView":"vsm_pages","ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                FrameReadout roVpOff{}, roVpReOn1{}, roVpReOn2{};
                CHECK(runTitanFrame(pipe, 1120u, sun45, {}, commonVis, false, 1u, nullptr, roVpOff));
                CHECK(pipe.Configure(
                    R"({"shadows":true,"debugView":"vsm_pages","ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                CHECK(runTitanFrame(pipe, 1120u, sun45, {}, commonVis, false, 1u, nullptr, roVpReOn1));
                CHECK(runTitanFrame(pipe, 1120u, sun45, {}, commonVis, false, 1u, nullptr, roVpReOn2));
                const auto vpOffRgb = rgbAt(roVpOff, vpToggleX, vpToggleY);
                const auto vpReOn1Rgb = rgbAt(roVpReOn1, vpToggleX, vpToggleY);
                const auto vpReOn2Rgb = rgbAt(roVpReOn2, vpToggleX, vpToggleY);

                std::printf("world_depth_test: %s Suite11.2 toggle shOn1=%.3f litOn1=%.3f shOff=%.3f litOff=%.3f oldSpotLit=%.3f newSpotSh=%.3f crease(aoOn=%.3f,aoOff=%.3f,reAo=%.3f) vp(re1=%u,%u,%u re2=%u,%u,%u)\n",
                            backendName, shOn1, litOn1, shOff, litOff, oldSpotLit, newSpotShadow,
                            crOffAoOn, crOffAoOff, crReOnAo,
                            vpReOn1Rgb[0], vpReOn1Rgb[1], vpReOn1Rgb[2],
                            vpReOn2Rgb[0], vpReOn2Rgb[1], vpReOn2Rgb[2]);
                CHECK(litOn1 > shOn1 * 1.20f);
                CHECK(shOff > shOn1 * 1.20f);
                CHECK(std::abs(shOff - litOff) < 0.06f);
                CHECK(crOffAoOff > crOffAoOn + 0.01f);
                CHECK(crOffAoOff > crReOnAo + 0.01f);
                CHECK(oldSpotLit > newSpotShadow * 1.20f);
                CHECK(std::abs(oldSpotLit - litOn1) < 0.05f);
                CHECK(std::abs(newSpotShadow - shOn1) < 0.05f);
                CHECK(std::abs(int(vpOffRgb[0]) - 71) <= 2 &&
                      std::abs(int(vpOffRgb[1]) - 31) <= 2 &&
                      std::abs(int(vpOffRgb[2]) - 71) <= 2);
                CHECK(vpReOn1Rgb[0] > vpReOn1Rgb[1] + 80u && vpReOn1Rgb[0] > vpReOn1Rgb[2] + 80u);
                CHECK(vpReOn2Rgb[1] > vpReOn2Rgb[0] + 80u && vpReOn2Rgb[1] > vpReOn2Rgb[2] + 80u);
                pipe.OnDeactivate();

                // Independent config-key proofs for pcss (soft penumbra vs sharp PCF),
                // vsmCascades (4 vs 2 outer radius at z=-96 m), and horizonShadows (180 m distant mountain).
                {
                    std::vector<uint8_t> cfgKeyHeap;
                    std::vector<luciora_terrain_section_desc> cfgSecs;
                    std::vector<uint32_t> cfgVis;
                    uint32_t nextCfgSec = 1u;
                    for (int32_t gz = -112; gz < 0; gz += 16) {
                        for (int32_t gx = -16; gx < 16; gx += 16) {
                            const float zMax = std::min(float(gz + 16), -2.0f);
                            const QuadSpec qg{
                                .Pos = {{{float(gx), 0.0f, zMax}, {float(gx + 16), 0.0f, zMax}, {float(gx + 16), 0.0f, float(gz)}, {float(gx), 0.0f, float(gz)}}},
                                .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                .R = 220u,
                                .G = 220u,
                                .B = 220u,
                                .Alpha = 255u};
                            luciora_terrain_section_desc sg{};
                            CHECK(makeS11Section(cfgKeyHeap, nextCfgSec, {gx, 0, gz}, {&qg, 1u}, sg));
                            cfgSecs.push_back(sg);
                            cfgVis.push_back(nextCfgSec);
                            ++nextCfgSec;
                        }
                    }
                    // High behind-camera blocker at x in [-6, 0], y in [26, 36], z = +25 casts shadow edge at x = 0 on z = -5
                    // with ~44 m blocker distance (~0.41 m PCSS penumbra straddling px=31 and px=32).
                    {
                        const QuadSpec qHighBlocker{
                            .Pos = {{{-6.0f, 26.0f, 25.0f}, {-6.0f, 36.0f, 25.0f}, {0.0f, 36.0f, 25.0f}, {0.0f, 26.0f, 25.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        luciora_terrain_section_desc sb{};
                        CHECK(makeS11Section(cfgKeyHeap, nextCfgSec++, {-6, 26, 25}, {&qHighBlocker, 1u}, sb));
                        cfgSecs.push_back(sb);
                    }
                    // Far blocker at z = -88, y in [0, 16], x in [-8, 8] casts shadow onto ground z in [-104, -88]
                    // (probed at py=31 -> wz=-96 m, lightY=+67.2 m: inside cascade 2 [128 m], outside cascade 1 [48 m]).
                    {
                        const QuadSpec qFarBlocker{
                            .Pos = {{{-8.0f, 0.0f, -88.0f}, {-8.0f, 16.0f, -88.0f}, {8.0f, 16.0f, -88.0f}, {8.0f, 0.0f, -88.0f}}},
                            .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                            .R = 180u,
                            .G = 180u,
                            .B = 180u,
                            .Alpha = 255u};
                        luciora_terrain_section_desc sf{};
                        CHECK(makeS11Section(cfgKeyHeap, nextCfgSec++, {-8, 0, -88}, {&qFarBlocker, 1u}, sf));
                        cfgSecs.push_back(sf);
                    }
                    // Distant resident mountain plateau at x in [320, 448], z in [-32, 32], y = 110
                    // (strictly beyond VSM's 256 m ZHalfExtent slab, inside Heightmap L1's +-512 m range,
                    // and 128 m wide so every exponential horizon-march step phase lands on the plateau).
                    for (int32_t gz = -32; gz < 32; gz += 16) {
                        for (int32_t gx = 320; gx < 448; gx += 16) {
                            const QuadSpec qMtn{
                                .Pos = {{{float(gx), 110.0f, float(gz + 16)}, {float(gx + 16), 110.0f, float(gz + 16)}, {float(gx + 16), 110.0f, float(gz)}, {float(gx), 110.0f, float(gz)}}},
                                .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                                .R = 180u,
                                .G = 180u,
                                .B = 180u,
                                .Alpha = 255u};
                            luciora_terrain_section_desc sm{};
                            CHECK(makeS11Section(cfgKeyHeap, nextCfgSec++, {gx, 110, gz}, {&qMtn, 1u}, sm));
                            cfgSecs.push_back(sm);
                        }
                    }
                    CHECK(cfgKeyHeap.size() <= h->HeapBuf.Size);

                    TitanWorldPipeline keyPipe;
                    CHECK(h->UploadHeap(keyPipe, cfgKeyHeap));

                    // (a) pcss=true vs pcss=false across symmetric penumbra pixels (31, 22) and (32, 22) at z = -5.05 m.
                    CHECK(keyPipe.Configure(
                        R"({"debugView":"direct_shadow","shadows":true,"vsmCascades":4,"pcss":true,"contactShadows":false,"horizonShadows":false,"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    FrameReadout roPcssOn{}, roPcssOff{};
                    CHECK(runTitanFrame(keyPipe, 1121u, sun45, cfgSecs, cfgVis, false, 0u, nullptr, roPcssOn));
                    CHECK(keyPipe.Configure(
                        R"({"debugView":"direct_shadow","shadows":true,"vsmCascades":4,"pcss":false,"contactShadows":false,"horizonShadows":false,"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    CHECK(runTitanFrame(keyPipe, 1121u, sun45, {}, cfgVis, false, 1u, nullptr, roPcssOff));
                    const uint8_t pcssInOn = rgbAt(roPcssOn, 31u, 22u)[0];
                    const uint8_t pcssOutOn = rgbAt(roPcssOn, 32u, 22u)[0];
                    const uint8_t pcssInOff = rgbAt(roPcssOff, 31u, 22u)[0];
                    const uint8_t pcssOutOff = rgbAt(roPcssOff, 32u, 22u)[0];

                    // (b) vsmCascades=4 vs vsmCascades=2 at far cascade-2 receiver (32, 31) -> wz = -96.0 m.
                    const uint8_t casc4FarShadow = rgbAt(roPcssOff, 32u, 31u)[0];
                    const uint8_t casc4NearShadow = rgbAt(roPcssOff, 26u, 22u)[0];
                    CHECK(keyPipe.Configure(
                        R"({"debugView":"direct_shadow","shadows":true,"vsmCascades":2,"pcss":false,"contactShadows":false,"horizonShadows":false,"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    FrameReadout roCasc2Sh{}, roCasc2Vp{};
                    CHECK(runTitanFrame(keyPipe, 1121u, sun45, {}, cfgVis, false, 1u, nullptr, roCasc2Sh));
                    const uint8_t casc2FarShadow = rgbAt(roCasc2Sh, 32u, 31u)[0];
                    const uint8_t casc2NearShadow = rgbAt(roCasc2Sh, 26u, 22u)[0];
                    CHECK(keyPipe.Configure(
                        R"({"debugView":"vsm_pages","shadows":true,"vsmCascades":2,"pcss":false,"contactShadows":false,"horizonShadows":false,"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    CHECK(runTitanFrame(keyPipe, 1121u, sun45, {}, cfgVis, false, 1u, nullptr, roCasc2Vp));
                    const auto casc2FarVp = rgbAt(roCasc2Vp, 32u, 31u);

                    // (c) horizonShadows=true vs horizonShadows=false under 10 deg sun from +X occluded by [320, 448] m mountain.
                    const float sunLowEast[3]{0.98480775f, 0.17364818f, 0.0f};
                    CHECK(keyPipe.Configure(
                        R"({"debugView":"direct_shadow","shadows":true,"vsmCascades":2,"pcss":false,"contactShadows":false,"horizonShadows":true,"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    FrameReadout roHorizOn{}, roHorizOff{};
                    CHECK(runTitanFrame(keyPipe, 1121u, sunLowEast, {}, cfgVis, false, 1u, nullptr, roHorizOn));
                    CHECK(keyPipe.Configure(
                        R"({"debugView":"direct_shadow","shadows":true,"vsmCascades":2,"pcss":false,"contactShadows":false,"horizonShadows":false,"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    CHECK(runTitanFrame(keyPipe, 1121u, sunLowEast, {}, cfgVis, false, 1u, nullptr, roHorizOff));
                    const uint8_t horizOnVis = rgbAt(roHorizOn, 32u, 27u)[0];
                    const uint8_t horizOffVis = rgbAt(roHorizOff, 32u, 27u)[0];

                    std::printf("world_depth_test: %s Suite11.2 keys pcss(on=%u/%u,off=%u/%u) casc(far4=%u,far2=%u,near4=%u,near2=%u,vp2=%u,%u,%u) horiz(on=%u,off=%u)\n",
                                backendName, pcssInOn, pcssOutOn, pcssInOff, pcssOutOff,
                                casc4FarShadow, casc2FarShadow, casc4NearShadow, casc2NearShadow,
                                casc2FarVp[0], casc2FarVp[1], casc2FarVp[2],
                                horizOnVis, horizOffVis);
                    CHECK(pcssInOn > 45u && pcssInOn < 210u);
                    CHECK(pcssOutOn > 60u && pcssOutOn < 235u);
                    CHECK(pcssInOff < 20u && pcssOutOff > 240u);
                    CHECK(casc4FarShadow < 40u && casc4NearShadow < 40u);
                    CHECK(casc2FarShadow == 255u && casc2NearShadow < 40u);
                    CHECK(std::abs(int(casc2FarVp[0]) - 71) <= 2 &&
                          std::abs(int(casc2FarVp[1]) - 31) <= 2 &&
                          std::abs(int(casc2FarVp[2]) - 71) <= 2);
                    CHECK(horizOnVis < 40u && horizOffVis == 255u);
                    keyPipe.OnDeactivate();
                }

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
                        view.camera_block[1] = 1;
                        view.camera_fraction[1] = 0.5f;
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

                    // End-to-end TitanWorldPipeline::SetupGraph() non-L3 regression (resident360 == false):
                    // 1) Without dynamic rigids, VSM skips persistent atlas allocation and enters standalone contact shadows.
                    // 2) With a valid dynamic rigid caster, non-L3 activates VSM and renders dynamic rigid shadow.
                    // 3) Removing the rigid returns non-L3 to standalone contact shadows and invalidates VSM cache.
                    TitanWorldPipeline nonL3Pipe;
                    CHECK(h->UploadHeap(nonL3Pipe, contactHeap));
                    const float sunContact[3]{0.81373347f, 0.58123819f, 0.0f};
                    const luciora_terrain_section_desc nonL3Secs[]{sFloor, sLipSide, sLipTop};
                    const uint32_t nonL3Vis[]{1u, 2u, 3u};

                    CHECK(nonL3Pipe.Configure(
                        R"({"debugView":"direct_shadow","shadows":true,"contactShadows":true,"horizonShadows":true,"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    FrameReadout roNonL3Contact{}, roNonL3Vp{};
                    CHECK(runTitanFrame(nonL3Pipe, 1127u, sunContact, nonL3Secs, nonL3Vis, false, 0u, nullptr, roNonL3Contact, false));
                    CHECK(!nonL3Pipe.Vsm().HasStaticAtlas());
                    CHECK(nonL3Pipe.Vsm().CommittedFrameCount() == 0u);
                    const uint8_t nonL3Sh = rgbAt(roNonL3Contact, cShX, cShY)[0];
                    const uint8_t nonL3Lit = rgbAt(roNonL3Contact, cLitX, cLitY)[0];
                    CHECK(nonL3Pipe.Configure(
                        R"({"debugView":"vsm_pages","shadows":true,"contactShadows":true,"horizonShadows":true,"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    CHECK(runTitanFrame(nonL3Pipe, 1127u, sunContact, {}, nonL3Vis, false, 1u, nullptr, roNonL3Vp, false));
                    CHECK(!nonL3Pipe.Vsm().HasStaticAtlas());
                    const auto nonL3VpRgb = rgbAt(roNonL3Vp, cLitX, cLitY);

                    struct NonL3RigidVert {
                        float Pos[3];
                        float Uv[2];
                        int8_t Norm[4];
                    };
                    const std::array<NonL3RigidVert, 4> nonL3RigidVerts{{
                        {{-1.2f, 0.0f, 1.2f}, {0.0f, 1.0f}, {0, 127, 0, 0}},
                        {{-1.2f, 0.0f, -1.2f}, {0.0f, 0.0f}, {0, 127, 0, 0}},
                        {{1.2f, 0.0f, -1.2f}, {1.0f, 0.0f}, {0, 127, 0, 0}},
                        {{1.2f, 0.0f, 1.2f}, {1.0f, 1.0f}, {0, 127, 0, 0}},
                    }};
                    constexpr int32_t kNonL3RigidMeshId = StaticGeometryRegistry::kFirstUserId + 1;
                    uint32_t nonL3RigidPage = 0u;
                    CHECK(h->Pipeline->StaticGeometryMut().Upsert(
                        kNonL3RigidMeshId, std::as_bytes(std::span(nonL3RigidVerts)), 4u, 6u, nonL3RigidPage));
                    luciora_gpu_buffer nonL3IdxBuf{};
                    nonL3IdxBuf.Owner = h->FakeOwner;
                    nonL3IdxBuf.Live = true;
                    nonL3IdxBuf.Usage = LUCIORA_GPU_BUFFER_INDEX | LUCIORA_GPU_BUFFER_COPY_DST;
                    nonL3IdxBuf.Size = 24u;
                    nonL3IdxBuf.Gpu = radray::GpuBuffer::Create(
                                          device,
                                          {.Size = 24u,
                                           .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::CopyDestination})
                                          .Release();
                    CHECK(nonL3IdxBuf.Gpu);
                    {
                        const uint32_t quadIdx[6]{0u, 1u, 2u, 2u, 3u, 0u};
                        std::vector<radray::byte> idxCmds, idxUpload;
                        AppendBytes(idxUpload, quadIdx, sizeof(quadIdx));
                        struct WireWriteBufferCmd {
                            uint32_t Op, Size;
                            luciora_gpu_buffer* Id;
                            uint64_t Offset, ByteSize, UploadOffset;
                        } wcmd{8u, sizeof(WireWriteBufferCmd), &nonL3IdxBuf, 0u, sizeof(quadIdx), 0u};
                        AppendPod(idxCmds, wcmd);
                        CHECK(h->ExecuteBatch(nonL3Pipe, idxCmds, idxUpload, false, false, UINT32_MAX, nullptr));
                    }
                    RasterProgram nonL3DummyProg{};
                    luciora_gpu_pipeline nonL3RigidPipe{};
                    nonL3RigidPipe.Owner = h->FakeOwner;
                    nonL3RigidPipe.Live = true;
                    nonL3RigidPipe.Impl = radray::make_unique<ImmediatePipeline>();
                    nonL3RigidPipe.Impl->Program = &nonL3DummyProg;
                    nonL3RigidPipe.Impl->State.Colors = {
                        radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::RGBA16_FLOAT),
                        radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::R8_UNORM)};
                    nonL3RigidPipe.Impl->State.Primitive.Topology = radray::gpu::PrimitiveTopology::TriangleList;
                    nonL3RigidPipe.Impl->State.Primitive.Poly = radray::gpu::PolygonMode::Fill;
                    nonL3RigidPipe.Impl->State.Primitive.Cull = radray::gpu::CullMode::None;
                    nonL3RigidPipe.Impl->State.Primitive.FaceClockwise = radray::gpu::FrontFace::CCW;
                    nonL3RigidPipe.Impl->State.Depth = radray::gpu::DepthStencilState{
                        .Format = radray::gpu::TextureFormat::D32_FLOAT,
                        .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                    nonL3RigidPipe.Impl->State.Depth->DepthTestEnable = true;
                    nonL3RigidPipe.Impl->State.Depth->DepthWriteEnable = true;

                    // Rigid at world (-2.0, 2.0, -3.0) casts dynamic VSM shadow along sun45 onto (-2.0, 0.0, -5.0).
                    luciora_rigid_instance_desc nonL3RigidInst{};
                    nonL3RigidInst.mesh_id = static_cast<uint32_t>(kNonL3RigidMeshId);
                    nonL3RigidInst.color_argb = 0xFFFFFFFFu;
                    nonL3RigidInst.world_rel_matrix[0] = 1.0f;
                    nonL3RigidInst.world_rel_matrix[5] = 1.0f;
                    nonL3RigidInst.world_rel_matrix[10] = 1.0f;
                    nonL3RigidInst.world_rel_matrix[12] = -2.0f;
                    nonL3RigidInst.world_rel_matrix[13] = 0.5f;
                    nonL3RigidInst.world_rel_matrix[14] = -3.0f;
                    nonL3RigidInst.world_rel_matrix[15] = 1.0f;
                    std::copy_n(nonL3RigidInst.world_rel_matrix, 16u, nonL3RigidInst.prev_world_rel_matrix);
                    nonL3RigidInst.aabb_min[0] = -3.2f;
                    nonL3RigidInst.aabb_min[1] = 0.4f;
                    nonL3RigidInst.aabb_min[2] = -4.2f;
                    nonL3RigidInst.aabb_max[0] = -0.8f;
                    nonL3RigidInst.aabb_max[1] = 0.6f;
                    nonL3RigidInst.aabb_max[2] = -1.8f;
                    nonL3RigidInst.uv_rect[1] = 1.0f;
                    nonL3RigidInst.uv_rect[3] = 1.0f;
                    const RigidDrawSpec nonL3RigidSpec{&nonL3RigidPipe, &nonL3IdxBuf, kNonL3RigidMeshId, nonL3RigidInst};

                    CHECK(nonL3Pipe.Configure(
                        R"({"debugView":"direct_shadow","shadows":true,"contactShadows":true,"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    FrameReadout roNonL3Dyn{}, roNonL3AfterDyn{};
                    CHECK(runTitanFrame(nonL3Pipe, 1127u, sun45, {}, nonL3Vis, false, 1u, &nonL3RigidSpec, roNonL3Dyn, false));
                    CHECK(nonL3Pipe.Vsm().HasStaticAtlas());
                    CHECK(nonL3Pipe.Vsm().CommittedFrameCount() == 1u);
                    const auto [dynLitX, dynLitY] = pixelAtWorld(-4.5f, 0.0f, -5.0f);
                    const uint8_t nonL3DynSh = rgbAt(roNonL3Dyn, cLitX, cLitY)[0];
                    const uint8_t nonL3DynLit = rgbAt(roNonL3Dyn, dynLitX, dynLitY)[0];

                    CHECK(nonL3Pipe.Configure(
                        R"({"debugView":"vsm_pages","shadows":true,"contactShadows":true,"ao":"off","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    CHECK(runTitanFrame(nonL3Pipe, 1127u, sun45, {}, nonL3Vis, false, 1u, nullptr, roNonL3AfterDyn, false));
                    CHECK(nonL3Pipe.Vsm().CommittedFrameCount() == 1u);
                    const auto nonL3AfterVp = rgbAt(roNonL3AfterDyn, cLitX, cLitY);

                    std::printf("world_depth_test: %s Suite11.2 nonL3 contact=(%u vs %u) dyn=(%u vs %u) vp=(%u,%u,%u -> %u,%u,%u)\n",
                                backendName, nonL3Sh, nonL3Lit, nonL3DynSh, nonL3DynLit,
                                nonL3VpRgb[0], nonL3VpRgb[1], nonL3VpRgb[2],
                                nonL3AfterVp[0], nonL3AfterVp[1], nonL3AfterVp[2]);
                    CHECK(nonL3Sh < 128u && nonL3Lit == 255u);
                    CHECK(std::abs(int(nonL3VpRgb[0]) - 71) <= 2 &&
                          std::abs(int(nonL3VpRgb[1]) - 31) <= 2 &&
                          std::abs(int(nonL3VpRgb[2]) - 71) <= 2);
                    CHECK(nonL3DynSh < 40u && nonL3DynLit == 255u);
                    CHECK(std::abs(int(nonL3AfterVp[0]) - 71) <= 2 &&
                          std::abs(int(nonL3AfterVp[1]) - 31) <= 2 &&
                          std::abs(int(nonL3AfterVp[2]) - 71) <= 2);
                    nonL3Pipe.OnDeactivate();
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

                    // With ABI-valid camera_block=(0, 1, 0), camera_fraction=(0, 0.5, 0), ground probe at (-1.0, 0.0, -5.25)
                    // sits at (tileU=0.500, tileV=0.503) inside cascade 0 page (wx=0, wy=1).
                    // Rigid placed at world (-1.0, 2.0, -3.25) projects along sun45 onto the exact same VSM page
                    // without occluding the ground pixel from camera eye (0, 1.5, 0).
                    luciora_rigid_instance_desc rigidInst{};
                    rigidInst.mesh_id = static_cast<uint32_t>(kRigidMeshId);
                    rigidInst.color_argb = 0xFFFFFFFFu;
                    rigidInst.world_rel_matrix[0] = 1.0f;
                    rigidInst.world_rel_matrix[5] = 1.0f;
                    rigidInst.world_rel_matrix[10] = 1.0f;
                    rigidInst.world_rel_matrix[12] = -1.0f;
                    rigidInst.world_rel_matrix[13] = 0.5f;  // world y=2.0 minus cam y=1.5
                    rigidInst.world_rel_matrix[14] = -3.25f;
                    rigidInst.world_rel_matrix[15] = 1.0f;
                    std::copy_n(rigidInst.world_rel_matrix, 16u, rigidInst.prev_world_rel_matrix);
                    rigidInst.aabb_min[0] = -2.0f;
                    rigidInst.aabb_min[1] = 0.4f;
                    rigidInst.aabb_min[2] = -4.25f;
                    rigidInst.aabb_max[0] = 0.0f;
                    rigidInst.aabb_max[1] = 0.6f;
                    rigidInst.aabb_max[2] = -2.25f;
                    rigidInst.uv_rect[0] = 0.0f;
                    rigidInst.uv_rect[1] = 1.0f;
                    rigidInst.uv_rect[2] = 0.0f;
                    rigidInst.uv_rect[3] = 1.0f;
                    const RigidDrawSpec rigidSpec{&rigidPipe, &dummyIdxBuf, kRigidMeshId, rigidInst};

                    TitanWorldPipeline vsmPipe;
                    CHECK(vsmPipe.Configure(
                        R"({"debugView":"vsm_pages","shadows":true,"vsmCascades":4,"ao":"cortao","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                    CHECK(h->UploadHeap(vsmPipe, sceneHeap));

                    const auto [vpX, vpY] = pixelAtWorld(-1.0f, 0.0f, -5.25f);
                    const auto [farX, farY] = pixelAtWorld(2.5f, 0.0f, -5.25f);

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
                        CHECK(std::abs(int(skyRgb[0]) - 15) <= 2 &&
                              std::abs(int(skyRgb[1]) - 20) <= 2 &&
                              std::abs(int(skyRgb[2]) - 28) <= 2);
                        if (i == 0u || i == 3u) {
                            // direct_shadow and cortao fall back to white (1.0) on geometry.
                            CHECK(gRgb[0] == 255u && gRgb[1] == 255u && gRgb[2] == 255u);
                        } else if (i == 1u) {
                            // vsm_pages falls back to exact unallocated dark magenta (0.28, 0.12, 0.28) ~= (71, 31, 71),
                            // distinct from both pure black (0, 0, 0) and skyBg (15, 20, 28).
                            CHECK(std::abs(int(gRgb[0]) - 71) <= 2 &&
                                  std::abs(int(gRgb[1]) - 31) <= 2 &&
                                  std::abs(int(gRgb[2]) - 71) <= 2);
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

                // 11.3e: Translucent depth-write isolation across all 5 Tier 2 AOVs (+ wireframe snapshot path).
                // Managed LUCIORA_TRANSLUCENT glass at z=-2.2 writes mainDepth over both sky (py=46) and shadowed
                // distant opaque ground z in [-16, -8] (probed at (0, 0, -10.5)); all 5 diagnostic AOVs must read
                // post-opaque depth so translucent-over-sky stays skyBg and translucent-over-ground matches opaque data.
                {
                    std::vector<uint8_t> transHeap;
                    luciora_terrain_section_desc tGroundW{}, tGroundE{}, tTower{}, tGlass{};
                    const QuadSpec qFarGroundW{
                        .Pos = {{{-16.0f, 0.0f, -8.0f}, {0.0f, 0.0f, -8.0f}, {0.0f, 0.0f, -16.0f}, {-16.0f, 0.0f, -16.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    const QuadSpec qFarGroundE{
                        .Pos = {{{0.0f, 0.0f, -8.0f}, {16.0f, 0.0f, -8.0f}, {16.0f, 0.0f, -16.0f}, {0.0f, 0.0f, -16.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    const QuadSpec qFarTower{
                        .Pos = {{{-2.0f, 0.0f, -4.0f}, {-2.0f, 10.0f, -4.0f}, {2.0f, 10.0f, -4.0f}, {2.0f, 0.0f, -4.0f}}},
                        .Uv = {{{0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}},
                        .R = 180u,
                        .G = 180u,
                        .B = 180u,
                        .Alpha = 255u};
                    // Front-facing CW translucent pane at z=-2.2 spanning x in [-4, 4], y in [0.2, 3.2]:
                    // covers glass-over-sky (32, 46) and glass-over-ground (0, 0, -10.5), while leaving bare sky (32, 58) clear.
                    // In VSM light space, the glass hit along the ground ray lands at wy_page=0 (unallocated because opaque ground
                    // starts at z=-8 -> wy_page>=2), whereas opaque ground at (0, 0, -10.5) lands in resident wy_page=3.
                    const QuadSpec qGlassPane{
                        .Pos = {{{-4.0f, 3.2f, -2.2f}, {-4.0f, 0.2f, -2.2f}, {4.0f, 0.2f, -2.2f}, {4.0f, 3.2f, -2.2f}}},
                        .Uv = {{{0.0f, 0.0f}, {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}}},
                        .R = 40u,
                        .G = 230u,
                        .B = 255u,
                        .Alpha = 180u};
                    CHECK(makeS11Section(transHeap, 1u, {-16, 0, -16}, {&qFarGroundW, 1u}, tGroundW, LUCIORA_SOLID));
                    CHECK(makeS11Section(transHeap, 2u, {0, 0, -16}, {&qFarGroundE, 1u}, tGroundE, LUCIORA_SOLID));
                    CHECK(makeS11Section(transHeap, 3u, {-2, 0, -4}, {&qFarTower, 1u}, tTower, LUCIORA_SOLID));
                    CHECK(makeS11Section(transHeap, 4u, {-4, 0, -3}, {&qGlassPane, 1u}, tGlass, LUCIORA_TRANSLUCENT));
                    tGlass.layers[0].index_resource_id = 2u;
                    tGlass.layers[0].index_byte_offset = 0u;
                    tGlass.layers[0].index_byte_size = 24u;

                    luciora_gpu_buffer transIdxBuf{};
                    transIdxBuf.Owner = h->FakeOwner;
                    transIdxBuf.Live = true;
                    transIdxBuf.Usage = LUCIORA_GPU_BUFFER_INDEX | LUCIORA_GPU_BUFFER_COPY_DST;
                    transIdxBuf.Size = 24u;
                    transIdxBuf.Gpu = radray::GpuBuffer::Create(
                                          device,
                                          {.Size = 24u,
                                           .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::CopyDestination})
                                          .Release();
                    CHECK(transIdxBuf.Gpu);

                    TitanWorldPipeline transPipe;
                    CHECK(h->UploadHeap(transPipe, transHeap));
                    {
                        const uint32_t quadIdx[6]{0u, 1u, 2u, 2u, 3u, 0u};
                        std::vector<radray::byte> idxCmds, idxUpload;
                        AppendBytes(idxUpload, quadIdx, sizeof(quadIdx));
                        struct WireWriteBufferCmd {
                            uint32_t Op, Size;
                            luciora_gpu_buffer* Id;
                            uint64_t Offset, ByteSize, UploadOffset;
                        } wcmd{8u, sizeof(WireWriteBufferCmd), &transIdxBuf, 0u, sizeof(quadIdx), 0u};
                        AppendPod(idxCmds, wcmd);
                        CHECK(h->ExecuteBatch(transPipe, idxCmds, idxUpload, false, false, UINT32_MAX, nullptr));
                    }

                    const luciora_terrain_section_desc transSecs[]{tGroundW, tGroundE, tTower, tGlass};
                    const uint32_t transVis[]{1u, 2u, 4u};
                    const auto [tgX, tgY] = pixelAtWorld(-1.0f, 0.0f, -10.5f);

                    // Confirm Titan.Translucent actually renders and writes depth over sky (32, 46) in normal view.
                    CHECK(transPipe.Configure(
                        R"({"debugView":"none","shadows":true,"ao":"cortao","autoExposure":false,"exposureEv":0.0,"bloomStrength":0.0})"));
                    FrameReadout roTransMain{};
                    CHECK(runTitanFrame(transPipe, 1155u, sun45, transSecs, transVis, false, 0u, nullptr, roTransMain, true, &transIdxBuf, true));
                    const auto glassMainRgb = rgbAt(roTransMain, 32u, 46u);
                    const auto bareSkyMainRgb = rgbAt(roTransMain, 32u, 58u);
                    CHECK(int(glassMainRgb[1]) > int(bareSkyMainRgb[1]) + 25);

                    constexpr std::array<const char*, 5> kTier2Views{{"direct_shadow", "vsm_pages", "height_clipmap", "cortao", "bent_normal"}};
                    for (size_t i = 0u; i < kTier2Views.size(); ++i) {
                        const std::string cfg = std::string(R"({"shadows":true,"ao":"cortao","debugView":")") +
                                                kTier2Views[i] +
                                                R"(","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})";
                        CHECK(transPipe.Configure(cfg));
                        FrameReadout ro{};
                        CHECK(runTitanFrame(transPipe, 1155u, sun45, {}, transVis, false, 1u, nullptr, ro, true, &transIdxBuf, true));
                        const auto overSkyRgb = rgbAt(ro, 32u, 46u);
                        const auto overGroundRgb = rgbAt(ro, tgX, tgY);
                        CHECK(std::abs(int(overSkyRgb[0]) - 15) <= 2 &&
                              std::abs(int(overSkyRgb[1]) - 20) <= 2 &&
                              std::abs(int(overSkyRgb[2]) - 28) <= 2);
                        if (i == 0u) {
                            CHECK(overGroundRgb[0] < 40u && overGroundRgb[0] == overGroundRgb[1] && overGroundRgb[1] == overGroundRgb[2]);
                        } else if (i == 1u) {
                            CHECK(overGroundRgb[1] > overGroundRgb[0] + 80u && overGroundRgb[1] > overGroundRgb[2] + 80u);
                        } else if (i == 2u) {
                            CHECK(overGroundRgb[0] + overGroundRgb[1] + overGroundRgb[2] > 100u);
                        } else if (i == 3u) {
                            CHECK(overGroundRgb[0] > 200u && overGroundRgb[0] == overGroundRgb[1] && overGroundRgb[1] == overGroundRgb[2]);
                        } else {
                            CHECK(float(overGroundRgb[1]) / 255.0f > 0.75f);
                        }
                    }

                    const bool supportsWireframe =
                        device.GetBackend() == radray::gpu::GpuBackend::D3D12 ||
                        h->Pipeline->Luisa().SupportsWireframe();
                    if (supportsWireframe) {
                        CHECK(transPipe.Configure(
                            R"({"debugView":"none","shadows":true,"ao":"cortao","autoExposure":false,"exposureEv":0.0,"bloomStrength":0.0})"));
                        FrameReadout roWireNone{};
                        CHECK(runTitanFrame(transPipe, 1156u, sun45, transSecs, transVis, false, 0u, nullptr, roWireNone, true, &transIdxBuf, true, 1024u));
                        bool sawWireGlassEdge = false;
                        for (uint32_t py = 54u; py <= 57u; ++py) {
                            if (int(rgbAt(roWireNone, 32u, py)[1]) > int(rgbAt(roWireNone, 32u, 58u)[1]) + 20) {
                                sawWireGlassEdge = true;
                            }
                        }
                        CHECK(sawWireGlassEdge);

                        CHECK(transPipe.Configure(
                            R"({"debugView":"direct_shadow","shadows":true,"ao":"cortao","autoExposure":false,"exposureEv":1.0,"bloomStrength":0.0})"));
                        FrameReadout roWire{};
                        CHECK(runTitanFrame(transPipe, 1156u, sun45, {}, transVis, false, 1u, nullptr, roWire, true, &transIdxBuf, true, 1024u));
                        for (uint32_t py = 44u; py <= 57u; ++py) {
                            const auto wireSkyRgb = rgbAt(roWire, 32u, py);
                            CHECK(std::abs(int(wireSkyRgb[0]) - 15) <= 2 &&
                                  std::abs(int(wireSkyRgb[1]) - 20) <= 2 &&
                                  std::abs(int(wireSkyRgb[2]) - 28) <= 2);
                        }
                    }
                    transPipe.OnDeactivate();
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
