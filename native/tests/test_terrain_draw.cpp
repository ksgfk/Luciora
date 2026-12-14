#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <memory_resource>
#include <span>
#include <utility>

#include <gtest/gtest.h>
#include <radray/profiler.h>
#include <radray/runtime/readback_queue.h>
#include <radray/runtime/render_graph_pipeline.h>
#include <radray/types.h>
#include <luciora/graph/frame_readbacks.h>
#include <luciora/graph/buffer_pool.h>
#include <luciora/graph/frame_plan.h>
#include <luciora/graph/frame_upload.h>
#include <luciora/pipeline/urp_shadows.h>
#include <luciora/pipeline/urp_world_renderer.h>
#include <luciora/scene/terrain_draw.h>
#include <luciora/scene/terrain_feature.h>
#include <luciora/scene/terrain_residency.h>
#include <luciora/scene/world_features.h>
#include "test_fakes.h"

namespace luciora {
namespace {
TEST(UrpShadowBins, MatchesStablePageOrderForAllCascadeAndCubeFaces) {
    std::pmr::monotonic_buffer_resource scratch;
    radray::vector<UrpShadowBins::Key> keys;
    constexpr radray::array masks{0u, 0x80000000u, 0x000000ffu, 0xf0410210u, 0xffffffffu};
    for (const uint32_t mask : masks) {
        scratch.release();
        keys.clear();
        for (uint32_t i = 0; i < 2049; ++i) {
            const uint32_t hash = (i + 1) * 0x9e3779b9u;
            keys.push_back({(hash ^ (hash >> 11)) & mask, uint16_t((hash >> 10) % 43)});
        }
        keys.push_back({0, UINT16_MAX});
        const auto bins = UrpShadowBins::Partition(keys, scratch);
        for (size_t tile = 0; tile < bins.Tiles.size(); ++tile) {
            radray::vector<size_t> selected;
            for (size_t i = 0; i < keys.size(); ++i)
                if (keys[i].Mask & (1u << tile)) selected.push_back(i);
            std::stable_sort(selected.begin(), selected.end(), [&](size_t a, size_t b) { return keys[a].Page < keys[b].Page; });
            EXPECT_TRUE(std::ranges::equal(selected, bins.Tiles[tile].Indices)) << mask << " tile " << tile;
        }
    }
}

TEST(PreanalyzedTerrain, IntrinsicAndShadowCoverageRemainIndependentOfFaceRanges) {
    lc_terrain_mesh_layout input{};
    input.group_quad_counts[6] = 1;
    input.packed_bytes = 160;
    input.flags = LC_TERRAIN_LAYOUT_PACKED;
    TerrainMeshLayout layout;
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(input, 4, LC_MATERIAL_CUTOUT, layout));
    EXPECT_TRUE(layout.Filters && layout.Blockers && !layout.Intrinsic);
    input.flags |= LC_TERRAIN_LAYOUT_HAS_FILTERS | LC_TERRAIN_LAYOUT_INTRINSIC;
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(input, 4, LC_MATERIAL_CUTOUT, layout));
    EXPECT_TRUE(layout.Filters && !layout.Blockers && layout.Intrinsic);
    EXPECT_FALSE(BuildPreanalyzedTerrainMeshLayout(input, 4, LC_MATERIAL_OPAQUE, layout));
    input.flags = LC_TERRAIN_LAYOUT_PACKED | LC_TERRAIN_LAYOUT_HAS_BLOCKERS;
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(input, 4, LC_MATERIAL_CUTOUT, layout));
    EXPECT_TRUE(!layout.Filters && layout.Blockers && !layout.Intrinsic);
    input.flags |= LC_TERRAIN_LAYOUT_HAS_FILTERS;
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(input, 4, LC_MATERIAL_CUTOUT, layout));
    EXPECT_TRUE(layout.Filters && layout.Blockers);
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(input, 4, LC_MATERIAL_TRANSLUCENT, layout));
    EXPECT_TRUE(layout.Filters && layout.Blockers);
    input.flags = LC_TERRAIN_LAYOUT_PACKED | LC_TERRAIN_LAYOUT_HAS_BLOCKERS;
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(input, 4, LC_MATERIAL_TRANSLUCENT, layout));
    EXPECT_TRUE(!layout.Filters && layout.Blockers);
    input.flags = LC_TERRAIN_LAYOUT_PACKED;
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(input, 4, LC_MATERIAL_TRANSLUCENT, layout));
    EXPECT_TRUE(layout.Filters && !layout.Blockers);
    input.flags = LC_TERRAIN_LAYOUT_INTRINSIC;
    input.packed_bytes = 0;
    EXPECT_FALSE(BuildPreanalyzedTerrainMeshLayout(input, 4, LC_MATERIAL_CUTOUT, layout));
}

TEST(PreanalyzedTerrain, MixedCutoutFilterKeepsOriginalVertexIdsAndWinding) {
    // Source quads face +X, -X, general, +X, in that order.
    const radray::array<uint8_t, 2> faces{uint8_t((1u << 3) | (6u << 6)), 1};
    lc_terrain_mesh_layout input{};
    input.flags = LC_TERRAIN_LAYOUT_CUTOUT_FACES;
    input.group_quad_counts[6] = 4;
    input.original_quad_groups = faces.data();
    input.original_quad_groups_bytes = uint32_t(faces.size());
    luciora::TerrainMeshLayout layout;
    ASSERT_TRUE(luciora::BuildPreanalyzedTerrainMeshLayout(input, 16, LC_MATERIAL_CUTOUT, layout));
    const uint32_t mask = (1u << 1) | (1u << 6);
    ASSERT_EQ(luciora::CutoutIndexCount(layout, mask), 12u);
    radray::array<uint16_t, 12> indices{};
    ASSERT_TRUE(luciora::WriteCutoutIndices(std::as_writable_bytes(std::span{indices}), layout, mask));
    const radray::array<uint16_t, 12> expected{4, 5, 6, 6, 7, 4, 8, 9, 10, 10, 11, 8};
    EXPECT_EQ(indices, expected);
}

TEST(FrameReadbacks, ReleasesLargePageAfterEightIdleSubmissionsOrShrinksOnSmallTransfer) {
    radray::test::FakeDevice device;
    device.EnableHostBuffers = true;
    size_t destroyed = 0;
    device.OnBufferDestroyed = [&](const auto&) { ++destroyed; };
    lc_buffer target{};
    target.Size = 1u << 20;
    FrameReadbacks reads;
    radray::vector<HostBufferWrite> writes;
    auto transfer = [&](uint64_t size, uint64_t sequence) {
        uint64_t offset{};
        ASSERT_TRUE(reads.Reserve(&target, 0, size, 1, size, 1, offset));
        ASSERT_TRUE(reads.Prepare(device));
        reads.Submitted(sequence);
        ASSERT_TRUE(reads.Collect(sequence, writes));
        writes.clear();
    };
    transfer(target.Size, 1);
    for (int i = 0; i < 7; ++i) reads.TrimIdle();
    EXPECT_EQ(destroyed, 0u);
    reads.TrimIdle();
    EXPECT_EQ(destroyed, 1u);
    transfer(target.Size, 10);
    transfer(256, 11);
    EXPECT_EQ(destroyed, 2u);
}

TEST(FrameSlotMemory, SeparatesInitialOverflowAndScratchAtTheAllocator) {
    radray::test::FakeGpu gpu;
    radray::test::CallbackPipeline* pipeline{};
    auto scheduler = radray::test::CreateScheduler(gpu.Context, pipeline, 1);
    ASSERT_TRUE(scheduler);
    auto& slot = scheduler->BeginFrame();
    auto& linear = slot.GetMemoryResource();
    EXPECT_EQ(slot.GetMemoryUsage().InitialBytes, 128u * 1024);
    EXPECT_EQ(slot.GetMemoryUsage().LinearOverflow.Calls, 0u);
    auto* large = linear.allocate(256 * 1024);
    auto overflow = slot.GetMemoryUsage();
    EXPECT_EQ(overflow.LinearOverflow.Calls, 1u);
    EXPECT_GE(overflow.LinearOverflow.Bytes, 256u * 1024);
    EXPECT_EQ(overflow.ScratchGrowth.Calls, 0u);
    linear.deallocate(large, 256 * 1024);
    ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
    auto& next = scheduler->BeginFrame();
    auto& scratch = next.GetScratchMemoryResource();
    auto* temporary = scratch.allocate(96 * 1024);
    auto growth = next.GetMemoryUsage();
    EXPECT_EQ(growth.InitialBytes, 0u);
    EXPECT_EQ(growth.LinearOverflow.Calls, 0u);
    EXPECT_GT(growth.ScratchGrowth.Calls, 0u);
    EXPECT_GE(growth.ScratchGrowth.Bytes, 96u * 1024);
    scratch.deallocate(temporary, 96 * 1024);
}

class BufferProbe final : public radray::gpu::Buffer {
public:
    explicit BufferProbe(
        radray::gpu::BufferUses usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Index | radray::gpu::BufferUse::Indirect,
        uint64_t size = 65536) noexcept
        : _desc{.Size = size, .Memory = radray::gpu::MemoryType::DeviceLocal, .Usage = usage} {}
    bool IsValid() const noexcept override { return true; }
    void Destroy() noexcept override {}
    void SetDebugName(std::string_view) noexcept override {}
    radray::Nullable<void*> GetMappedData() noexcept override { return nullptr; }
    bool FlushMappedRange(radray::gpu::BufferRange) noexcept override { return true; }
    bool InvalidateMappedRange(radray::gpu::BufferRange) noexcept override { return true; }
    uint64_t GetBindingIdentity() const noexcept override { return reinterpret_cast<uintptr_t>(this); }
    radray::gpu::BufferDescriptor GetDesc() const noexcept override { return _desc; }
    radray::gpu::BufferMemoryProperties GetMemoryProperties() const noexcept override { return {}; }

private:
    radray::gpu::BufferDescriptor _desc{};
};

class PipelineLayoutProbe final : public radray::gpu::PipelineLayout {
public:
    bool IsValid() const noexcept override { return true; }
    void Destroy() noexcept override {}
    void SetDebugName(std::string_view) noexcept override {}
    radray::gpu::PipelineLayoutDescriptor GetDesc() const noexcept override { return {}; }
};

class PipelineProbe final : public radray::gpu::GraphicsPipelineState {
public:
    explicit PipelineProbe(radray::gpu::PipelineLayout* layout) noexcept : _layout(layout) {}
    bool IsValid() const noexcept override { return true; }
    void Destroy() noexcept override {}
    void SetDebugName(std::string_view) noexcept override {}
    radray::Nullable<radray::gpu::PipelineLayout*> GetLayout() const noexcept override { return _layout; }

private:
    radray::gpu::PipelineLayout* _layout{};
};

class ParametersProbe final : public radray::gpu::ShaderParameterSet {
public:
    bool IsValid() const noexcept override { return true; }
    void Destroy() noexcept override {}
    bool Set(uint32_t, uint32_t, radray::gpu::ShaderParameterValue) noexcept override { return true; }
    bool FlushWrites() noexcept override { return true; }
    void ResetBindingsForReuse() noexcept override {}
};

class EncoderProbe final : public radray::gpu::GraphicsCommandEncoder {
public:
    struct Indirect {
        radray::gpu::Buffer* Buffer{};
        uint64_t Offset{};
        uint32_t Count{};
    };

    bool IsValid() const noexcept override { return true; }
    void Destroy() noexcept override {}
    radray::gpu::CommandBuffer* GetCommandBuffer() const noexcept override { return nullptr; }
    void SetViewport(radray::Viewport) noexcept override {}
    void SetScissor(radray::Rect) noexcept override {}
    void SetStencilReference(uint8_t) noexcept override {}
    void BindGraphicsPipelineState(radray::gpu::GraphicsPipelineState* pso) noexcept override { Pipelines.push_back(pso); }
    void BindVertexBuffers(std::span<const radray::gpu::VertexBufferBinding> values) noexcept override {
        for (auto value : values) Vertices.push_back(value);
    }
    void BindIndexBuffer(radray::gpu::IndexBufferView value) noexcept override { Indices.push_back(value); }
    void BindShaderParameterSet(uint32_t group, radray::gpu::ShaderParameterSet* set, std::span<const radray::gpu::ShaderParameterDynamicOffset>) noexcept override {
        ParameterBinds.emplace_back(group, set);
    }
    bool SetPushConstants(uint32_t, uint32_t, std::span<const radray::byte>) noexcept override { return true; }
    void DrawIndexed(uint32_t count, uint32_t instances, uint32_t first, int32_t vertex, uint32_t instance) noexcept override {
        Direct.push_back({count, instances, first, vertex, instance});
    }
    void Draw(uint32_t, uint32_t, uint32_t, uint32_t) noexcept override {}
    void DrawIndirect(radray::gpu::Buffer*, uint64_t, uint32_t) noexcept override {}
    void DrawIndexedIndirect(radray::gpu::Buffer* buffer, uint64_t offset, uint32_t count) noexcept override {
        IndirectCalls.push_back({buffer, offset, count});
    }

    radray::vector<radray::gpu::GraphicsPipelineState*> Pipelines;
    radray::vector<radray::gpu::VertexBufferBinding> Vertices;
    radray::vector<radray::gpu::IndexBufferView> Indices;
    radray::vector<std::pair<uint32_t, radray::gpu::ShaderParameterSet*>> ParameterBinds;
    radray::vector<radray::gpu::DrawIndexedIndirectArguments> Direct;
    radray::vector<Indirect> IndirectCalls;
};

TEST(BufferPool, ReuseRequiresCompletedSubmissionAndLastSlotReference) {
    radray::test::FakeDevice device;
    device.EnableHostBuffers = true;
    BufferPool registry;
    const uint32_t usage = LC_BUFFER_MAP_WRITE | LC_BUFFER_COPY_SRC;
    auto allocation = BufferPool::Allocate(device, usage, 256);
    ASSERT_TRUE(allocation);
    auto* original = allocation.get();
    auto retained = allocation->Gpu;
    registry.Retire(std::move(allocation), 5);
    EXPECT_FALSE(registry.Take(usage, 256, 3));
    EXPECT_FALSE(registry.Take(usage, 256, 5));
    retained = nullptr;
    EXPECT_FALSE(registry.Take(usage, 256, 3));
    auto reused = registry.Take(usage, 256, 5);
    ASSERT_EQ(reused.get(), original);
    registry.Retire(std::move(reused), 5);
    registry.Advance(125);
    EXPECT_FALSE(registry.Take(usage, 256, 125));
}

TEST(BufferPool, IdleBudgetCapsExactSizeBuckets) {
    radray::test::FakeDevice device;
    device.EnableHostBuffers = true;
    BufferPool registry;
    constexpr uint32_t kUsage = LC_BUFFER_MAP_WRITE | LC_BUFFER_COPY_SRC;
    constexpr uint64_t kSize = 16u << 20;
    for (uint32_t id = 1; id <= 5; ++id) {
        auto allocation = BufferPool::Allocate(device, kUsage, kSize);
        ASSERT_TRUE(allocation);
        registry.Retire(std::move(allocation), 0);
    }
    for (unsigned i = 0; i < 4; ++i) EXPECT_TRUE(registry.Take(kUsage, kSize, 0));
    EXPECT_FALSE(registry.Take(kUsage, kSize, 0));
}

TEST(BufferPool, RotatedStagingAndShaderInputsChoosePhysicalMemory) {
    radray::test::FakeDevice device;
    device.EnableHostBuffers = true;
    device.Capabilities.Memory.HostVisibleDeviceLocalBytes = 1u << 20;
    const uint32_t flags = LC_BUFFER_FENCE_ROTATED | LC_BUFFER_MAP_WRITE;
    for (uint32_t binding : {LC_BUFFER_COPY_SRC, LC_BUFFER_UNIFORM, LC_BUFFER_VERTEX}) {
        auto buffer = BufferPool::Allocate(device, flags | binding, 1024);
        ASSERT_TRUE(buffer && IsHostVisibleBuffer(*buffer));
        EXPECT_EQ(
            buffer->Gpu->GetBuffer()->GetDesc().Memory,
            binding == LC_BUFFER_COPY_SRC ? radray::gpu::MemoryType::HostUpload : radray::gpu::MemoryType::DeviceUpload);
    }
    device.Budget.DeviceUpload = {4096, 3500};
    auto fallback = BufferPool::Allocate(device, flags | LC_BUFFER_UNIFORM, 1024);
    ASSERT_TRUE(fallback && IsHostVisibleBuffer(*fallback));
    EXPECT_EQ(fallback->Gpu->GetBuffer()->GetDesc().Memory, radray::gpu::MemoryType::HostUpload);
}

TEST(BufferPool, FlushesInitialAndDirtyRangesOnPooledMappedStorage) {
    radray::test::FakeDevice device;
    device.EnableHostBuffers = true;
    radray::vector<radray::gpu::BufferRange> flushes;
    device.OnFlush = [&](radray::gpu::BufferRange range) { flushes.push_back(range); };
    BufferPool registry;
    constexpr uint32_t kUsage = LC_BUFFER_MAP_WRITE | LC_BUFFER_COPY_SRC | LC_BUFFER_FENCE_ROTATED;
    constexpr uint64_t kSize = 512u << 10;
    ASSERT_TRUE(registry.Prewarm(device));
    ASSERT_TRUE(flushes.empty());
    auto pooled = registry.Take(kUsage, kSize, 0);
    ASSERT_TRUE(pooled);
    ASSERT_NE(pooled->Mapped, nullptr);
    ASSERT_TRUE(pooled->Gpu->FlushMappedRange({0, kSize}));
    ASSERT_EQ(flushes.size(), 1u);
    EXPECT_EQ(flushes[0].Offset, 0u);
    EXPECT_EQ(flushes[0].Size, kSize);
    const radray::array dirty{lc_mapped_range{pooled.get(), 37, 19}, lc_mapped_range{pooled.get(), 201, 54}};
    for (const auto& range : dirty) ASSERT_TRUE(range.buffer->Gpu->FlushMappedRange({range.offset, range.length}));
    ASSERT_EQ(flushes.size(), 3u);
    for (size_t i = 0; i < dirty.size(); ++i) {
        EXPECT_EQ(flushes[i + 1].Offset, dirty[i].offset);
        EXPECT_EQ(flushes[i + 1].Size, dirty[i].length);
    }
}

TEST(BufferPool, LostDeviceRejectsMappedRanges) {
    radray::test::FakeDevice device;
    device.EnableHostBuffers = true;
    const auto usage = LC_BUFFER_MAP_WRITE | LC_BUFFER_COPY_SRC | LC_BUFFER_FENCE_ROTATED;
    auto entry = BufferPool::Allocate(device, usage, 256);
    ASSERT_TRUE(entry);
    device.Lost = true;
    EXPECT_FALSE(entry->Gpu->FlushMappedRange({0, 256}));
    EXPECT_FALSE(entry->Gpu->FlushMappedRange({0, 16}));
}

TEST(BufferPool, GraphRecognizesPersistentUploadAfterHandleRelease) {
    radray::test::FakeGpu gpu;
    gpu.Device->EnableHostBuffers = true;
    auto scheduler = radray::FrameScheduler::Create(gpu.Context, radray::make_unique<radray::test::CallbackPipeline>(), 1).Unwrap();
    radray::RDGBuilder graph{scheduler->BeginFrame()};
    auto entry = BufferPool::Allocate(*gpu.Device, LC_BUFFER_FENCE_ROTATED | LC_BUFFER_MAP_WRITE | LC_BUFFER_VERTEX, 256);
    ASSERT_TRUE(entry);
    ASSERT_EQ(entry->Gpu->UseCount(), 1u);
    auto handle = ImportBuffer(*entry, graph);
    ASSERT_GT(entry->Gpu->UseCount(), 1u);
    entry.reset();
    const radray::array<radray::byte, 4> bytes{};
    graph.UploadBuffer(handle, 0, radray::RDGUploadSource::SnapshotBytes(bytes));
    graph.MarkOutput(handle);
    EXPECT_TRUE(graph.Compile());
}

TEST(TerrainViewCache, VersionsRequireMatchingEpochAndExtent) {
    TerrainViewCacheSlot cache{};
    cache.Epoch = 17;
    cache.VisibleVersion = 5;
    cache.OriginsVersion = 8;
    cache.InstancesVersion = 11;
    cache.Visible.resize(2);
    cache.Instances.resize(1);
    lc_terrain_view_desc view{};
    view.epoch = 17;
    view.visible_version = 5;
    view.origins_version = 8;
    view.instances_version = 11;
    view.visible_count = 2;
    view.instance_count = 1;
    EXPECT_TRUE(cache.MatchesVisible(view));
    EXPECT_TRUE(cache.MatchesOrigins(view));
    EXPECT_TRUE(cache.MatchesInstances(view));
    ++view.instance_count;
    EXPECT_FALSE(cache.MatchesOrigins(view));
    EXPECT_FALSE(cache.MatchesInstances(view));
    --view.instance_count;
    ++view.instances_version;
    EXPECT_TRUE(cache.MatchesOrigins(view));
    EXPECT_FALSE(cache.MatchesInstances(view));
    view.instances_version = 11;
    ++view.visible_version;
    EXPECT_FALSE(cache.MatchesVisible(view));
    EXPECT_TRUE(cache.MatchesOrigins(view));
    EXPECT_TRUE(cache.MatchesInstances(view));
    view.visible_version = 5;
    ++view.epoch;
    EXPECT_FALSE(cache.MatchesVisible(view));
    EXPECT_FALSE(cache.MatchesOrigins(view));
    EXPECT_FALSE(cache.MatchesInstances(view));
    --view.epoch;
    cache.VisibleVersion = view.visible_version = 0;
    cache.OriginsVersion = view.origins_version = 0;
    cache.InstancesVersion = view.instances_version = 0;
    EXPECT_FALSE(cache.MatchesVisible(view));
    EXPECT_FALSE(cache.MatchesOrigins(view));
    EXPECT_FALSE(cache.MatchesInstances(view));
}

class ShaderProbe final : public radray::gpu::Shader {
public:
    explicit ShaderProbe(radray::gpu::ShaderStages stages) noexcept : _stages(stages) {}
    bool IsValid() const noexcept override { return true; }
    void Destroy() noexcept override {}
    radray::gpu::ShaderStages GetStages() const noexcept override { return _stages; }

private:
    radray::gpu::ShaderStages _stages{};
};

class BindingGroupLayoutProbe final : public radray::gpu::BindingGroupLayout {
public:
    bool IsValid() const noexcept override { return true; }
    void Destroy() noexcept override {}
    void SetDebugName(std::string_view) noexcept override {}
    radray::gpu::BindingGroupLayoutDescriptor GetDesc() const noexcept override { return {}; }
};

class TerrainSamplerProbe final : public radray::gpu::Sampler {
public:
    bool IsValid() const noexcept override { return true; }
    void Destroy() noexcept override {}
    void SetDebugName(std::string_view) noexcept override {}
    uint64_t GetBindingIdentity() const noexcept override { return 0; }
};

class TerrainFakeDevice final : public radray::test::FakeDevice {
public:
    uint32_t GraphicsCreations{};
    TerrainSamplerProbe Linear;
    radray::Nullable<radray::gpu::Sampler*> GetOrCreateSampler(const radray::gpu::SamplerDescriptor&) noexcept override { return &Linear; }
    TerrainFakeDevice() {
        EnableHostBuffers = true;
        EnableTextures = true;
        Capabilities.Limits.MaxTexture2DDimension = 4096;
        Capabilities.Limits.MaxSamplerAnisotropy = 1;
        Capabilities.Limits.MaxTextureArrayLayers = 1;
        Capabilities.Limits.MaxColorAttachments = 8;
        Capabilities.Limits.MaxBufferSize = 512ull << 20;
    }
    radray::gpu::TextureSupport QueryTextureSupport(const radray::gpu::TextureSupportQuery& query) const noexcept override {
        auto support = radray::test::FakeDevice::QueryTextureSupport(query);
        support.Blending = true;
        return support;
    }
    radray::Nullable<radray::unique_ptr<radray::gpu::Shader>> CreateShader(const radray::gpu::ShaderDescriptor& desc) noexcept override {
        return radray::make_unique<ShaderProbe>(desc.Stages);
    }
    radray::Nullable<radray::unique_ptr<radray::gpu::BindingGroupLayout>> CreateBindingGroupLayout(const radray::gpu::BindingGroupLayoutDescriptor&) noexcept override {
        return radray::make_unique<BindingGroupLayoutProbe>();
    }
    radray::Nullable<radray::unique_ptr<radray::gpu::PipelineLayout>> CreatePipelineLayout(const radray::gpu::PipelineLayoutDescriptor&) noexcept override {
        return radray::make_unique<radray::test::FakePipelineLayout>();
    }
    radray::Nullable<radray::unique_ptr<radray::gpu::GraphicsPipelineState>> CreateGraphicsPipelineState(const radray::gpu::GraphicsPipelineStateDescriptor& desc) noexcept override {
        ++GraphicsCreations;
        return radray::make_unique<radray::test::FakePipeline>(desc.PipelineLayout);
    }
};

radray::shared_ptr<SrpPackSource> ReadDefaultShaderPack() {
    std::ifstream file(LUCIORA_SHADER_PACK_PATH, std::ios::binary | std::ios::ate);
    if (!file) return {};
    radray::vector<radray::byte> bytes(size_t(file.tellg()));
    file.seekg(0);
    auto source = radray::make_shared<SrpPackSource>();
    if (!file.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size())) ||
        !ReadSrpShaderPack(bytes, source->Pack)) return {};
    return source;
}

TEST(UrpWorldRenderer, DefersUrpTerrainStatesAndRetainsSceneColorBoundaries) {
    using Format = radray::gpu::TextureFormat;
    auto device = radray::make_shared<TerrainFakeDevice>();
    radray::DeviceContext context{device, &device->Queue};
    SrpShaderLibrary library(context);
    ASSERT_TRUE(library.LoadDefaults(ReadDefaultShaderPack()));
    const auto* terrain = library.Builtin("luciora:terrain");
    ASSERT_NE(terrain, nullptr);
    radray::unique_ptr<MeshPassResources> resources;
    ASSERT_TRUE(MeshPassResources::Create(*device, library, *terrain, resources));
    const auto checkForward = [&](const MeshPassResources& mesh, Format color) {
        const std::span colors{&color, 1};
        for (uint32_t stage = Solid; stage <= Translucent; ++stage) {
            EXPECT_NE(mesh.Pipeline(stage, false, false, colors, Format::D32_FLOAT), nullptr);
            if (stage <= Cutout) {
                EXPECT_NE(mesh.Pipeline(stage, false, true, colors, Format::D32_FLOAT), nullptr);
            }
        }
        EXPECT_NE(mesh.Pipeline(Solid, true, false, colors, Format::D32_FLOAT), nullptr);
        EXPECT_NE(mesh.Pipeline(Solid, true, true, colors, Format::D32_FLOAT), nullptr);
    };
    EXPECT_EQ(device->GraphicsCreations, 10u);
    checkForward(*resources, Format::RGBA8_UNORM);
    EXPECT_EQ(device->GraphicsCreations, 10u);
    auto renderer = UrpWorldRenderer::Create(context, library, {});
    ASSERT_TRUE(renderer);
    EXPECT_EQ(device->GraphicsCreations, 10u);
    checkForward(renderer->Mesh(), Format::RGBA16_FLOAT);
    EXPECT_EQ(device->GraphicsCreations, 17u);
    EXPECT_TRUE(renderer->Mesh().SupportsWireframe());
    checkForward(renderer->Mesh(), Format::RGBA16_FLOAT);
    EXPECT_EQ(device->GraphicsCreations, 17u);

    radray::unique_ptr<StaticGeometryRegistry> geometry;
    radray::unique_ptr<TerrainResidency> residency;
    ASSERT_TRUE(StaticGeometryRegistry::Create(*device, geometry));
    ASSERT_TRUE(TerrainResidency::Create(context, residency));
    auto scheduler = radray::FrameScheduler::Create(context, radray::make_unique<radray::test::CallbackPipeline>(), 1).Unwrap();
    auto& slot = scheduler->BeginFrame();
    auto& memory = slot.GetMemoryResource();
    std::pmr::vector<radray::gpu::DrawIndexedIndirectArguments> arguments(&memory);
    lc_texture color{}, depth{};
    color.Live = depth.Live = true;
    color.Flags = depth.Flags = LC_TEXTURE_ATTACHMENT;
    color.Desc = {.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 16, .Height = 8, .ArrayLayers = 1, .MipLevels = 1, .Format = Format::RGBA8_UNORM, .Usage = radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource};
    depth.Desc = color.Desc;
    depth.Desc.Format = Format::D32_FLOAT;
    depth.Desc.Usage = radray::gpu::TextureUse::DepthStencilWrite | radray::gpu::TextureUse::Resource;
    color.Texture = radray::GpuTexture::Create(*device, color.Desc).Release();
    depth.Texture = radray::GpuTexture::Create(*device, depth.Desc).Release();
    ASSERT_TRUE(color.Texture && depth.Texture);
    lc_world_frame_desc frame{};
    frame.color.texture = &color;
    frame.depth.texture = &depth;
    frame.area = {2, 2, 4, 4};
    for (bool clear : {true, false}) {
        frame.flags = clear ? (LC_WORLD_MAIN | LC_WORLD_CLEAR) : static_cast<uint32_t>(LC_WORLD_MAIN);
        auto* input = CompiledWorldInput::Compile(frame, nullptr, memory, {}, *geometry, *residency, 0, arguments, false, 1);
        ASSERT_NE(input, nullptr);
        radray::RDGBuilder graph{slot};
        FrameTextureImports imports{graph, slot, device->Capabilities.Limits};
        FrameTimestamps timestamps;
        WorldGraphResources shared{timestamps};
        ASSERT_TRUE(renderer->RecordWorld(graph, imports, *input, shared));
        EXPECT_EQ(shared.Output.Mirror, nullptr);
        EXPECT_FALSE(shared.Output.Scene.IsValid());
        auto compiled = graph.Compile();
        ASSERT_TRUE(compiled);
        auto passes = compiled->GetRecordedPassNames();
        ASSERT_FALSE(passes.empty());
        EXPECT_EQ(std::ranges::count(passes, "Urp.Tonemap"), 1);
        EXPECT_EQ(std::ranges::count(passes, "Urp.ResolveDepth"), 1);
        EXPECT_EQ(std::ranges::count(passes, "Urp.LoadColor"), 1);
        EXPECT_EQ(std::ranges::count(passes, "Urp.LoadDepth"), 1);
        EXPECT_EQ(std::ranges::count(passes, "Urp.Sky"), clear ? 1 : 0);
        EXPECT_EQ(std::ranges::count(passes, "Urp.GgxEnergy"), 0);
        for (const auto* name : {"Urp.ShadowAtlas", "Urp.PointShadows", "Urp.Transmission", "Urp.SkyProbe", "Urp.BuildClusters"}) {
            EXPECT_EQ(std::ranges::count(passes, name), 0) << name;
        }
    }
}

template <class Test>
void WithTerrainViews(Test test, uint32_t pageVertexCapacity = 4, bool urp = false) {
    auto fakeDevice = radray::make_shared<TerrainFakeDevice>();
    radray::DeviceContext context{fakeDevice, &fakeDevice->Queue};
    radray::unique_ptr<MeshPassResources> resources;
    SrpShaderLibrary library(context);
    ASSERT_TRUE(library.LoadDefaults(ReadDefaultShaderPack()));
    const auto* terrain = library.Builtin("luciora:terrain");
    ASSERT_NE(terrain, nullptr);
    ASSERT_TRUE(MeshPassResources::Create(context.GetDevice(), library, *terrain, resources, urp));
    if (urp) resources->EnableShadows(false);

    TerrainPoolConfig config{};
    config.SolidVertexPageCapacity = pageVertexCapacity;
    config.TranslucentVertexPageCapacity = 4;
    config.TranslucentIndexPageCapacity = 4096;
    radray::unique_ptr<TerrainResidency> residencyOwner;
    ASSERT_TRUE(TerrainResidency::Create(context, residencyOwner, config));
    auto& residency = *residencyOwner;
    auto scheduler = radray::FrameScheduler::Create(context, radray::make_unique<radray::test::CallbackPipeline>(), 2).Unwrap();

    radray::array<radray::byte, 112> quadVertices{};
    lc_terrain_mesh_layout meshLayout{};
    meshLayout.group_quad_counts[6] = 1;
    meshLayout.flags = LC_TERRAIN_LAYOUT_FINITE_BOUNDS;
    meshLayout.maximum[0] = meshLayout.maximum[1] = meshLayout.maximum[2] = 1.0f;
    lc_mesh_update meshUpdate{1, quadVertices.data(), 4, LC_MATERIAL_OPAQUE, &meshLayout};
    lc_visible_item visibleItem{1, UINT32_MAX, 0, 0, 1};
    lc_instance initialInstance{{0, 0, 0}, 0u};

    auto makeView = [&](uint64_t seq, uint64_t visVer, uint64_t origVer, uint64_t instVer, const lc_instance* instPtr, bool withMesh) {
        lc_terrain_view_desc view{};
        view.struct_size = sizeof(view);
        view.epoch = 1;
        view.output_sequence = seq;
        view.meshes = withMesh ? &meshUpdate : nullptr;
        view.mesh_count = withMesh ? 1u : 0u;
        view.visible = &visibleItem;
        view.visible_count = 1;
        view.instances = instPtr;
        view.instance_count = 1;
        for (int i = 0; i < 16; i += 5) view.projection[i] = view.view[i] = 1.0f;
        view.visible_version = visVer;
        view.origins_version = origVer;
        view.instances_version = instVer;
        return view;
    };

    auto runFrame = [&](const lc_terrain_view_desc& view, TerrainFrame& outFrame,
                        const std::function<void(std::span<GeometryUpload>)>& inspect = {}) {
        auto& slot = scheduler->BeginFrame();
        residency.BeginSlotViews({&view, 1}, slot);
        std::pmr::vector<GeometryUpload> geometry(&slot.GetMemoryResource());
        const bool ok = residency.PrepareFrame(view, *resources, {slot, geometry, residency.View(0), true}, outFrame);
        if (ok && inspect) inspect(geometry);
        EXPECT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
        return ok;
    };

    test(residency, makeView, runFrame, initialInstance);
}

TEST(TerrainResidency, UrpLayerBoundsAndCompanionPolicyAreIndependentOfShadowCasters) {
    WithTerrainViews([](TerrainResidency&, auto makeView, auto runFrame, lc_instance instance) {
        TerrainFrame frame{};
        lc_terrain_mesh_layout layout{};
        layout.group_quad_counts[6] = 1;
        layout.flags = LC_TERRAIN_LAYOUT_PACKED | LC_TERRAIN_LAYOUT_FINITE_BOUNDS | LC_TERRAIN_LAYOUT_INTRINSIC;
        layout.maximum[2] = 19;
        layout.packed_bytes = 160;
        radray::array<radray::byte, 160> vertices{};
        lc_mesh_update mesh{1, vertices.data(), 4, LC_MATERIAL_OPAQUE, &layout};
        for (uint64_t sequence = 1; sequence <= 4; ++sequence) {
            const bool update = sequence == 1 || sequence == 3;
            auto view = makeView(sequence, 1, 1, 1, &instance, update);
            if (update) view.meshes = &mesh;
            if (sequence == 3) layout.flags = LC_TERRAIN_LAYOUT_PACKED;
            ASSERT_TRUE(runFrame(view, frame));
            ASSERT_TRUE(frame.Draws);
            EXPECT_TRUE(frame.Casters.empty());
            EXPECT_EQ(frame.Draws->Layers[Solid].Intrinsic, sequence <= 2);
            EXPECT_EQ(frame.Draws->Layers[Solid].OcclusionExtent, sequence <= 2 ? 11.f : 0.f);
        }
    },
                     4, true);
}

TEST(TerrainResidency, EmptyWorldEpochReturnsVertexPagesAfterTheRetirementSlotCompletes) {
    WithTerrainViews([](TerrainResidency& residency, auto makeView, auto runFrame, lc_instance instance) {
        TerrainFrame frame{};
        ASSERT_TRUE(runFrame(makeView(1, 1, 1, 1, &instance, true), frame));
        lc_frame_metrics live{};
        residency.MeasureGeometry(live);
        ASSERT_GT(live.vertex_capacity, 0u);

        lc_terrain_view_desc empty{};
        empty.struct_size = sizeof(empty);
        empty.epoch = 2;
        for (uint64_t sequence = 2; sequence <= 5; ++sequence) {
            empty.output_sequence = sequence;
            ASSERT_TRUE(runFrame(empty, frame));
        }
        lc_frame_metrics retired{};
        residency.MeasureGeometry(retired);
        EXPECT_EQ(retired.vertex_capacity, 0u);
        EXPECT_LT(retired.geometry_allocated, live.geometry_allocated);
    });
}

TEST(TerrainResidency, QuietFramesMoveLiveRangeAndReturnOneWholeVertexPage) {
    WithTerrainViews([](TerrainResidency& residency, auto makeView, auto runFrame, lc_instance instance) {
        auto view = makeView(1, 1, 1, 1, &instance, true);
        auto large = *view.meshes->layout;
        large.group_quad_counts[6] = 7;
        radray::array<radray::byte, 28 * 28> data{};
        radray::array<lc_mesh_update, 3> meshes{lc_mesh_update{1, data.data(), 28, LC_MATERIAL_OPAQUE, &large}, *view.meshes, *view.meshes};
        meshes[1].id = 2;
        meshes[2].id = 3;
        view.meshes = meshes.data();
        view.mesh_count = uint32_t(meshes.size());
        TerrainFrame frame{};
        ASSERT_TRUE(runFrame(view, frame));
        lc_frame_metrics before{};
        residency.MeasureGeometry(before);
        const uint64_t removed = 1;
        view.meshes = nullptr;
        view.mesh_count = 0;
        view.removed_meshes = &removed;
        view.removed_mesh_count = 1;
        lc_visible_item visible{2, UINT32_MAX, 0, 0, 1};
        view.visible = &visible;
        ++view.visible_version;
        ++view.output_sequence;
        ASSERT_TRUE(runFrame(view, frame));
        view.removed_meshes = nullptr;
        view.removed_mesh_count = 0;
        uint32_t copies = 0;
        for (int quiet = 0; quiet < 124; ++quiet) {
            ++view.output_sequence;
            ASSERT_TRUE(runFrame(view, frame, [&](std::span<GeometryUpload> uploads) {
                for (const auto& upload : uploads) {
                    if (!upload.CopySource) continue;
                    EXPECT_NE(upload.Target.Get(), upload.CopySource.Get());
                    EXPECT_EQ(upload.CopyBytes, 4u * 28u);
                    ++copies;
                }
            }));
        }
        lc_frame_metrics after{};
        residency.MeasureGeometry(after);
        EXPECT_EQ(copies, 1u);
        EXPECT_EQ(before.vertex_capacity - after.vertex_capacity, 32u * 28u);
    },
                     32);
}

TEST(TerrainResidency, SmallerInstanceExtentInSameWorldReturnsOldBuffer) {
    WithTerrainViews([](TerrainResidency& residency, auto makeView, auto runFrame, lc_instance instance) {
        auto view = makeView(1, 1, 1, 1, &instance, true);
        const uint32_t slot = 0;
        view.flags |= LC_FRAME_INSTANCE_POOL;
        view.instance_capacity = 8192;
        view.instance_slots = &slot;
        TerrainFrame frame{};
        ASSERT_TRUE(runFrame(view, frame));
        const auto large = frame.PersistentInstances;
        ASSERT_TRUE(large);
        view.meshes = nullptr;
        view.mesh_count = 0;
        view.instance_capacity = 64;
        ++view.output_sequence;
        ++view.instances_version;
        ++view.origins_version;
        ASSERT_TRUE(runFrame(view, frame));
        ASSERT_TRUE(frame.PersistentInstances);
        EXPECT_LT(frame.PersistentInstances->GetDesc().Size, large->GetDesc().Size);
        EXPECT_EQ(residency.View(0).Instances.size(), 64u);
        EXPECT_EQ(residency.View(0).Instances[0].origin[0], instance.origin[0]);
    });
}

TEST(TerrainResidency, PromotionRetiresFilteredCutoutIndicesAfterSlotCompletion) {
    WithTerrainViews([](TerrainResidency& residency, auto makeView, auto runFrame, lc_instance instance) {
        auto view = makeView(1, 1, 1, 1, &instance, true);
        radray::array<uint8_t, 12> faces{};
        for (uint32_t q = 1; q < 32; q += 2) faces[q * 3 / 8] |= uint8_t(1u << (q * 3 % 8));
        auto layout = *view.meshes->layout;
        layout.flags |= LC_TERRAIN_LAYOUT_CUTOUT_FACES;
        layout.group_quad_counts[6] = 32;
        layout.original_quad_groups = faces.data();
        layout.original_quad_groups_bytes = uint32_t(faces.size());
        radray::array<radray::byte, 128 * 28> data{};
        lc_mesh_update mesh{1, data.data(), 128, LC_MATERIAL_CUTOUT, &layout};
        view.meshes = &mesh;
        view.camera_block[0] = 64;
        view.projection[10] = view.projection[15] = 0;
        view.projection[11] = -1;
        view.projection[14] = 1;
        TerrainFrame frame{};
        ASSERT_TRUE(runFrame(view, frame));
        ASSERT_EQ(residency.ResidentBytes(), residency.QuadIndices().GetByteSize() + data.size() + 16u * 6 * 2);
        constexpr uint32_t kWideCount = 65540;
        radray::vector<radray::byte> wideData(kWideCount * 28);
        lc_terrain_mesh_layout wideLayout{};
        wideLayout.group_quad_counts[6] = kWideCount / 4;
        mesh = {2, wideData.data(), kWideCount, LC_MATERIAL_OPAQUE, &wideLayout};
        ++view.output_sequence;
        ASSERT_TRUE(runFrame(view, frame));
        ASSERT_EQ(residency.QuadIndices().IndexStride, 4u);
        EXPECT_EQ(residency.ResidentBytes(), residency.QuadIndices().GetByteSize() + wideData.size() + data.size());
        view.meshes = nullptr;
        view.mesh_count = 0;
        for (int i = 0; i < 3; ++i) {
            ++view.output_sequence;
            ASSERT_TRUE(runFrame(view, frame));
        }
        lc_frame_metrics metrics{};
        residency.MeasureGeometry(metrics);
        EXPECT_EQ(metrics.geometry_allocated, residency.ResidentBytes());
        EXPECT_EQ(metrics.index_capacity, residency.QuadIndices().GetByteSize());
    });
}

TEST(TerrainResidency, SharedQuadIndicesPromoteWhenOneMeshExceeds65536Vertices) {
    WithTerrainViews([](TerrainResidency& residency, auto, auto, lc_instance) {
        std::pmr::vector<GeometryUpload> uploads;
        bool grew = false;
        ASSERT_TRUE(residency.EnsureQuadIndices(65536, uploads, nullptr, nullptr, &grew));
        ASSERT_TRUE(grew);
        ASSERT_EQ(residency.QuadIndices().IndexStride, 2u);
        const auto compactBuffer = residency.QuadIndices().Buffer;
        ASSERT_TRUE(residency.EnsureQuadIndices(65540, uploads, nullptr, nullptr, &grew));
        ASSERT_TRUE(grew);
        ASSERT_EQ(residency.QuadIndices().IndexStride, 4u);
        EXPECT_NE(compactBuffer, residency.QuadIndices().Buffer);
        EXPECT_TRUE(residency.EnsureQuadIndices(4, uploads, nullptr, nullptr, &grew));
        EXPECT_FALSE(grew);
    });
}

TEST(TerrainResidency, SortedIndexWidthsNeverShareAnIndirectBatch) {
    WithTerrainViews([](TerrainResidency& residency, auto makeView, auto runFrame, lc_instance initial) {
        auto view = makeView(1, 1, 1, 1, &initial, true);
        radray::array meshes{view.meshes[0], view.meshes[0]};
        for (auto& mesh : meshes) mesh.layer = LC_MATERIAL_TRANSLUCENT;
        meshes[1].id = 2;
        const radray::array<uint16_t, 6> small{0, 1, 2, 2, 3, 0};
        const radray::array<uint32_t, 6> large{0, 1, 2, 2, 3, 0};
        const radray::array indices{lc_index_update{1, small.data(), 6, 2}, lc_index_update{2, large.data(), 6, 4}};
        const radray::array visible{lc_visible_item{1, UINT32_MAX, 1, 0, 1}, lc_visible_item{2, UINT32_MAX, 2, 0, 1}};
        view.meshes = meshes.data();
        view.indices = indices.data();
        view.visible = visible.data();
        view.mesh_count = view.index_count = view.visible_count = 2;
        TerrainFrame frame{};
        for (uint32_t flags : {0u, uint32_t(LC_FRAME_IMPROVED_TRANSPARENCY)}) {
            view.flags = flags;
            ASSERT_TRUE(runFrame(view, frame));
            const auto& batches = frame.Draws->Layers[Translucent].Batches;
            ASSERT_EQ(batches.size(), 2u);
            EXPECT_NE(batches[0].IndexStride, batches[1].IndexStride);
            EXPECT_NE(batches[0].IndexBuffer, batches[1].IndexBuffer);
            EXPECT_EQ(residency.ResidentBytes(), 2u * 112u + 12u + 24u);
            view.mesh_count = view.index_count = 0;
        }
    });
}

TEST(TerrainLayout, OrderedCutoutKeepsRepeatedDirectionsAndOriginalQuadIds) {
    lc_terrain_mesh_layout source{};
    source.group_quad_counts[0] = source.group_quad_counts[1] = source.group_quad_counts[2] = 1;
    source.flags = LC_TERRAIN_LAYOUT_ORDERED_RANGES | (6u << 11);
    TerrainMeshLayout layout{};
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(source, 12, LC_MATERIAL_CUTOUT, layout));
    EXPECT_EQ(layout.GroupBits[0], 5u);
    EXPECT_EQ(layout.GroupBits[6], 2u);
    radray::array<uint32_t, 3> map{};
    ASSERT_TRUE(WriteOriginalQuadMap(map, layout));
    EXPECT_EQ(map, (radray::array<uint32_t, 3>{0, 1, 2}));
    radray::array<uint32_t, 12> indices{};
    ASSERT_TRUE(WriteWireframeIndices(std::as_writable_bytes(std::span(indices)), layout, 5));
    EXPECT_EQ(indices, (radray::array<uint32_t, 12>{0, 1, 2, 2, 3, 0, 8, 9, 10, 10, 11, 8}));
}

TEST(TerrainResidencyCache, NonReuseRescanWithMatchingVersionsHitsCacheAndPromotesBuffers) {
    WithTerrainViews([](TerrainResidency& residency, auto makeView, auto runFrame, lc_instance initialInstance) {
        TerrainFrame frame{};
        ASSERT_TRUE(runFrame(makeView(1, 10, 10, 10, &initialInstance, true), frame));
        EXPECT_FALSE(frame.PersistentInstances);
        EXPECT_FALSE(frame.PersistentIndirect[0]);

        // Frame 2: non-reuse rescan with identical versions hits MatchesVisible/MatchesOrigins/MatchesInstances and skips copying instances.
        lc_instance sentinelInstance{{999, 999, 999}, 123u};
        ASSERT_TRUE(runFrame(makeView(2, 10, 10, 10, &sentinelInstance, false), frame));
        ASSERT_EQ(residency.View(0).Instances.size(), 1u);
        EXPECT_EQ(residency.View(0).Instances[0].origin[0], 0);
        EXPECT_EQ(residency.View(0).Instances[0].fade_start_ms, 0u);
        EXPECT_EQ(residency.View(0).InstanceBuffer.StableFrames, 1u);
        EXPECT_EQ(residency.View(0).ArgumentBuffers[0].StableFrames, 1u);

        // Frame 3: second consecutive hit promotes both instance and indirect argument buffers.
        ASSERT_TRUE(runFrame(makeView(3, 10, 10, 10, &sentinelInstance, false), frame));
        EXPECT_TRUE(frame.PersistentInstances);
        EXPECT_TRUE(frame.UploadInstances);
        EXPECT_TRUE(frame.PersistentIndirect[0]);
        EXPECT_TRUE(frame.UploadIndirect[0]);

        // Frame 4: steady reuse avoids uploading both buffers.
        auto steady = makeView(4, 10, 10, 10, &sentinelInstance, false);
        steady.fade_now_ms = 0x80000177u;
        steady.fade_duration_ms = 750u;
        ASSERT_TRUE(runFrame(steady, frame));
        EXPECT_EQ(frame.Parameters.fade_now_ms, steady.fade_now_ms);
        EXPECT_EQ(frame.Parameters.fade_duration_ms, 750u);
        EXPECT_TRUE(frame.PersistentInstances);
        EXPECT_FALSE(frame.UploadInstances);
        EXPECT_TRUE(frame.PersistentIndirect[0]);
        EXPECT_FALSE(frame.UploadIndirect[0]);

        // Frame 5: fade start change bumps instances_version -> updates instances while keeping indirect arguments promoted.
        lc_instance fadedInstance{{0, 0, 0}, 0x80000234u};
        ASSERT_TRUE(runFrame(makeView(5, 10, 10, 20, &fadedInstance, false), frame));
        EXPECT_EQ(residency.View(0).Instances[0].fade_start_ms, 0x80000234u);
        EXPECT_FALSE(frame.PersistentInstances);
        EXPECT_TRUE(frame.PersistentIndirect[0]);
        EXPECT_FALSE(frame.UploadIndirect[0]);
    });
}

TEST(TerrainResidencyCache, SparseInstancesFollowFirstVisiblePageInEachLayer) {
    WithTerrainViews([](TerrainResidency& residency, auto makeView, auto runFrame, lc_instance initial) {
        auto view = makeView(1, 1, 1, 1, &initial, true);
        radray::array<lc_mesh_update, 4> meshes;
        radray::array<lc_visible_item, 4> visible;
        radray::array<lc_instance, 4> instances{};
        const radray::array<uint32_t, 4> slots{7, 3, 9, 6};
        for (uint32_t i = 0; i < 4; ++i) {
            meshes[i] = view.meshes[0];
            meshes[i].id = i + 1;
            meshes[i].layer = i < 2 ? LC_MATERIAL_OPAQUE : LC_MATERIAL_CUTOUT;
            instances[i] = initial;
            visible[3 - i] = {i + 1, UINT32_MAX, 0, slots[i], 1};
        }
        view.flags = LC_FRAME_INSTANCE_POOL;
        view.meshes = meshes.data();
        view.mesh_count = 4;
        view.visible = visible.data();
        view.visible_count = 4;
        view.instances = instances.data();
        view.instance_count = 4;
        view.instance_slots = slots.data();
        view.instance_capacity = 10;
        TerrainFrame frame{};
        ASSERT_TRUE(runFrame(view, frame));
        auto buffer = frame.PersistentInstances;
        ASSERT_TRUE(buffer);
        for (uint32_t layer = 0; layer < 2; ++layer) {
            const auto& layerData = frame.Draws->Layers[layer];
            ASSERT_EQ(layerData.Batches.size(), 2u);
            ASSERT_EQ(layerData.IndexedArguments.size(), 2u);
            EXPECT_EQ(layerData.IndexedArguments[0].FirstInstance, slots[layer * 2 + 1]);
            EXPECT_EQ(layerData.IndexedArguments[1].FirstInstance, slots[layer * 2]);
        }
        view.meshes = nullptr;
        view.mesh_count = 0;
        view.visible = nullptr;
        view.visible_count = 0;
        view.flags |= LC_FRAME_REUSE_VISIBLE;
        view.instance_base_version = 1;
        view.instances_version = 2;
        view.instance_count = 1;
        instances[0].fade_start_ms = 123u;
        ASSERT_TRUE(runFrame(view, frame));
        EXPECT_EQ(buffer.Get(), frame.PersistentInstances.Get());
        EXPECT_EQ(residency.View(0).Instances[7].fade_start_ms, 123u);
        EXPECT_EQ(residency.View(0).Instances[3].fade_start_ms, 0u);
        EXPECT_FALSE(runFrame(view, frame));  // The previous base was consumed.
        view.instance_base_version = 2;
        view.instance_capacity = 512;
        ASSERT_TRUE(runFrame(view, frame));
        EXPECT_NE(buffer.Get(), frame.PersistentInstances.Get());
        EXPECT_EQ(residency.View(0).Instances[3].fade_start_ms, 0u);
    });
}

TEST(TerrainResidencyCache, WireframeCoalescesOnlyConsecutivePageDraws) {
    WithTerrainViews([](TerrainResidency&, auto makeView, auto runFrame, lc_instance initial) {
        auto view = makeView(1, 1, 1, 1, &initial, true);
        radray::array meshes{view.meshes[0], view.meshes[0]};
        meshes[1].id = 2;
        const radray::array instances{initial, initial, initial, initial};
        const radray::array visible{
            lc_visible_item{1, UINT32_MAX, 0, 0, 1},
            lc_visible_item{2, UINT32_MAX, 0, 1, 1},
            lc_visible_item{1, UINT32_MAX, 0, 2, 1},
            lc_visible_item{1, UINT32_MAX, 0, 3, 1},
        };
        view.flags = LC_FRAME_WIREFRAME;
        view.meshes = meshes.data();
        view.mesh_count = uint32_t(meshes.size());
        view.visible = visible.data();
        view.visible_count = uint32_t(visible.size());
        view.instances = instances.data();
        view.instance_count = uint32_t(instances.size());
        TerrainFrame frame{};
        ASSERT_TRUE(runFrame(view, frame));
        const auto& draws = frame.Draws->Layers[Solid];
        ASSERT_EQ(draws.IndexedArguments.size(), visible.size());
        for (size_t i = 0; i < visible.size(); ++i) EXPECT_EQ(draws.IndexedArguments[i].FirstInstance, visible[i].first_instance);
        ASSERT_EQ(draws.Batches.size(), 3u);
        EXPECT_EQ(draws.Batches[0].ArgumentCount, 1u);
        EXPECT_EQ(draws.Batches[1].ArgumentCount, 1u);
        EXPECT_EQ(draws.Batches[2].ArgumentCount, 2u);
    });
}

TEST(TerrainResidencyCache, ClassicOverrideKeepsCrossPageOrderUntilRemoved) {
    WithTerrainViews([](TerrainResidency&, auto makeView, auto runFrame, lc_instance initial) {
        auto view = makeView(1, 1, 1, 1, &initial, true);
        radray::array meshes{view.meshes[0], view.meshes[0]};
        meshes[1].id = 2;
        for (auto& mesh : meshes) mesh.layer = LC_MATERIAL_TRANSLUCENT;
        const radray::array<uint32_t, 6> quad{0, 1, 2, 2, 3, 0};
        const radray::array indices{lc_index_update{1, quad.data(), 6, 0}, lc_index_update{2, quad.data(), 6, 0}};
        const radray::array instances{initial, lc_instance{{10, 0, 0}, 0}, lc_instance{{20, 0, 0}, 0}};
        struct {
            radray::array<lc_visible_item, 3> Items;
            radray::array<lc_terrain_draw_ids, 3> Ids;
        } table{{lc_visible_item{1, UINT32_MAX, 1, 0, 1}, lc_visible_item{2, UINT32_MAX, 2, 1, 1}, lc_visible_item{1, UINT32_MAX, 3, 2, 1}},
                {lc_terrain_draw_ids{40, 9}, lc_terrain_draw_ids{80, 11}, lc_terrain_draw_ids{40, 17}}};
        auto& visible = table.Items;
        view.meshes = meshes.data();
        view.mesh_count = uint32_t(meshes.size());
        view.indices = indices.data();
        view.index_count = uint32_t(indices.size());
        view.visible = visible.data();
        view.visible_count = uint32_t(visible.size());
        view.instances = instances.data();
        view.instance_count = uint32_t(instances.size());
        TerrainFrame frame{};
        auto check = [&](uint32_t flags, uint32_t second, uint32_t third, size_t batches) {
            view.flags = flags;
            ASSERT_TRUE(runFrame(view, frame));
            ++view.output_sequence;
            const auto& draws = frame.Draws->Layers[Translucent];
            ASSERT_EQ(draws.IndexedArguments.size(), 3u);
            EXPECT_EQ(draws.IndexedArguments[0].FirstInstance, 0u);
            EXPECT_EQ(draws.IndexedArguments[1].FirstInstance, second);
            EXPECT_EQ(draws.IndexedArguments[2].FirstInstance, third);
            EXPECT_EQ(draws.Batches.size(), batches);
        };
        check(0, 2, 1, 2);
        view.mesh_count = view.index_count = 0;
        check(LC_FRAME_TERRAIN_COMPAT_TRANSLUCENT, 1, 2, 3);
        // Equal application keys must retain input order even though two items share a page.
        for (auto& item : visible) item.sort_key = 1;
        ++view.visible_version;
        check(LC_FRAME_TERRAIN_COMPAT_TRANSLUCENT, 1, 2, 3);
        check(LC_FRAME_TERRAIN_COMPAT_TRANSLUCENT | LC_FRAME_TERRAIN_VISIBLE_IDS | LC_FRAME_TERRAIN_LOGICAL_TRANSLUCENT, 1, 2, 3);
        const auto ids = frame.LogicalInstances[Translucent];
        ASSERT_EQ(ids.size(), table.Ids.size());
        for (size_t i = 0; i < ids.size(); ++i) {
            EXPECT_EQ(ids[i].Value.OriginalVertex, table.Ids[ids[i].Slot].base_vertex);
            EXPECT_EQ(ids[i].Value.OriginalInstance, table.Ids[ids[i].Slot].first_instance);
            EXPECT_EQ(ids[i].Value.PhysicalVertex, 0u);
            EXPECT_EQ(ids[i].Value.QuadOffset, UINT32_MAX);
        }
        check(0, 2, 1, 2);
        EXPECT_TRUE(frame.LogicalInstances[Translucent].empty());
        visible[2].first_instance = visible[0].first_instance;
        ++view.visible_version;
        view.flags = LC_FRAME_TERRAIN_COMPAT_TRANSLUCENT | LC_FRAME_TERRAIN_VISIBLE_IDS | LC_FRAME_TERRAIN_LOGICAL_TRANSLUCENT;
        EXPECT_FALSE(runFrame(view, frame));  // One physical slot would expose two different MC instance numbers.
    });
}

TEST(TerrainResidencyCache, ScatteredUpdatesAndNewTailShareOnePackedUpload) {
    WithTerrainViews([](TerrainResidency&, auto makeView, auto runFrame, lc_instance initial) {
        constexpr uint32_t kCount = 2900;
        constexpr uint32_t kCapacity = 10 * kCount;
        uint32_t seed = 2;
        initial.origin[0] = 123;
        auto view = makeView(1, 1, 1, 1, &initial, false);
        view.flags = LC_FRAME_INSTANCE_POOL;
        view.visible_count = 0;
        view.instance_slots = &seed;
        view.instance_capacity = kCapacity;
        TerrainFrame frame{};
        ASSERT_TRUE(runFrame(view, frame));
        auto pool = frame.PersistentInstances;

        radray::vector<uint32_t> ids;
        for (uint32_t i = kCount; i > 0; --i) ids.push_back((i - 1) * 10);
        ids.push_back(3);
        ids.push_back(3);
        radray::vector<lc_instance> updates(ids.size());
        for (size_t i = 0; i < ids.size(); ++i) updates[i].origin[0] = int32_t(i + 1);
        view.instances = updates.data();
        view.instance_slots = ids.data();
        view.instance_count = uint32_t(ids.size());
        view.instance_capacity = kCapacity + 2;
        view.instance_base_version = 1;
        view.instances_version = 2;
        ASSERT_TRUE(runFrame(view, frame, [&](std::span<GeometryUpload> uploads) {
            ASSERT_EQ(uploads.size(), 1u);
            auto& upload = uploads.front();
            ASSERT_EQ(upload.Destinations.size(), 1u);
            const auto& destination = upload.Destinations.front();
            EXPECT_EQ(destination.Buffer.Get(), pool.Get());
            const auto ranges = destination.Ranges;
            ASSERT_EQ(ranges.size(), kCount + 1);
            EXPECT_EQ(ranges.front().Size, 4 * sizeof(lc_instance));
            EXPECT_EQ(ranges.back().Offset, kCapacity * sizeof(lc_instance));
            EXPECT_EQ(ranges.back().Size, 2 * sizeof(lc_instance));
            radray::vector<lc_instance> packed(kCount + 5);
            auto bytes = std::as_writable_bytes(std::span(packed));
            ASSERT_EQ(upload.Source.GetMaxSize(), bytes.size());
            radray::RDGUploadWriteContext context{bytes, bytes.size()};
            ASSERT_TRUE(upload.Source.Write(context));
            EXPECT_EQ(packed[0].origin[0], int32_t(kCount));
            EXPECT_EQ(packed[2].origin[0], 123);
            EXPECT_EQ(packed[3].origin[0], updates.back().origin[0]);
            EXPECT_EQ(packed[4].origin[0], int32_t(kCount - 1));
            EXPECT_EQ(packed.back().origin[0], 0);
        }));
        view.instance_base_version = 2;
        view.instance_count = 0;
        ASSERT_TRUE(runFrame(view, frame, [](std::span<GeometryUpload> uploads) { EXPECT_TRUE(uploads.empty()); }));
    });
}

TEST(FrameOpInline, StoresSmallTrivialPayloadsInlineAndLargeByPointer) {
    struct Small {
        uint32_t Value;
    };
    struct Large {
        uint64_t A;
        uint64_t B;
    };
    using Op = FrameOp<uint32_t, Small, Large>;
    static_assert(Op::kInline<uint32_t>);
    static_assert(Op::kInline<Small>);
    static_assert(!Op::kInline<Large>);
    static_assert(std::is_trivially_destructible_v<Op>);

    Op empty{};
    EXPECT_FALSE(empty.Get<uint32_t>().has_value());
    EXPECT_FALSE(empty.Get<Small>().has_value());
    EXPECT_EQ(empty.Get<Large>(), nullptr);

    Op inlineU32(42u);
    ASSERT_TRUE(inlineU32.Get<uint32_t>().has_value());
    EXPECT_EQ(*inlineU32.Get<uint32_t>(), 42u);
    EXPECT_FALSE(inlineU32.Get<Small>().has_value());
    EXPECT_EQ(inlineU32.Get<Large>(), nullptr);

    Op inlineSmall(Small{99u});
    ASSERT_TRUE(inlineSmall.Get<Small>().has_value());
    EXPECT_EQ(inlineSmall.Get<Small>()->Value, 99u);
    EXPECT_FALSE(inlineSmall.Get<uint32_t>().has_value());

    Large payload{123, 456};
    Op external(&payload);
    EXPECT_EQ(external.Get<Large>(), &payload);
    EXPECT_FALSE(external.Get<uint32_t>().has_value());
}

TEST(TerrainBounds, OnlyStrictlySeparatedScreenBoundsCanCross) {
    TerrainHotSlot hot{};
    hot.Flags = kTerrainHotFlagFiniteBounds;
    hot.MaxBound[0] = hot.MaxBound[1] = hot.MaxBound[2] = 1;
    lc_terrain_view_desc frame{};
    for (int i = 0; i < 16; i += 5) frame.projection[i] = frame.view[i] = 1;
    lc_instance first{};
    lc_instance other{};
    auto a = ProjectTerrainBounds(hot, first, frame);
    other.origin[2] = 3;
    EXPECT_FALSE(AreProjectedBoundsDisjoint(a, ProjectTerrainBounds(hot, other, frame)));
    other.origin[0] = 1;
    EXPECT_FALSE(AreProjectedBoundsDisjoint(a, ProjectTerrainBounds(hot, other, frame)));
    other.origin[0] = 2;
    EXPECT_TRUE(AreProjectedBoundsDisjoint(a, ProjectTerrainBounds(hot, other, frame)));
    frame.projection[15] = 0;
    EXPECT_FALSE(AreProjectedBoundsDisjoint(a, ProjectTerrainBounds(hot, other, frame)));
}

TEST(StaticGeometry, BuiltinsStayResidentAndUserIdsCanBeReused) {
    radray::test::FakeDevice device;
    device.EnableHostBuffers = true;
    radray::unique_ptr<StaticGeometryRegistry> registry;
    ASSERT_TRUE(StaticGeometryRegistry::Create(device, registry));
    const auto* particle = registry->Find(StaticGeometryRegistry::kParticleUnitQuadId);
    const auto* shadow = registry->Find(StaticGeometryRegistry::kShadowUnitQuadId);
    ASSERT_NE(particle, nullptr);
    ASSERT_NE(shadow, nullptr);
    EXPECT_EQ(particle->IndexCount, 6u);
    EXPECT_EQ(shadow->Geometry.GetFirstElement(), 4u);
    EXPECT_FALSE(registry->Remove(2));
    radray::array<radray::byte, 96> vertices{};
    uint32_t page = UINT32_MAX;
    EXPECT_FALSE(registry->Upsert(15, vertices, 4, 6, page));
    ASSERT_TRUE(registry->Upsert(16, vertices, 4, 6, page));
    EXPECT_EQ(page, 0u);
    ASSERT_TRUE(registry->Remove(16));
    EXPECT_EQ(registry->Find(16), nullptr);
    ASSERT_TRUE(registry->Upsert(16, vertices, 4, 6, page));
    registry->BeginSlot();
    EXPECT_NE(registry->Find(1)->Geometry.GetBuffer(), nullptr);
}

TEST(InstancedGeometry, ValidatesStrideAndCombinesAdjacentRunsOnTheSamePage) {
    radray::test::FakeDevice device;
    device.EnableHostBuffers = true;
    radray::unique_ptr<StaticGeometryRegistry> geometry;
    ASSERT_TRUE(StaticGeometryRegistry::Create(device, geometry));
    auto quadBuffer = radray::GpuBuffer::Create(
                          device,
                          {.Size = 64u * 4u, .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::CopyDestination})
                          .Unwrap();
    const QuadIndexBinding quad{quadBuffer, 0u, 6u, 4u};
    const radray::array runs{
        InstancedGeometryFeature::WireRun{1, 0, 1, 0},
        InstancedGeometryFeature::WireRun{2, 1, 2, 0},
    };
    const radray::array layouts{radray::gpu::VertexBufferLayout{1, 56, radray::gpu::VertexStepMode::Instance}};
    std::pmr::monotonic_buffer_resource memory;
    std::pmr::vector<radray::gpu::DrawIndexedIndirectArguments> args(&memory);
    InstancedGeometryFeature feature{};
    auto decode = [&](size_t runCount, uint32_t stride, uint64_t offset, bool mdi) {
        return feature.DecodeRuns(
            memory,
            std::as_bytes(std::span(runs).first(runCount)),
            3,
            stride,
            offset,
            168,
            layouts,
            *geometry,
            quad,
            args,
            mdi,
            2);
    };
    EXPECT_FALSE(decode(2, 64, 0, true));
    EXPECT_FALSE(decode(2, 56, UINT64_MAX, true));
    EXPECT_FALSE(decode(2, 56, 1, true));
    ASSERT_TRUE(decode(1, 56, 0, true));
    EXPECT_FALSE(feature.UsesIndirect());
    EXPECT_TRUE(args.empty());
    ASSERT_TRUE(decode(2, 56, 0, false));
    EXPECT_EQ(feature.DrawCount(), 2u);
    EXPECT_TRUE(args.empty());
    ASSERT_TRUE(decode(2, 56, 0, true));
    EXPECT_TRUE(feature.UsesIndirect());
    EXPECT_EQ(feature.DrawCount(), 1u);
    ASSERT_EQ(args.size(), 2u);
    EXPECT_EQ(args[0].FirstInstance, 0u);
    EXPECT_EQ(args[1].FirstInstance, 1u);
    EXPECT_EQ(args[1].InstanceCount, 2u);
}

class TerrainPromotion : public ::testing::Test {
protected:
    enum Result { Transient,
                  Upload,
                  Reuse };
    radray::test::FakeDevice _device;
    SlotPromotedBuffer _cache;
    radray::IntrusivePtr<radray::GpuBuffer> _output;
    bool _upload{};

    void SetUp() override { _device.EnableHostBuffers = true; }

    void ExpectFrame(uint64_t bytes, bool unchanged, Result expected, bool hasDraws = true) {
        SCOPED_TRACE(::testing::Message() << "bytes=" << bytes << " unchanged=" << unchanged << " hasDraws=" << hasDraws);
        ASSERT_TRUE(_cache.Prepare(_device, unchanged, bytes, radray::gpu::BufferUse::Vertex, _output, _upload, hasDraws));
        EXPECT_EQ(bool(_output), expected != Transient);
        EXPECT_EQ(_upload, expected == Upload);
    }
};

TEST_F(TerrainPromotion, ChangesUseTransientStorageAndSecondStableFramePromotes) {
    ExpectFrame(32, false, Transient);
    ExpectFrame(32, true, Transient);
    ExpectFrame(32, true, Upload);
    const auto first = _output;
    ExpectFrame(32, true, Reuse);
    ExpectFrame(32, false, Transient);
    ExpectFrame(32, true, Transient);
    ExpectFrame(32, true, Upload);
    EXPECT_EQ(_output, first);
}

TEST_F(TerrainPromotion, AllocatesOnlyAtCapacityBoundaries) {
    _device.Capabilities.Limits.MaxBufferSize = 12000;
    radray::vector<uint64_t> allocations;
    _device.OnCreateBuffer = [&](const radray::gpu::BufferDescriptor& desc) { allocations.push_back(desc.Size); };
    for (auto [bytes, capacity] : {
             std::pair{20u, 4096u},
             {64u, 4096u},
             {1024u, 4096u},
             {4096u, 4096u},
             {4097u, 8192u},
             {8192u, 8192u},
             {8193u, 12000u},
             {12000u, 12000u},
             {3000u, 12000u},
             {2999u, 4096u},
         }) {
        SCOPED_TRACE(bytes);
        ExpectFrame(bytes, false, Transient);
        ExpectFrame(bytes, true, Transient);
        ExpectFrame(bytes, true, Upload);
        ASSERT_TRUE(_output);
        EXPECT_EQ(_output->GetDesc().Size, capacity);
    }
    EXPECT_EQ(allocations, (radray::vector<uint64_t>{4096, 8192, 12000, 4096}));
    ExpectFrame(0, false, Transient);
    EXPECT_FALSE(_cache.Buffer);
}

TEST_F(TerrainPromotion, FailedGrowthPreservesCacheAndOutputsForRetry) {
    _device.Capabilities.Limits.MaxBufferSize = 200;
    ExpectFrame(65, false, Transient);
    ExpectFrame(65, true, Transient);
    ExpectFrame(65, true, Upload);
    const auto original = _output;
    ASSERT_TRUE(original);
    EXPECT_EQ(original->GetDesc().Size, 200u);
    ExpectFrame(201, false, Transient);
    ExpectFrame(201, true, Transient);
    _output = original;
    const auto expectFailure = [&] {
        EXPECT_FALSE(_cache.Prepare(_device, true, 201, radray::gpu::BufferUse::Vertex, _output, _upload));
        EXPECT_EQ(_output, original);
        EXPECT_FALSE(_upload);
        EXPECT_EQ(_cache.Buffer, original);
        EXPECT_EQ(_cache.StableFrames, 1u);
        EXPECT_EQ(_cache.LastBytes, 201u);
    };
    expectFailure();
    _device.Capabilities.Limits.MaxBufferSize = 4096;
    _device.BuffersUntilFailure = 0;
    expectFailure();
    _device.BuffersUntilFailure = 1;
    ExpectFrame(201, true, Upload);
    EXPECT_NE(_output, original);
    ExpectFrame(201, true, Reuse);
}

TEST_F(TerrainPromotion, SizeChangesRestartObservationEvenOnReportedHits) {
    ExpectFrame(4100, true, Transient);
    ExpectFrame(4100, true, Transient);
    ExpectFrame(4100, true, Upload);
    const auto first = _output;
    ExpectFrame(4200, true, Transient);
    ExpectFrame(4200, true, Transient);
    ExpectFrame(4200, true, Upload);
    EXPECT_EQ(_output, first);
    ExpectFrame(20, true, Transient);
    EXPECT_FALSE(_cache.Buffer);
    ExpectFrame(20, true, Transient);
    ExpectFrame(20, true, Upload);
    EXPECT_NE(_output, first);
}

TEST_F(TerrainPromotion, NoDrawFramesPreserveReadyInstancesAndDeferUploads) {
    ExpectFrame(65, false, Transient);
    ExpectFrame(65, true, Transient);
    ExpectFrame(65, true, Transient, false);
    EXPECT_FALSE(_cache.Buffer);
    ExpectFrame(65, true, Upload);
    const auto first = _output;
    ExpectFrame(65, true, Transient, false);
    ExpectFrame(65, true, Reuse);
    EXPECT_EQ(_output, first);

    ExpectFrame(65, false, Transient, false);
    ExpectFrame(65, true, Transient, false);
    ExpectFrame(65, true, Transient);
    ExpectFrame(65, true, Upload);
    EXPECT_EQ(_output, first);
    ExpectFrame(0, true, Transient, false);
    EXPECT_FALSE(_cache.Buffer);
}

TEST(TerrainSubmission, DirectAndIndirectConsumeTheSameIndexedBatch) {
    radray::test::FakeDevice device;
    device.EnableHostBuffers = true;
    auto vertices = radray::GpuBuffer::Create(device, {.Size = 4096, .Usage = radray::gpu::BufferUse::Vertex}).Unwrap();
    auto indices = radray::GpuBuffer::Create(device, {.Size = 4096, .Usage = radray::gpu::BufferUse::Index}).Unwrap();
    PipelineLayoutProbe layout;
    PipelineProbe pso(&layout);
    BufferProbe arguments;
    const radray::array<radray::gpu::DrawIndexedIndirectArguments, 2> drawArgs{{{6, 1, 0, 4, 0}, {12, 2, 6, 8, 3}}};
    const radray::array batches{TerrainDrawBatch{
        .VertexBuffer = vertices,
        .IndexBuffer = indices,
        .VertexStride = 28u,
        .IndexStride = 4u,
        .FirstArgument = 0u,
        .ArgumentCount = 2u,
        .HasNonZeroFirstInstance = true,
    }};
    EncoderProbe encoder;
    ASSERT_TRUE(SubmitTerrainDrawBatches(encoder, batches, drawArgs, {.RegularPipeline = &pso, .UseIndirect = false}));
    ASSERT_EQ(encoder.Direct.size(), 2u);
    EXPECT_EQ(std::memcmp(encoder.Direct.data(), drawArgs.data(), 2 * sizeof(radray::gpu::DrawIndexedIndirectArguments)), 0);
    ASSERT_TRUE(SubmitTerrainDrawBatches(
        encoder,
        batches,
        drawArgs,
        {
            .RegularPipeline = &pso,
            .IndirectSlice = {&arguments, 0, 40},
            .UseIndirect = true,
            .SupportsIndirectFirstInstance = true,
            .MaxDrawIndirectCount = 4,
        }));
    ASSERT_EQ(encoder.IndirectCalls.size(), 1u);
    EXPECT_EQ(encoder.IndirectCalls[0].Count, 2u);
    // Missing IndirectFirstInstance falls back to direct draws cleanly.
    encoder.Direct.clear();
    encoder.IndirectCalls.clear();
    ASSERT_TRUE(SubmitTerrainDrawBatches(
        encoder,
        batches,
        drawArgs,
        {
            .RegularPipeline = &pso,
            .IndirectSlice = {&arguments, 0, 40},
            .UseIndirect = true,
            .SupportsIndirectFirstInstance = false,
            .MaxDrawIndirectCount = 4,
        }));
    EXPECT_TRUE(encoder.IndirectCalls.empty());
    ASSERT_EQ(encoder.Direct.size(), 2u);
}

TEST(TerrainSubmission, AutoRequiresEveryCapabilityAndForcedModesRespectFailures) {
    radray::gpu::GpuDeviceCapabilities caps;
    bool indirect = true;
    EXPECT_TRUE(SelectTerrainSubmission(0, caps, indirect));
    EXPECT_FALSE(indirect);
    caps.Features.IndirectDraw = true;
    caps.Features.IndirectFirstInstance = true;
    for (auto limit : {0u, 1u}) {
        caps.Limits.MaxDrawIndirectCount = limit;
        EXPECT_TRUE(SelectTerrainSubmission(0, caps, indirect));
        EXPECT_FALSE(indirect);
        EXPECT_FALSE(SelectTerrainSubmission(LC_RENDERER_INDIRECT, caps, indirect));
    }
    caps.Limits.MaxDrawIndirectCount = 4;
    EXPECT_TRUE(SelectTerrainSubmission(0, caps, indirect));
    EXPECT_TRUE(indirect);
    EXPECT_TRUE(SelectTerrainSubmission(LC_RENDERER_DIRECT, caps, indirect));
    EXPECT_FALSE(indirect);
    caps.Features.IndirectFirstInstance = false;
    EXPECT_FALSE(SelectTerrainSubmission(LC_RENDERER_INDIRECT, caps, indirect));
    EXPECT_FALSE(SelectTerrainSubmission(3, caps, indirect));
    EXPECT_FALSE(SelectTerrainSubmission(4, caps, indirect));
}

TEST(TerrainFrameUpload, FrameConstantCarriesBindingAndPhysicalSlice) {
    BufferProbe buffer;
    const auto entry = FrameConstantBinding(31, {&buffer, 512, 256});
    EXPECT_EQ(entry.BindingId, 31u);
    EXPECT_EQ(entry.ArrayElement, 0u);
    const auto value = std::get<radray::gpu::ShaderBufferBinding>(entry.Value);
    EXPECT_EQ(value.Target, &buffer);
    EXPECT_EQ(value.Range.Offset, 512u);
    EXPECT_EQ(value.Range.Size, 256u);
}

TEST(TerrainFrameUpload, CompactQuadIndicesPreserveWindingThroughTheLastVertex) {
    constexpr uint32_t kVertices = 65536;
    radray::vector<radray::byte> bytes(kVertices / 4 * 6 * 2 + 2, radray::byte{0x7f});
    auto output = std::span{bytes}.subspan(1, bytes.size() - 2);
    ASSERT_TRUE(WriteQuadIndices(output, kVertices, 2));
    const radray::array<uint16_t, 6> last{65532, 65533, 65534, 65534, 65535, 65532};
    EXPECT_EQ(std::memcmp(output.data() + output.size() - sizeof(last), last.data(), sizeof(last)), 0);
    EXPECT_EQ(bytes.front(), radray::byte{0x7f});
    EXPECT_EQ(bytes.back(), radray::byte{0x7f});
    EXPECT_FALSE(WriteQuadIndices(output, kVertices + 4, 2));
    EXPECT_FALSE(WriteQuadIndices(output, kVertices, 1));
}

TEST(TerrainFrameUpload, QuadIndicesWriteOnlyTheFinalUnalignedRange) {
    radray::vector<radray::byte> storage(50, radray::byte{0x7f});
    ASSERT_TRUE(WriteQuadIndices(std::span{storage}.subspan(1, 48), 8));
    const radray::array<uint32_t, 12> expected{0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4};
    EXPECT_EQ(std::memcmp(storage.data() + 1, expected.data(), 48), 0);
    EXPECT_EQ(storage.front(), radray::byte{0x7f});
    EXPECT_EQ(storage.back(), radray::byte{0x7f});
    EXPECT_FALSE(WriteQuadIndices(std::span{storage}.subspan(1, 47), 8));
    EXPECT_FALSE(WriteQuadIndices({}, 1));
    EXPECT_TRUE(WriteQuadIndices({}, 0));
}

TEST(SceneFrameUpload, ExpandedLinesPreserveBothEndpointSides) {
    radray::array<radray::byte, 50> storage{};
    storage.fill(radray::byte{0x7f});
    ASSERT_TRUE(WriteLineIndices(std::span{storage}.subspan(1, 48), 8));
    const radray::array<uint32_t, 12> expected{0, 1, 2, 3, 2, 1, 4, 5, 6, 7, 6, 5};
    EXPECT_EQ(std::memcmp(storage.data() + 1, expected.data(), 48), 0);
    EXPECT_EQ(storage.front(), radray::byte{0x7f});
    EXPECT_EQ(storage.back(), radray::byte{0x7f});
    EXPECT_FALSE(WriteLineIndices({}, 2));
    EXPECT_TRUE(WriteLineIndices({}, 0));
}

lc_terrain_mesh_layout GroupLayout(std::span<const uint32_t> groups, radray::vector<uint8_t>& packed) {
    lc_terrain_mesh_layout wire{};
    for (auto group : groups) ++wire.group_quad_counts[group];
    if (!groups.empty()) {
        wire.flags = LC_TERRAIN_LAYOUT_FINITE_BOUNDS;
        std::fill_n(wire.maximum, 3, 1.5f);
    }
    if (std::count_if(std::begin(wire.group_quad_counts), std::end(wire.group_quad_counts), [](auto n) { return n > 0; }) > 1) {
        packed.assign((groups.size() * 3 + 7) / 8, 0);
        for (size_t i = 0; i < groups.size(); ++i) {
            const auto bit = i * 3;
            packed[bit / 8] |= uint8_t(groups[i] << (bit % 8));
            if (bit % 8 > 5) packed[bit / 8 + 1] |= uint8_t(groups[i] >> (8 - bit % 8));
        }
        wire.flags |= LC_TERRAIN_LAYOUT_WIREFRAME_GROUPS;
        wire.original_quad_groups = packed.data();
        wire.original_quad_groups_bytes = uint32_t(packed.size());
    }
    return wire;
}

TEST(TerrainPreanalyzedLayout, PackedWireframeIndicesRestoreOriginalVerticesForEveryFaceMask) {
    const radray::array<uint32_t, 11> groups{6, 0, 5, 2, 0, 1, 4, 3, 6, 2, 5};
    radray::vector<uint8_t> packed;
    auto wire = GroupLayout(groups, packed);
    TerrainMeshLayout layout;
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(wire, uint32_t(4 * groups.size()), LC_MATERIAL_OPAQUE, layout));
    const radray::array<uint32_t, 6> vertices{0, 1, 2, 2, 3, 0};
    for (uint32_t mask = 0; mask < 128; ++mask) {
        size_t selected = 0;
        for (auto g : groups) {
            if (mask & layout.GroupBits[g]) ++selected;
        }
        radray::vector<radray::byte> storage(selected * 24 + 2, radray::byte{0x7f});
        ASSERT_TRUE(WriteWireframeIndices(std::span{storage}.subspan(1, selected * 24), layout, mask));
        EXPECT_EQ(storage.front(), radray::byte{0x7f});
        EXPECT_EQ(storage.back(), radray::byte{0x7f});
        size_t index = 0;
        for (size_t q = 0; q < groups.size(); ++q) {
            if (mask & layout.GroupBits[groups[q]]) {
                for (auto vertex : vertices) {
                    uint32_t actual;
                    std::memcpy(&actual, storage.data() + 1 + index++ * 4, 4);
                    ASSERT_LT(actual, layout.VertexCount);
                    const auto group = groups[q];
                    size_t prior = std::count_if(groups.begin(), groups.end(), [&](auto g) { return g < group; });
                    prior += std::count(groups.begin(), groups.begin() + q, group);
                    EXPECT_EQ(actual, prior * 4 + vertex);
                }
            }
        }
    }
    EXPECT_FALSE(WriteWireframeIndices({}, layout, 128));
    EXPECT_FALSE(WriteWireframeIndices({}, layout, 127));
}

TEST(TerrainPreanalyzedLayout, SingleGroupNeedsNoRetainedWireframePermutation) {
    TerrainMeshLayout layout;
    radray::vector<uint8_t> packed;
    const radray::array groups{4u};
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(GroupLayout(groups, packed), 4, LC_MATERIAL_CUTOUT, layout));
    EXPECT_TRUE(layout.OriginalQuadGroups.empty());
    radray::array<radray::byte, 24> indices{};
    radray::array<radray::byte, 24> expected{};
    ASSERT_TRUE(WriteWireframeIndices(indices, layout, 1));
    ASSERT_TRUE(WriteQuadIndices(expected, 4));
    EXPECT_EQ(indices, expected);
    EXPECT_TRUE(WriteWireframeIndices({}, layout, 0));
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout({}, 0, LC_MATERIAL_OPAQUE, layout));
    EXPECT_TRUE(WriteWireframeIndices({}, layout, 0));
}

TEST(TerrainPreanalyzedLayout, InverseProjectionEyeIncludesTranslationAndRejectsInvalidMatrices) {
    lc_terrain_view_desc frame{};
    for (uint32_t i = 0; i < 4; i++) frame.projection[i * 5] = frame.view[i * 5] = 1;
    EXPECT_FALSE(ComputeTerrainEye(frame).Valid);
    frame.projection[10] = frame.projection[15] = 0;
    frame.projection[11] = -1;
    frame.projection[14] = 1;
    frame.projection[12] = -2;
    auto eye = ComputeTerrainEye(frame);
    ASSERT_TRUE(eye.Valid);
    EXPECT_NEAR(eye.Offset[0], 2, 1e-6);
    frame.view[12] = -3;
    eye = ComputeTerrainEye(frame);
    ASSERT_TRUE(eye.Valid);
    EXPECT_NEAR(eye.Offset[0], 5, 1e-6);
    frame.projection[0] = std::numeric_limits<float>::infinity();
    EXPECT_FALSE(ComputeTerrainEye(frame).Valid);
    frame = {};
    EXPECT_FALSE(ComputeTerrainEye(frame).Valid);
}

TEST(TerrainPreanalyzedLayout, DecodesGroupRangesAndRejectsMalformedLayouts) {
    const radray::array<uint32_t, 11> groups{6, 0, 5, 2, 0, 1, 4, 3, 6, 2, 5};
    radray::vector<uint8_t> packed;
    auto wire = GroupLayout(groups, packed);
    constexpr uint32_t kVertexCount = uint32_t(groups.size()) * 4;
    TerrainMeshLayout actual;
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(wire, kVertexCount, LC_MATERIAL_OPAQUE, actual));
    EXPECT_EQ(actual.VertexCount, kVertexCount);
    EXPECT_EQ(actual.OriginalQuadGroups, packed);
    ASSERT_EQ(actual.Ranges.size(), 7u);
    uint32_t first = 0;
    for (size_t i = 0; i < 7; ++i) {
        EXPECT_EQ(actual.GroupBits[i], 1u << i);
        EXPECT_EQ(actual.Ranges[i].First, first);
        EXPECT_EQ(actual.Ranges[i].Count, wire.group_quad_counts[i] * 6);
        first += actual.Ranges[i].Count;
    }

    // Rejection paths.
    auto badCount = wire;
    badCount.group_quad_counts[0] += 1;
    EXPECT_FALSE(BuildPreanalyzedTerrainMeshLayout(badCount, kVertexCount, LC_MATERIAL_OPAQUE, actual));
    auto badBounds = wire;
    badBounds.minimum[1] = 100.0f;
    badBounds.maximum[1] = 1.0f;
    EXPECT_FALSE(BuildPreanalyzedTerrainMeshLayout(badBounds, kVertexCount, LC_MATERIAL_OPAQUE, actual));
    auto badWf = wire;
    badWf.original_quad_groups_bytes -= 1;
    EXPECT_FALSE(BuildPreanalyzedTerrainMeshLayout(badWf, kVertexCount, LC_MATERIAL_OPAQUE, actual));
    auto unexpectedPackedBytes = wire;
    unexpectedPackedBytes.packed_bytes = 1;
    EXPECT_FALSE(BuildPreanalyzedTerrainMeshLayout(unexpectedPackedBytes, kVertexCount, LC_MATERIAL_OPAQUE, actual));
    auto badTranslucent = wire;
    EXPECT_FALSE(BuildPreanalyzedTerrainMeshLayout(badTranslucent, kVertexCount, LC_MATERIAL_TRANSLUCENT, actual));

    // Valid translucent preanalyzed layout (only group 6, no wireframe groups).
    lc_terrain_mesh_layout transWire{};
    transWire.group_quad_counts[6] = 2;
    transWire.flags = LC_TERRAIN_LAYOUT_FINITE_BOUNDS;
    transWire.maximum[0] = transWire.maximum[1] = transWire.maximum[2] = 1.0f;
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(transWire, 8, LC_MATERIAL_TRANSLUCENT, actual));
    ASSERT_EQ(actual.Ranges.size(), 1u);
    EXPECT_EQ(actual.Ranges[0].Count, 12u);
    EXPECT_TRUE(actual.OriginalQuadGroups.empty());
}

TEST(TerrainHotSlotFastPath, PackedAndWideRangesMatchEveryFaceMask) {
    for (bool wide : {false, true}) {
        TerrainHotSlot hot{};
        hot.FullMask = hot.ValidMask = 127;
        hot.FirstVertex = 40;
        if (wide) hot.Flags |= kTerrainHotFlagWideCounts;
        TerrainMeshLayout layout{};
        for (uint32_t r = 0; r < 7; ++r) {
            const uint32_t quads = (wide && r == 0) ? 70000 : r + 1;
            layout.Ranges.push_back({hot.IndexCount, quads * 6});
            hot.IndexCount += quads * 6;
            if (r < 6 && !wide) hot.RangeEndQuads[r] = uint16_t(hot.IndexCount / 6);
        }
        for (uint32_t mask = 0; mask <= 127; ++mask) {
            for (uint32_t instances : {1u, 3u}) {
                radray::vector<radray::gpu::DrawIndexedIndirectArguments> actual;
                radray::vector<radray::gpu::DrawIndexedIndirectArguments> reference;
                EmitHotSlotSolidIndirectArgs(hot, wide ? &layout : nullptr, 100, mask, 7, instances, actual);
                for (uint32_t r = 0; r < 7; ++r) {
                    if (!(mask & (1u << r))) continue;
                    const auto& range = layout.Ranges[r];
                    if (instances == 1 && !reference.empty() && reference.back().FirstIndex + reference.back().IndexCount == 100 + range.First) {
                        reference.back().IndexCount += range.Count;
                    } else {
                        reference.push_back({range.Count, instances, 100 + range.First, 40, 7});
                    }
                }
                ASSERT_EQ(actual.size(), reference.size());
                if (!actual.empty()) {
                    EXPECT_EQ(std::memcmp(actual.data(), reference.data(), actual.size() * sizeof(actual[0])), 0);
                }
            }
        }
    }
}

TEST(TerrainHotSlotFastPath, CrossingMaskAndContiguousArgumentsMatchReference) {
    const radray::array groups{0u, 0u, 2u, 3u, 6u};
    radray::vector<uint8_t> packed;
    TerrainMeshLayout layout;
    ASSERT_TRUE(BuildPreanalyzedTerrainMeshLayout(GroupLayout(groups, packed), 20, LC_MATERIAL_OPAQUE, layout));

    TerrainHotSlot hot{};
    for (uint32_t a = 0; a < 3; ++a) {
        hot.MinBound[a] = float(layout.Minimum[a]);
        hot.MaxBound[a] = float(layout.Maximum[a]);
    }
    hot.FirstVertex = 40;
    hot.Layer = LC_MATERIAL_OPAQUE;
    hot.FullMask = uint8_t((1u << layout.Ranges.size()) - 1u);
    hot.ValidMask = hot.FullMask;
    hot.Flags = kTerrainHotFlagActive | kTerrainHotFlagFiniteBounds | kTerrainHotFlagHasIndices;
    hot.IndexCount = layout.VertexCount / 4 * 6;
    for (uint32_t g = 0; g < 7; ++g) hot.GroupBits[g] = uint8_t(layout.GroupBits[g]);
    for (size_t r = 0; r < layout.Ranges.size() && r < 6; ++r) {
        hot.RangeEndQuads[r] = uint16_t((layout.Ranges[r].First + layout.Ranges[r].Count) / 6);
    }

    lc_terrain_view_desc view{};
    view.camera_block[0] = 0;
    view.camera_block[1] = 64;
    view.camera_block[2] = 0;
    view.camera_fraction[0] = 0.2f;
    view.camera_fraction[1] = 0.2f;
    view.camera_fraction[2] = 0.5f;
    // Distant chunk at X = 160, Y = 64 (same Y slab -> moving Y across 64.5 must change the cached mask).
    const lc_instance inst{{160, 64, 0}, 0u};
    const radray::array<int32_t, 3> camBlock{view.camera_block[0], view.camera_block[1], view.camera_block[2]};
    const radray::array<double, 3> fracEye{view.camera_fraction[0], view.camera_fraction[1], view.camera_fraction[2]};
    TerrainEyeCrossingCache crossing{camBlock, fracEye, {}, true};
    const lc_visible_item item{0, UINT32_MAX, 0, 0, 1};
    const uint32_t hotMask = crossing.Capture(item, hot, {&inst, 1});
    ASSERT_EQ(crossing.CrossingItems.size(), 1u);
    const uint32_t refMask = TerrainVisibleMask(layout, {{}, true}, view, {&inst, 1});
    EXPECT_EQ(hotMask, refMask);

    const lc_instance distant{{160, 256, -144}, 0u};
    TerrainEyeCrossingCache empty{camBlock, fracEye, {}, true};
    empty.Capture(item, hot, {&distant, 1});
    EXPECT_TRUE(empty.CrossingItems.empty());
    EXPECT_TRUE(empty.Matches(camBlock, {0.9, 0.8, 0.1}, true, {&hot, 1}, {&distant, 1}));
    auto general = item;
    general.element_mask = hot.GroupBits[6];
    empty.Capture(general, hot, {&inst, 1});
    EXPECT_TRUE(empty.CrossingItems.empty());

    auto bounded = hot;
    for (uint32_t a = 0; a < 3; ++a) {
        if (hot.MinBound[a] >= 0 && hot.MaxBound[a] <= 16) bounded.SectionBoundsAxes |= uint8_t(1u << a);
    }
    for (double x : {-200.0, -2.01, -2.0, 0.5, 16.0, 18.0, 18.01, 200.0}) {
        const radray::array<double, 3> eye{x, 0.5, 0.5};
        TerrainEyeCrossingCache reference{camBlock, eye, {}, true};
        TerrainEyeCrossingCache optimized{camBlock, eye, {}, true};
        const lc_instance local{{0, 64, 0}, 0u};
        EXPECT_EQ(reference.Capture(item, hot, {&local, 1}), optimized.Capture(item, bounded, {&local, 1}));
        EXPECT_EQ(reference.CrossingItems.size(), optimized.CrossingItems.size());
    }

    for (int diff : {INT32_MIN, -5, -4, -3, -2, 0, 17, 18, 19, 20, 21, INT32_MAX}) {
        const radray::array<int32_t, 3> block{diff, diff, diff};
        const lc_instance local{{0, 0, 0}, 0u};
        for (double f : {-1.51, -1.5, 0.0, 1.5, 1.51}) {
            const radray::array<double, 3> eye{f, f, f};
            TerrainEyeCrossingCache reference{block, eye, {}, true};
            TerrainEyeCrossingCache optimized{block, eye, {}, true};
            EXPECT_EQ(reference.Capture(item, hot, {&local, 1}), optimized.Capture(item, bounded, {&local, 1}));
            EXPECT_EQ(reference.Lower, optimized.Lower);
            EXPECT_EQ(reference.Upper, optimized.Upper);
        }
    }
    // Motion inside the box keeps an unchanged effective mask.
    lc_terrain_view_desc moved = view;
    moved.camera_fraction[1] = 0.3f;
    EXPECT_TRUE(crossing.Matches(
        {moved.camera_block[0], moved.camera_block[1], moved.camera_block[2]},
        {moved.camera_fraction[0], moved.camera_fraction[1], moved.camera_fraction[2]},
        true,
        {&hot, 1},
        {&inst, 1}));

    // Crossing the distant chunk's Y=64.0 min plane (camera Y drops below 64.0 - 0.001) changes the cached mask.
    moved.camera_block[1] = 63;
    moved.camera_fraction[1] = 0.9f;
    EXPECT_FALSE(crossing.Matches(
        {moved.camera_block[0], moved.camera_block[1], moved.camera_block[2]},
        {moved.camera_fraction[0], moved.camera_fraction[1], moved.camera_fraction[2]},
        true,
        {&hot, 1},
        {&inst, 1}));

    for (double dx : {-0.99, -0.4, 0.0, 0.3, 0.99}) {
        for (double dy : {-0.99, -0.20101, -0.201, -0.20099, 0.0, 0.99}) {
            for (double dz : {-0.99, 0.0, 0.99}) {
                const radray::array<double, 3> testEye{fracEye[0] + dx, fracEye[1] + dy, fracEye[2] + dz};
                const auto expected = ComputeHotSlotVisibleMask(hot, camBlock, testEye, true, {&inst, 1});
                EXPECT_EQ(crossing.Matches(camBlock, testEye, true, {&hot, 1}, {&inst, 1}), expected == hotMask);
            }
        }
    }

    // Direct MDI emission: groups 0 (bit 0, 12 indices) + 2 (bit 1, 6 indices) merge to 18; bit 2 skipped; group 6 (bit 3, 6 indices) separate.
    radray::vector<radray::gpu::DrawIndexedIndirectArguments> args;
    EmitHotSlotSolidIndirectArgs(hot, nullptr, 100u, (1u << 0) | (1u << 1) | (1u << 3), 7u, 1u, args);
    ASSERT_EQ(args.size(), 2u);
    EXPECT_EQ(args[0].IndexCount, 18u);
    EXPECT_EQ(args[0].FirstIndex, 100u);
    EXPECT_EQ(args[0].VertexOffset, 40);
    EXPECT_EQ(args[0].FirstInstance, 7u);
    EXPECT_EQ(args[0].InstanceCount, 1u);
    EXPECT_EQ(args[1].IndexCount, 6u);
    EXPECT_EQ(args[1].FirstIndex, 124u);

    // Multi-instance does not merge contiguous groups.
    args.clear();
    EmitHotSlotSolidIndirectArgs(hot, nullptr, 100u, (1u << 0) | (1u << 1), 3u, 4u, args);
    ASSERT_EQ(args.size(), 2u);
    EXPECT_EQ(args[0].IndexCount, 12u);
    EXPECT_EQ(args[0].InstanceCount, 4u);
    EXPECT_EQ(args[1].IndexCount, 6u);
    EXPECT_EQ(args[1].FirstIndex, 112u);
    EXPECT_EQ(args[1].InstanceCount, 4u);

    // Wide-counts fallback matches normal emission.
    hot.Flags |= kTerrainHotFlagWideCounts;
    radray::vector<radray::gpu::DrawIndexedIndirectArguments> wideArgs;
    EmitHotSlotSolidIndirectArgs(hot, &layout, 100u, (1u << 0) | (1u << 1) | (1u << 3), 7u, 1u, wideArgs);
    ASSERT_EQ(wideArgs.size(), 2u);
    EXPECT_EQ(wideArgs[0].IndexCount, 18u);
    EXPECT_EQ(wideArgs[1].FirstIndex, 124u);
}

TEST(TerrainResidencyCache, ClassicDisjointReorderHitsCacheWhenCameraIsStatic) {
    WithTerrainViews([](TerrainResidency&, auto makeView, auto runFrame, lc_instance initial) {
        auto view = makeView(1, 1, 1, 1, &initial, true);
        radray::array meshes{view.meshes[0], view.meshes[0]};
        meshes[1].id = 2;
        for (auto& mesh : meshes) mesh.layer = LC_MATERIAL_TRANSLUCENT;
        const radray::array<uint32_t, 6> quad{0, 1, 2, 2, 3, 0};
        const radray::array indices{lc_index_update{1, quad.data(), 6, 0}, lc_index_update{2, quad.data(), 6, 0}};
        const radray::array instances{initial, lc_instance{{10, 0, 0}, 0}, lc_instance{{20, 0, 0}, 0}};
        const radray::array visible{
            lc_visible_item{1, UINT32_MAX, 1, 0, 1},
            lc_visible_item{2, UINT32_MAX, 2, 1, 1},
            lc_visible_item{1, UINT32_MAX, 3, 2, 1},
        };
        view.meshes = meshes.data();
        view.mesh_count = uint32_t(meshes.size());
        view.indices = indices.data();
        view.index_count = uint32_t(indices.size());
        view.visible = visible.data();
        view.visible_count = uint32_t(visible.size());
        view.instances = instances.data();
        view.instance_count = uint32_t(instances.size());

        TerrainFrame frame{};
        ASSERT_TRUE(runFrame(view, frame));
        EXPECT_EQ(frame.Draws->Layers[Translucent].Batches.size(), 2u);
        EXPECT_FALSE(frame.PersistentIndirect[Translucent]);

        // Subsequent frames with identical camera and versions must hit Layer 2 cache and promote the indirect buffer.
        view.mesh_count = 0;
        view.index_count = 0;
        ++view.output_sequence;
        ASSERT_TRUE(runFrame(view, frame));
        EXPECT_FALSE(frame.PersistentIndirect[Translucent]);

        ++view.output_sequence;
        ASSERT_TRUE(runFrame(view, frame));
        EXPECT_TRUE(frame.PersistentIndirect[Translucent]);
        EXPECT_TRUE(frame.UploadIndirect[Translucent]);

        ++view.output_sequence;
        ASSERT_TRUE(runFrame(view, frame));
        EXPECT_TRUE(frame.PersistentIndirect[Translucent]);
        EXPECT_FALSE(frame.UploadIndirect[Translucent]);

        // Changing the camera invalidates the reordered Layer 2 cache cleanly.
        view.camera_block[0] = 1;
        ++view.output_sequence;
        ASSERT_TRUE(runFrame(view, frame));
        EXPECT_FALSE(frame.PersistentIndirect[Translucent]);
    });
}

TEST(TerrainResidencyCache, SinglePageTranslucentRelocatesWithoutPageSplits) {
    std::ifstream file(LUCIORA_SHADER_PACK_PATH, std::ios::binary | std::ios::ate);
    ASSERT_TRUE(file.is_open());
    const auto packSize = size_t(file.tellg());
    file.seekg(0);
    radray::vector<radray::byte> packBytes(packSize);
    ASSERT_TRUE(file.read(reinterpret_cast<char*>(packBytes.data()), std::streamsize(packSize)));
    auto fakeDevice = radray::make_shared<TerrainFakeDevice>();
    radray::DeviceContext context{fakeDevice, &fakeDevice->Queue};
    radray::unique_ptr<MeshPassResources> resources;
    auto source = radray::make_shared<SrpPackSource>();
    ASSERT_TRUE(ReadSrpShaderPack(packBytes, source->Pack));
    SrpShaderLibrary library(context);
    ASSERT_TRUE(library.LoadDefaults(source));
    const auto* terrain = library.Builtin("luciora:terrain");
    ASSERT_NE(terrain, nullptr);
    ASSERT_TRUE(MeshPassResources::Create(context.GetDevice(), library, *terrain, resources));

    TerrainPoolConfig config{};
    config.SolidVertexPageCapacity = 4;
    config.TranslucentVertexPageCapacity = 4;
    config.TranslucentVertexMaxPageCapacity = 32;
    config.TranslucentIndexPageCapacity = 6;
    config.TranslucentIndexMaxPageCapacity = 48;
    radray::unique_ptr<TerrainResidency> residencyOwner;
    ASSERT_TRUE(TerrainResidency::Create(context, residencyOwner, config));
    auto& residency = *residencyOwner;
    auto scheduler = radray::FrameScheduler::Create(context, radray::make_unique<radray::test::CallbackPipeline>(), 2).Unwrap();

    radray::array<radray::byte, 112> quadVertices{};
    lc_terrain_mesh_layout meshLayout{};
    meshLayout.group_quad_counts[6] = 1;
    meshLayout.flags = LC_TERRAIN_LAYOUT_FINITE_BOUNDS;
    meshLayout.maximum[0] = meshLayout.maximum[1] = meshLayout.maximum[2] = 1.0f;
    const radray::array<uint32_t, 6> quadIdx{0, 1, 2, 2, 3, 0};

    const radray::array instances{lc_instance{{0, 0, 0}, 0}, lc_instance{{16, 0, 0}, 0}, lc_instance{{32, 0, 0}, 0}};
    lc_terrain_view_desc view{};
    view.struct_size = sizeof(view);
    view.epoch = 1;
    for (int i = 0; i < 16; i += 5) view.projection[i] = view.view[i] = 1.0f;

    // Frame 1: allocate mesh 1 filling the initial 4-vertex / 6-index single pages.
    lc_mesh_update firstMesh{1, quadVertices.data(), 4, LC_MATERIAL_TRANSLUCENT, &meshLayout};
    lc_index_update firstIdx{1, quadIdx.data(), 6, 0};
    lc_visible_item firstVis{1, UINT32_MAX, 1, 0, 1};
    view.output_sequence = 1;
    view.meshes = &firstMesh;
    view.mesh_count = 1;
    view.indices = &firstIdx;
    view.index_count = 1;
    view.visible = &firstVis;
    view.visible_count = 1;
    view.instances = instances.data();
    view.instance_count = 1;
    view.visible_version = view.origins_version = view.instances_version = 1;

    radray::IntrusivePtr<radray::GpuBuffer> origVBuf;
    radray::IntrusivePtr<radray::GpuBuffer> origIBuf;
    {
        auto& slot = scheduler->BeginFrame();
        residency.BeginSlotViews({&view, 1}, slot);
        std::pmr::vector<GeometryUpload> geometry(&slot.GetMemoryResource());
        TerrainFrame frame{};
        ASSERT_TRUE(residency.PrepareFrame(view, *resources, {slot, geometry, residency.View(0), true}, frame));
        ASSERT_EQ(frame.Draws->Layers[Translucent].Batches.size(), 1u);
        ASSERT_EQ(geometry.size(), 1u);
        ASSERT_EQ(geometry[0].Destinations.size(), 2u);
        for (const auto& dest : geometry[0].Destinations) {
            if (dest.Ranges[0].Size == 112u) origVBuf = dest.Buffer;
            if (dest.Ranges[0].Size == 24u) origIBuf = dest.Buffer;
        }
        ASSERT_TRUE(origVBuf && origIBuf);
        EXPECT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
    }

    // Frame 2: upload 2 more translucent meshes, triggering chained single-page growth (4 -> 8 -> 16 verts, 6 -> 12 -> 24 indices).
    const radray::array moreMeshes{
        lc_mesh_update{2, quadVertices.data(), 4, LC_MATERIAL_TRANSLUCENT, &meshLayout},
        lc_mesh_update{3, quadVertices.data(), 4, LC_MATERIAL_TRANSLUCENT, &meshLayout},
    };
    const radray::array moreIdxs{
        lc_index_update{2, quadIdx.data(), 6, 0},
        lc_index_update{3, quadIdx.data(), 6, 0},
    };
    const radray::array allVis{
        lc_visible_item{1, UINT32_MAX, 1, 0, 1},
        lc_visible_item{2, UINT32_MAX, 2, 1, 1},
        lc_visible_item{3, UINT32_MAX, 3, 2, 1},
    };
    view.output_sequence = 2;
    view.meshes = moreMeshes.data();
    view.mesh_count = uint32_t(moreMeshes.size());
    view.indices = moreIdxs.data();
    view.index_count = uint32_t(moreIdxs.size());
    view.visible = allVis.data();
    view.visible_count = uint32_t(allVis.size());
    view.instance_count = uint32_t(instances.size());
    view.visible_version = view.origins_version = view.instances_version = 2;
    {
        auto& slot = scheduler->BeginFrame();
        residency.BeginSlotViews({&view, 1}, slot);
        std::pmr::vector<GeometryUpload> geometry(&slot.GetMemoryResource());
        TerrainFrame frame{};
        ASSERT_TRUE(residency.PrepareFrame(view, *resources, {slot, geometry, residency.View(0), true}, frame));
        EXPECT_EQ(frame.Draws->Layers[Translucent].Batches.size(), 1u);
        EXPECT_EQ(frame.Draws->Layers[Translucent].IndexedArguments.size(), 3u);

        // Expect the two relocation copies before the packed upload, copying from original buffers and writing to the final grown buffers.
        ASSERT_GE(geometry.size(), 3u);
        EXPECT_EQ(geometry[0].CopySource, origVBuf);
        EXPECT_EQ(geometry[0].CopyBytes, 112u);
        EXPECT_EQ(geometry[1].CopySource, origIBuf);
        EXPECT_EQ(geometry[1].CopyBytes, 24u);
        const auto finalVBuf = geometry[0].Target;
        const auto finalIBuf = geometry[1].Target;
        ASSERT_TRUE(finalVBuf && finalIBuf);
        EXPECT_NE(finalVBuf, origVBuf);
        EXPECT_NE(finalIBuf, origIBuf);
        EXPECT_EQ(frame.Draws->Layers[Translucent].Batches[0].VertexBuffer, finalVBuf);
        EXPECT_EQ(frame.Draws->Layers[Translucent].Batches[0].IndexBuffer, finalIBuf);
        for (size_t i = 2; i < geometry.size(); ++i) {
            EXPECT_FALSE(geometry[i].CopySource);
            if (!geometry[i].Destinations.empty()) {
                for (const auto& dest : geometry[i].Destinations) {
                    EXPECT_TRUE(dest.Buffer == finalVBuf || dest.Buffer == finalIBuf);
                }
            } else {
                EXPECT_TRUE(geometry[i].Target == finalVBuf || geometry[i].Target == finalIBuf);
            }
        }
        EXPECT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
    }
}

TEST(GeometryPools, PagedMostFilledAndTrimAndElasticOverflowWorkAsExpected) {
    radray::test::FakeDevice device;
    device.EnableHostBuffers = true;
    radray::unique_ptr<PagedGeometryPool> paged;
    ASSERT_TRUE(PagedGeometryPool::Create(
        device,
        {
            .Stride = 28u,
            .InitialPageCapacity = 8u,
            .MaxPageCapacity = 16u,
            .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
            .DebugNamePrefix = "TestPaged",
        },
        paged));
    auto p0 = paged->AllocateMostFilled(4u);
    auto p1 = paged->AllocateMostFilled(8u);
    ASSERT_TRUE(p0 && p1);
    EXPECT_EQ(p0->GetPageIndex(), 0u);
    EXPECT_EQ(p1->GetPageIndex(), 1u);
    EXPECT_EQ(paged->GetPageCapacityElements(1u), 16u);
    // Page 0 has 4 free, page 1 has 8 free -> MostFilled picks page 0 for 4 elements.
    auto p2 = paged->AllocateMostFilled(4u);
    ASSERT_TRUE(p2);
    EXPECT_EQ(p2->GetPageIndex(), 0u);
    p0.reset();
    p2.reset();
    paged->TrimEmptyPages();
    EXPECT_EQ(paged->GetPageCount(), 1u);
    EXPECT_EQ(paged->GetPageCapacityElements(0u), 0u);
    p1.reset();
    paged->TrimEmptyPages();
    EXPECT_EQ(paged->GetPageCount(), 0u);
    EXPECT_EQ(paged->GetPageSlots(), 0u);

    radray::unique_ptr<ElasticGeometryPool> elastic;
    ASSERT_TRUE(ElasticGeometryPool::Create(
        device,
        {
            .Stride = 16u,
            .InitialPageCapacity = 4u,
            .MaxPageCapacity = 16u,
            .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
            .DebugNamePrefix = "TestElastic",
        },
        elastic));
    std::optional<GeometryRelocation> reloc;
    auto e0 = elastic->Allocate(4u, reloc);
    ASSERT_TRUE(e0 && !reloc);
    const auto orig = e0->GetGpuBuffer();
    // Chained single-page growth (4 -> 8 -> 16) preserves original Source and CopyBytes.
    auto e1 = elastic->Allocate(4u, reloc);
    auto e2 = elastic->Allocate(4u, reloc);
    ASSERT_TRUE(e1 && e2 && reloc);
    EXPECT_EQ(elastic->GetPageCount(), 1u);
    EXPECT_EQ(reloc->Source, orig);
    EXPECT_EQ(reloc->CopyBytes, 4u * 16u);
    EXPECT_EQ(e0->GetGpuBuffer(), reloc->Destination);
    // Exceeding MaxPageCapacity overflows to a secondary page without failing.
    reloc.reset();
    auto e3 = elastic->Allocate(8u, reloc);
    ASSERT_TRUE(e3 && !reloc);
    EXPECT_EQ(e3->GetPageIndex(), 1u);
    EXPECT_EQ(elastic->GetPageCount(), 2u);
}

class GeometryRelocationGpuTest : public testing::TestWithParam<radray::gpu::GpuBackend> {};

TEST_P(GeometryRelocationGpuTest, SinglePageGrowHoleWriteAndShrinkPreserveBytes) {
    auto env = radray::Environment::Create(GetParam(), true).Release();
    ASSERT_TRUE(env);
    auto device = radray::DeviceContext::Create(*env).Release();
    ASSERT_TRUE(device);

    radray::unique_ptr<ElasticGeometryPool> pool;
    ASSERT_TRUE(ElasticGeometryPool::Create(
        device->GetDevice(),
        {
            .Stride = 16u,
            .InitialPageCapacity = 8u,
            .MaxPageCapacity = 32u,
            .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
            .DebugNamePrefix = "RelocTest",
        },
        pool));

    class RelocPipeline final : public radray::RenderGraphFramePipeline {
    public:
        explicit RelocPipeline(radray::DeviceContext& dev)
            : RenderGraphFramePipeline(dev, 1), Readbacks(dev.GetDevice()) {}
        radray::AsyncReadbackQueue Readbacks;
        radray::vector<GeometryUpload> Uploads;
        radray::IntrusivePtr<radray::GpuBuffer> ReadbackTarget;
        uint64_t ReadbackBytes{};
        uint64_t ReadbackId{};

    private:
        void Wait(radray::FrameSlot& slot) noexcept override { slot.GetQueue().Wait(); }
        void ExtractFrameData(radray::FrameSlot&) noexcept override {}
        void SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot&) noexcept override {
            for (auto& upload : Uploads) ImportGeometryUpload(upload, graph);
            Uploads.clear();
            if (ReadbackTarget && ReadbackBytes) {
                const auto handle = graph.ImportPersistentOwned(ReadbackTarget);
                EXPECT_TRUE(Readbacks.EnqueueBuffer(graph, ReadbackId, handle, 0, ReadbackBytes));
            }
        }
    };

    auto owner = radray::make_unique<RelocPipeline>(*device);
    auto& pipeline = *owner;
    auto scheduler = radray::FrameScheduler::Create(*device, std::move(owner), 1).Release();
    ASSERT_TRUE(scheduler);

    radray::array<radray::byte, 64> fillA{}, fillB{}, fillC{}, fillD{};
    fillA.fill(radray::byte{0xAA});
    fillB.fill(radray::byte{0xBB});
    fillC.fill(radray::byte{0xCC});
    fillD.fill(radray::byte{0xDD});

    // Frame 1: fill the 128-byte initial page with A [0..64) and B [64..128).
    std::optional<GeometryRelocation> reloc;
    auto allocA = pool->Allocate(4, reloc).value();
    auto allocB = pool->Allocate(4, reloc).value();
    ASSERT_FALSE(reloc.has_value());
    ASSERT_EQ(allocA.GetByteOffset(), 0u);
    ASSERT_EQ(allocB.GetByteOffset(), 64u);
    pipeline.Uploads.push_back({allocA.GetGpuBuffer(), 0, radray::RDGUploadSource::BorrowedBytes(fillA)});
    pipeline.Uploads.push_back({allocB.GetGpuBuffer(), 64, radray::RDGUploadSource::BorrowedBytes(fillB)});
    ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
    scheduler->WaitIdle();

    // Frame 2: free A (creating a hole at [0..64)), allocate C into the hole, then allocate D triggering 128 -> 256 relocation.
    allocA = {};
    auto allocC = pool->Allocate(4, reloc).value();
    ASSERT_FALSE(reloc.has_value());
    ASSERT_EQ(allocC.GetByteOffset(), 0u);
    auto allocD = pool->Allocate(4, reloc).value();
    ASSERT_TRUE(reloc.has_value());
    ASSERT_EQ(reloc->CopyBytes, 128u);
    ASSERT_EQ(allocD.GetByteOffset(), 128u);
    EXPECT_EQ(pool->GetPageCount(), 1u);

    const auto grownBuf = reloc->Destination;
    {
        auto& slot = scheduler->BeginFrame();
        slot.Emplace<radray::IntrusivePtr<radray::GpuBuffer>>(reloc->Source);
    }
    pipeline.Uploads.push_back({.Target = grownBuf, .CopySource = reloc->Source, .CopyBytes = reloc->CopyBytes});
    pipeline.Uploads.push_back({grownBuf, 0, radray::RDGUploadSource::BorrowedBytes(fillC)});
    pipeline.Uploads.push_back({grownBuf, 128, radray::RDGUploadSource::BorrowedBytes(fillD)});
    pipeline.ReadbackTarget = grownBuf;
    pipeline.ReadbackBytes = 192;
    pipeline.ReadbackId = 1;
    ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
    pipeline.Readbacks.MarkSubmitted(1);
    scheduler->WaitIdle();

    radray::array<radray::byte, 192> grownReadback{};
    radray::ReadbackResultInfo info{};
    ASSERT_EQ(pipeline.Readbacks.Poll(1, 1, info, grownReadback.data(), grownReadback.size()), radray::ReadbackStatus::Ready);
    EXPECT_EQ(std::memcmp(grownReadback.data() + 0, fillC.data(), 64), 0);
    EXPECT_EQ(std::memcmp(grownReadback.data() + 64, fillB.data(), 64), 0);
    EXPECT_EQ(std::memcmp(grownReadback.data() + 128, fillD.data(), 64), 0);

    // Frame 3: free B and D so live extent is 64 <= 256/4, then shrink back to 128 bytes and verify C survives.
    allocB = {};
    allocD = {};
    reloc.reset();
    ASSERT_TRUE(pool->TryShrinkSinglePage(reloc));
    ASSERT_TRUE(reloc.has_value());
    ASSERT_EQ(reloc->CopyBytes, 64u);
    const auto shrunkBuf = reloc->Destination;
    {
        auto& slot = scheduler->BeginFrame();
        slot.Emplace<radray::IntrusivePtr<radray::GpuBuffer>>(reloc->Source);
    }
    pipeline.Uploads.push_back({.Target = shrunkBuf, .CopySource = reloc->Source, .CopyBytes = reloc->CopyBytes});
    pipeline.ReadbackTarget = shrunkBuf;
    pipeline.ReadbackBytes = 64;
    pipeline.ReadbackId = 2;
    ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
    pipeline.Readbacks.MarkSubmitted(2);
    scheduler->WaitIdle();

    radray::array<radray::byte, 64> shrunkReadback{};
    ASSERT_EQ(pipeline.Readbacks.Poll(2, 2, info, shrunkReadback.data(), shrunkReadback.size()), radray::ReadbackStatus::Ready);
    EXPECT_EQ(std::memcmp(shrunkReadback.data(), fillC.data(), 64), 0);
}

#ifdef RADRAY_ENABLE_D3D12
INSTANTIATE_TEST_SUITE_P(Windows, GeometryRelocationGpuTest, testing::Values(radray::gpu::GpuBackend::D3D12));
#endif
INSTANTIATE_TEST_SUITE_P(Vulkan, GeometryRelocationGpuTest, testing::Values(radray::gpu::GpuBackend::Vulkan));
}  // namespace
}  // namespace luciora

int main(int argc, char** argv) {
#ifdef RADRAY_ENABLE_PROFILER
    tracy::StartupProfiler();
#endif
    testing::InitGoogleTest(&argc, argv);
    const int result = RUN_ALL_TESTS();
#ifdef RADRAY_ENABLE_PROFILER
    tracy::ShutdownProfiler();
#endif
    return result;
}
