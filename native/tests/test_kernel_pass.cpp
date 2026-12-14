#include <luciora/pipeline/kernel_pass.h>
#include <Eigen/Core>
#include <Eigen/Geometry>
#include <luciora/pipeline/urp_ripples.h>
#include <luciora/pipeline/urp_atmosphere.h>
#include <luciora/pipeline/urp_clusters.h>
#include <luciora/pipeline/urp_exposure.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <luciora/pipeline/urp_visibility.h>
#include <luciora/graph/world_view_globals.h>

#include <gtest/gtest.h>
#include <radray/file.h>
#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/readback_queue.h>
#include <radray/runtime/render_graph_pipeline.h>
#include <luciora/graph/resource_uploads.h>

namespace {
class KernelPipeline final : public radray::RenderGraphFramePipeline {
public:
    KernelPipeline(radray::DeviceContext& device, luciora::SrpShaderLibrary& shaders)
        : RenderGraphFramePipeline(device, 1), Shaders(shaders), Readbacks(device.GetDevice()) {}
    luciora::SrpShaderLibrary& Shaders;
    radray::AsyncReadbackQueue Readbacks;
    static constexpr uint32_t kCount = 1025;
    static constexpr radray::array<lc_world_light, 5> kBoundsLamps{{
        {{0, 0, 0}, 16, 0xffffff, 1, 0, 0},
        {{-6, .5f, -8}, 1.73f, 0xffffff, 1, 0, 0},
        {{0, 0, 2}, 1, 0xffffff, 1, 0, 0},
        {{0, 0, -1024}, 280, 0xffffff, 1, 0, 0},
        {{1, -1, .5f}, 2, 0xffffff, 1, 0, 0},
    }};
    static constexpr uint32_t kVisibilityFloats = 516 + 6 * 5 * 8 + 8;
    static constexpr uint32_t kCloudSize = 64;
    static constexpr uint32_t kProbeSize = 160;
    luciora::PerViewUniforms ProbeView{};
    radray::array<luciora::PerViewUniforms, 2> CloudViews{};
    radray::array<lc_world_light, kCount> Lamps{};
    luciora::PerViewUniforms View{};
    lc_world_volume Field{};
    radray::array<lc_water_section, 3> Water{};
    radray::array<uint32_t, 269 + 76 + 2 * 4096 + 18> Geometry{};
    radray::array<radray::array<luciora::UrpRipples::Patch, 2>, 3> Ripples{};

private:
    void RecordPlanes(radray::RDGBuilder& graph, const luciora::MaterialArchetype& material, radray::FrameSlot& slot) {
        using luciora::KernelPass;
        using radray::gpu::TextureFormat;
        using radray::gpu::TextureUse;
        const auto* fill = material.Find("test:plane_depth", 0);
        const auto* reduce = material.Find("test:hi_z", 0);
        const auto* rays = material.Find("test:plane_hits", 0);
        ASSERT_TRUE(fill && reduce && rays);
        constexpr uint32_t kWidth = 257, kHeight = 161;
        auto& view = *slot.Emplace<luciora::PerViewUniforms>();
        view.ViewProj[0] = view.ViewProj[5] = view.ViewProj[14] = 1.f;
        view.ViewProj[11] = -1.f;
        view.InvViewProj[0] = view.InvViewProj[5] = view.InvViewProj[11] = 1.f;
        view.InvViewProj[14] = -1.f;
        view.ViewportRect[0] = float(kWidth);
        view.ViewportRect[1] = float(kHeight);
        view.ViewportRect[2] = 1.f / kWidth;
        view.ViewportRect[3] = 1.f / kHeight;
        const auto plane = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = kWidth, .Height = kHeight,
            .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::D32_FLOAT, .Usage = TextureUse::Resource | TextureUse::DepthStencilWrite});
        const KernelPass::Binding globals{.Name = "PerView", .Buffer = luciora::FrameConstantBuffer(graph, std::as_bytes(std::span{&view, 1}))};
        const KernelPass::Target z{plane, radray::gpu::LoadAction::Clear};
        auto draw = KernelPass::Create(Shaders, *fill, 0, {&globals, 1});
        ASSERT_TRUE(draw && std::move(*draw).AddFullscreenRaster(graph, "Test.PlaneDepth", {0, 0, kWidth, kHeight}, {}, &z));
        const auto hierarchy = luciora::UrpVisibility::ReduceDepth(Shaders, *reduce, graph, plane);
        ASSERT_TRUE(hierarchy.IsValid());
        const auto output = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 512, .Height = 8,
            .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::RGBA32_FLOAT, .Usage = TextureUse::UnorderedAccess | TextureUse::CopySource});
        const radray::array inputs{
            globals, KernelPass::Binding{.Name = "Pyramid", .Texture = hierarchy}, KernelPass::Binding{.Name = "Errors", .Texture = output}};
        auto trace = KernelPass::Create(Shaders, *rays, 0, inputs);
        ASSERT_TRUE(trace && std::move(*trace).AddCompute(graph, "Test.PlaneHits", {8, 8, 1}));
        ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 35, output));
    }

    void RecordAtmosphere(radray::RDGBuilder& graph, const luciora::MaterialArchetype& material, radray::FrameSlot& slot) {
        using luciora::KernelPass;
        using radray::gpu::TextureUse;
        const auto* columns = material.Find("luciora:transmittance", 0);
        const auto* multiple = material.Find("luciora:multi_scattering", 0);
        ASSERT_TRUE(columns && multiple);
        const auto lut = [&](uint32_t width, uint32_t height) {
            return graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = width, .Height = height,
                .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = radray::gpu::TextureFormat::RGBA16_FLOAT,
                .Usage = TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource});
        };
        const auto densities = lut(256, 64);
        const KernelPass::Binding target{.Name = "Result", .Texture = densities};
        auto integrate = KernelPass::Create(Shaders, *columns, 0, {&target, 1});
        ASSERT_TRUE(integrate && std::move(*integrate).AddCompute(graph, "Test.Transmittance", {32, 8, 1}));
        auto* linear = luciora::GetTextureSampler(slot.GetDevice(), 28, {0, 1, 1000.f, 1});
        for (uint32_t i = 0; i < 2; ++i) {
            const auto result = lut(32, 32);
            auto& view = *slot.Emplace<luciora::PerViewUniforms>();
            view.Camera.rainfall = float(i);
            const auto perView = luciora::FrameConstantBuffer(graph, std::as_bytes(std::span{&view, 1}));
            const radray::array bindings{KernelPass::Binding{.Name = "PerView", .Buffer = perView},
                                         KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = linear},
                                         KernelPass::Binding{.Name = "TransmittanceLUT", .Texture = densities},
                                         KernelPass::Binding{.Name = "Result", .Texture = result}};
            auto scatter = KernelPass::Create(Shaders, *multiple, 0, bindings);
            ASSERT_TRUE(scatter && std::move(*scatter).AddCompute(graph, "Test.MultipleScattering", {32, 32, 1}));
            ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 37 + i, result));
        }
    }

    void RecordProbe(radray::RDGBuilder& graph, const luciora::MaterialArchetype& material, radray::gpu::Device& device) {
        using luciora::KernelPass;
        using radray::gpu::TextureUse;
        const auto* fill = material.Find("test:probe_pattern", 0);
        const auto* prefilter = material.Find("luciora:prefilter_sky", 0);
        ASSERT_TRUE(fill && prefilter);
        constexpr auto kLevels = luciora::UrpAtmosphere::kProbeLevels;
        const auto disk = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = kProbeSize, .Height = kProbeSize,
            .DepthOrArraySize = 1, .MipLevels = kLevels, .SampleCount = 1, .Format = radray::gpu::TextureFormat::RGBA16_FLOAT,
            .Usage = TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource});
        const KernelPass::Binding pattern{.Name = "Sky", .Texture = disk,
            .View = {.Dim = radray::gpu::TextureDimension::Dim2D, .Range = {0, 1, 0, 1, radray::gpu::TextureAspect::Color}}};
        auto draw = KernelPass::Create(Shaders, *fill, 0, {&pattern, 1});
        ASSERT_TRUE(draw && std::move(*draw).AddCompute(graph, "Test.ProbePattern", {kProbeSize / 8, kProbeSize / 8, 1}));
        ProbeView.Lighting.Ambient[1] = ProbeView.Lighting.Bounce[1] = .75f;
        ProbeView.Lighting.Ambient[2] = 1.f;
        const auto view = luciora::FrameConstantBuffer(graph, std::as_bytes(std::span{&ProbeView, 1}));
        auto* linear = luciora::GetTextureSampler(device, 28, {0, 1, 1000.f, 1});
        ASSERT_TRUE(luciora::UrpAtmosphere::Prefilter(Shaders, *prefilter, graph, disk, view, linear));
        for (uint32_t mip = 1; mip < kLevels; ++mip)
            ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 29 + mip, disk, mip));
    }

    void RecordClouds(radray::RDGBuilder& graph, const luciora::MaterialArchetype& material, radray::gpu::Device& device) {
        using luciora::KernelPass;
        using radray::gpu::TextureFormat;
        using radray::gpu::TextureUse;
        const auto* project = material.Find("luciora:cloud_extinction", 0);
        const auto* sample = material.Find("test:cloud_visibility", 0);
        ASSERT_TRUE(project && sample);
        const auto image = [&](TextureFormat format) {
            return graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = kCloudSize, .Height = kCloudSize, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = format, .Usage = TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource});
        };
        for (uint32_t i = 0; i < CloudViews.size(); ++i) {
            auto& view = CloudViews[i];
            // Step by one texel across the period seam near the world border.
            view.Camera.camera_block[0] = 915 * 32768 - 4 + 4 * int(i);
            view.Camera.camera_block[1] = 80;
            view.Camera.camera_block[2] = -914 * 32768;
            view.Camera.flags = LC_WORLD_VIEW_CLOUDS;
            view.Camera.environment = LC_WORLD_ENV_SURFACE;
            view.Camera.seconds = 8;
            view.Lighting.Direction[1] = 1;
            view.Lighting.Key[3] = .35f;
            const auto optical = image(TextureFormat::RGBA16_FLOAT);
            const auto visibility = image(TextureFormat::RGBA32_FLOAT);
            const KernelPass::Binding globals{.Name = "PerView", .Buffer = luciora::FrameConstantBuffer(graph, std::as_bytes(std::span{&view, 1}))};
            const radray::array layers{globals, KernelPass::Binding{.Name = "Result", .Texture = optical}};
            auto field = KernelPass::Create(Shaders, *project, 0, layers);
            ASSERT_TRUE(field && std::move(*field).AddCompute(graph, "Test.CloudExtinction", {kCloudSize / 8, kCloudSize / 8, 1}));
            const radray::array inputs{globals, KernelPass::Binding{.Name = "Result", .Texture = visibility},
                                        KernelPass::Binding{.Name = "UrpCloudExtinction", .Texture = optical},
                                        KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = luciora::GetTextureSampler(device, 28, {0, 1, 0.f, 1})}};
            auto lighting = KernelPass::Create(Shaders, *sample, 0, inputs);
            ASSERT_TRUE(lighting && std::move(*lighting).AddCompute(graph, "Test.CloudVisibility", {kCloudSize / 8, kCloudSize / 8, 1}));
            ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 17 + 2 * i, optical));
            ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 18 + 2 * i, visibility));
        }
    }

    void RecordWaves(radray::RDGBuilder& graph, const luciora::MaterialArchetype& material, radray::RDGTextureHandle empty) {
        using radray::gpu::TextureUse;
        constexpr auto kSize = luciora::UrpRipples::kExtent;
        const auto surface = [&]() {
            return graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = kSize, .Height = kSize * 2, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = radray::gpu::TextureFormat::RGBA16_FLOAT, .Usage = TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource});
        };
        auto previous = empty;
        for (uint32_t step = 0; step < 3; ++step) {
            for (uint32_t i = 0; i < 2; ++i) {
                auto& patch = Ripples[step][i];
                patch.X = patch.Z = 12.0625f;
                patch.Motion = step == 0 ? 0xff200000u : 0u;
                patch.Rows.fill(0xffffffu);
                // A single dry block separates two independent pools in the second tile.
                if (i == (step == 2 ? 0u : 1u)) patch.Rows.fill(0xffffffu ^ (1u << (step == 2 ? 12 : 13)));
                if (step == 1) patch.Remap = patch.Mapping(i, 0, 0);
                if (step == 2) patch.Remap = patch.Mapping(1 - i, 1, -2);
            }
            const auto bytes = std::as_bytes(std::span{Ripples[step]});
            const auto sources = graph.CreateDynamicBuffer({.MaxSize = bytes.size(), .Usage = radray::gpu::BufferUse::Resource, .Alignment = 4},
                                                           radray::RDGUploadSource::BorrowedBytes(bytes));
            const uint32_t iterations = step == 1 ? 3 : 1;
            const float dt = step == 0 ? .05f : step == 1 ? .25f
                                                          : 0.f;
            for (uint32_t i = 0; i < iterations; ++i) {
                const auto next = surface();
                ASSERT_TRUE(luciora::UrpRipples::Integrate(Shaders, material, graph, sources, previous, next, 2, dt));
                previous = next;
            }
            ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 14 + step, previous));
        }
    }

    void Wait(radray::FrameSlot& slot) noexcept override { slot.GetQueue().Wait(); }
    void ExtractFrameData(radray::FrameSlot&) noexcept override {}
    void SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot& slot) noexcept override try {
        using luciora::KernelPass;
        using radray::gpu::LoadAction;
        using radray::gpu::TextureFormat;
        using radray::gpu::TextureUse;
        const auto* depth = Shaders.Builtin("test:kernel")->Find("test:depth", 0);
        const auto* mrt = Shaders.Builtin("test:kernel")->Find("test:mrt", 0);
        const auto* compute = Shaders.Builtin("test:kernel")->Find("test:compute", 0);
        ASSERT_TRUE(depth && mrt && compute);
        ASSERT_FALSE(depth->State.Accepts(1));
        ASSERT_FALSE(mrt->State.Accepts(1));
        const radray::Rect area{0, 0, 4, 2};
        const auto texture = [&](TextureFormat format, radray::gpu::TextureUses usage) {
            return graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = area.Width, .Height = area.Height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = format, .Usage = usage});
        };
        KernelPass::Target z{texture(TextureFormat::D32_FLOAT, TextureUse::DepthStencilWrite | TextureUse::DepthStencilRead), LoadAction::Clear};
        auto write = KernelPass::Create(Shaders, *depth, 0, {});
        ASSERT_TRUE(write);
        ASSERT_TRUE(std::move(*write).AddFullscreenRaster(graph, "Test.Depth", area, {}, &z));

        z.Load = LoadAction::Load;
        const radray::array targets{
            KernelPass::Target{texture(TextureFormat::RGBA8_UNORM, TextureUse::RenderTarget | TextureUse::Resource), LoadAction::Clear},
            KernelPass::Target{.Texture = texture(TextureFormat::RGBA16_FLOAT, TextureUse::RenderTarget | TextureUse::Resource),
                               .Load = LoadAction::Clear,
                               .Clear = {{0, 0.25f, 0.125f, 0}}}};
        static constexpr radray::array kValues{128.f / 255.f, 0.25f, 0.375f, 1.f};
        const KernelPass::Binding cb{.Name = "Parameters", .Buffer = luciora::FrameConstantBuffer(graph, std::as_bytes(std::span{kValues}))};
        auto fill = KernelPass::Create(Shaders, *mrt, 0, {&cb, 1});
        ASSERT_TRUE(fill);
        ASSERT_TRUE(std::move(*fill).AddFullscreenRaster(graph, "Test.MRT", area, targets, &z));

        const auto output = texture(TextureFormat::RGBA32_FLOAT, TextureUse::UnorderedAccess | TextureUse::CopySource);
        const radray::array args{
            KernelPass::Binding{.Name = "Surface", .Texture = targets[0].Texture},
            KernelPass::Binding{.Name = "PointClamp", .Sampler = slot.GetDevice().GetOrCreateSampler({}).Get()},
            KernelPass::Binding{.Name = "Color", .Texture = targets[1].Texture},
            KernelPass::Binding{.Name = "Output", .Texture = output}};
        const radray::array offsets{1.f, 2.f, 3.f, 4.f};
        auto dispatch = KernelPass::Create(Shaders, *compute, 0, args, std::as_bytes(std::span{offsets}));
        ASSERT_TRUE(dispatch);
        ASSERT_TRUE(std::move(*dispatch).AddCompute(graph, "Test.Sample", {2, 1, 1}));
        EXPECT_TRUE(Readbacks.EnqueueTexture(graph, 1, output));

        // The center of an odd row straddles two parent texels. The last texel must survive every reduction.
        auto* reduce = Shaders.Builtin("test:kernel")->Find("test:hi_z", 0);
        ASSERT_TRUE(reduce);
        const auto odd = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 13, .Height = 7, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::D32_FLOAT, .Usage = TextureUse::DepthStencilWrite | TextureUse::Resource});
        const KernelPass::Target oddDepth{odd, LoadAction::Clear};
        auto fillOdd = KernelPass::Create(Shaders, *depth, 0, {});
        ASSERT_TRUE(fillOdd && std::move(*fillOdd).AddFullscreenRaster(graph, "Test.DepthOdd", {0, 0, 13, 7}, {}, &oddDepth));
        const auto pyramid = luciora::UrpVisibility::ReduceDepth(Shaders, *reduce, graph, odd);
        ASSERT_TRUE(pyramid.IsValid());
        ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 2, pyramid, 1));
        ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 3, pyramid, 3));

        using radray::gpu::BufferUse;
        // A single open texel in the right half must survive all min reductions.
        const auto* obscurers = Shaders.Builtin("test:kernel")->Find("luciora:occluders", 0);
        const auto* cull = Shaders.Builtin("test:kernel")->Find("luciora:occlusion", 0);
        ASSERT_TRUE(obscurers && cull);
        const auto farthest = luciora::UrpVisibility::ReduceDepth(Shaders, *obscurers, graph, odd, 2);
        ASSERT_TRUE(farthest.IsValid());
        static constexpr int32_t kOrigin = 29999976;
        auto& eye = *slot.Emplace<luciora::PerViewUniforms>();
        eye.Camera.camera_block[0] = kOrigin;
        eye.Camera.camera_block[2] = -kOrigin;
        eye.ViewProj[0] = eye.ViewProj[5] = eye.ViewProj[14] = 1.f;
        eye.ViewProj[11] = -1.f;
        eye.ViewportRect[2] = 1.f / 13.f;
        eye.ViewportRect[3] = 1.f / 7.f;
        const auto camera = luciora::FrameConstantBuffer(graph, std::as_bytes(std::span{&eye, 1}));
        static constexpr radray::array<luciora::UrpVisibility::Candidate, 5> kBoxes{{{{36, 1, 7, -4, 3}, {kOrigin - 13, -8, -kOrigin - 18}},
                                                                                     {{36, 1, 7, -4, 3}, {kOrigin - 3, -8, -kOrigin - 18}},
                                                                                     {{36, 1, 7, -4, 3}, {kOrigin - 8, -8, -kOrigin - 8}},
                                                                                     {{36, 1, 7, -4, 3}, {kOrigin - 8, -8, -kOrigin - 9}},
                                                                                     {{36, 2, 7, -4, 3}, {kOrigin - 13, -8, -kOrigin - 18}}}};
        constexpr auto kDrawBytes = kBoxes.size() * sizeof(radray::gpu::DrawIndexedIndirectArguments);
        const auto arguments = graph.CreateBuffer({.Size = kDrawBytes, .Usage = BufferUse::UnorderedAccess | BufferUse::Indirect | BufferUse::CopySource});
        ASSERT_TRUE(luciora::UrpVisibility::Cull(Shaders, *cull, graph, camera, farthest, kBoxes, .25f, arguments));
        ASSERT_TRUE(Readbacks.EnqueueBuffer(graph, 12, arguments, 0, kDrawBytes));

        const auto layout = luciora::UrpClusters::Layout(96, 96, kCount);
        View.LightCount = kCount;
        View.ViewEffects = luciora::WorldLightingBindings::WorldVolume | luciora::WorldLightingBindings::WaterColumns | luciora::WorldLightingBindings::LightGeometry;
        View.Camera.environment = LC_WORLD_ENV_SURFACE;
        View.Camera.camera_block[0] = -29999985;
        View.Camera.camera_block[1] = 176;
        View.Camera.camera_block[2] = 29999984;
        for (auto& value : View.Camera.camera_fraction) value = .5f;
        View.ClusterWidth = layout.Width;
        View.ClusterHeight = layout.Height;
        View.InvViewProj[14] = -1.f;
        View.InvViewProj[11] = 1.f;
        View.Camera.projection[0] = View.Camera.projection[5] = 1;
        View.Camera.projection[11] = -1;
        View.Camera.view_rotation[0] = View.Camera.view_rotation[5] = View.Camera.view_rotation[10] = 1;
        for (auto& lamp : Lamps) lamp = {{0, 0, -9}, 1.f, 0xffffff, 1, 0, 0};
        Lamps[31].position[2] = 10;
        Lamps[32].position[0] = 19;
        Lamps[33].position[0] = 9;
        Lamps[34].position[2] = .5f;
        const auto globals = luciora::FrameConstantBuffer(graph, std::as_bytes(std::span{&View, 1}));
        const auto lights = graph.CreateDynamicBuffer({.MaxSize = sizeof(Lamps), .Usage = BufferUse::Resource, .Alignment = sizeof(lc_world_light)},
                                                      radray::RDGUploadSource::BorrowedBytes(std::as_bytes(std::span{Lamps})));
        const auto grid = graph.CreateBuffer({.Size = layout.Bytes, .Usage = BufferUse::UnorderedAccess | BufferUse::CopySource});
        ASSERT_TRUE(luciora::UrpClusters::Build(Shaders, *Shaders.Builtin("test:kernel"), graph, globals, lights, grid, kCount, layout.Bytes));
        ASSERT_TRUE(Readbacks.EnqueueBuffer(graph, 4, grid, 0, layout.Bytes));
        auto& submerged = *slot.Emplace<luciora::PerViewUniforms>();
        submerged = View;
        submerged.ViewEffects |= luciora::WorldLightingBindings::WaterBed;
        const auto bedGlobals = luciora::FrameConstantBuffer(graph, std::as_bytes(std::span{&submerged, 1}));
        const auto bedGrid = graph.CreateBuffer({.Size = layout.Bytes, .Usage = BufferUse::UnorderedAccess | BufferUse::CopySource});
        ASSERT_TRUE(luciora::UrpClusters::Build(Shaders, *Shaders.Builtin("test:kernel"), graph, bedGlobals, lights, bedGrid, kCount, layout.Bytes));
        ASSERT_TRUE(Readbacks.EnqueueBuffer(graph, 28, bedGrid, 0, layout.Bytes));

        // More than two workgroup widths and an asymmetric projection.
        // The sphere centred at the eye spans every tile, but in slice
        // eleven it cannot reach the rightmost column.
        constexpr uint32_t kBoundsCount = uint32_t(kBoundsLamps.size());
        const auto wide = luciora::UrpClusters::Layout(17 * 32, 13 * 32, kBoundsCount);
        auto& oblique = *slot.Emplace<luciora::PerViewUniforms>();
        oblique = View;
        oblique.LightCount = kBoundsCount;
        oblique.ClusterWidth = wide.Width;
        oblique.ClusterHeight = wide.Height;
        oblique.Camera.projection[5] = -1.21f;
        oblique.Camera.projection[8] = .17f;
        oblique.Camera.projection[9] = .09f;
        const auto wideView = luciora::FrameConstantBuffer(graph, std::as_bytes(std::span{&oblique, 1}));
        const auto emitters = graph.CreateDynamicBuffer({.MaxSize = sizeof(kBoundsLamps), .Usage = BufferUse::Resource, .Alignment = sizeof(lc_world_light)},
                                                        radray::RDGUploadSource::BorrowedBytes(std::as_bytes(std::span{kBoundsLamps})));
        const auto cells = graph.CreateBuffer({.Size = wide.Bytes, .Usage = BufferUse::UnorderedAccess | BufferUse::CopySource});
        ASSERT_TRUE(luciora::UrpClusters::Build(Shaders, *Shaders.Builtin("test:kernel"), graph, wideView, emitters, cells, kBoundsCount, wide.Bytes));
        ASSERT_TRUE(Readbacks.EnqueueBuffer(graph, 29, cells, 0, wide.Bytes));

        // A constant source and extinction field has a closed-form solution at every slice.
        const auto* field = Shaders.Builtin("test:kernel")->Find("test:froxel", 0);
        const auto* scan = Shaders.Builtin("test:kernel")->Find("test:fog_scan", 0);
        ASSERT_TRUE(field && scan);
        const auto volume = radray::GpuTexture::Create(slot.GetDevice(), {.Dim = radray::gpu::TextureDimension::Dim3D,
                                                                          .Width = 160,
                                                                          .Height = 90,
                                                                          .ArrayLayers = 64,
                                                                          .Format = TextureFormat::RGBA16_FLOAT,
                                                                          .Usage = TextureUse::Resource | TextureUse::UnorderedAccess})
                                .Release();
        ASSERT_TRUE(volume);
        const auto source = graph.ImportPersistentOwned(volume);
        const radray::RDGTextureViewDescriptor view3D{.Dim = radray::gpu::TextureDimension::Dim3D};
        const KernelPass::Binding target3D{.Name = "Field", .Texture = source, .View = view3D};
        auto inject = KernelPass::Create(Shaders, *field, 0, {&target3D, 1});
        ASSERT_TRUE(inject && std::move(*inject).AddCompute(graph, "Test.ConstantFog", {20, 23, 16}));
        const auto flat = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 35, .Height = 17, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::RGBA32_FLOAT, .Usage = TextureUse::RenderTarget | TextureUse::Resource});
        graph.AddClearColor(flat, {{4, 4, 4, .7f}});
        const auto meter = [&]() {
            return graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 1, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::R32_FLOAT, .Usage = TextureUse::Resource | TextureUse::CopySource | TextureUse::UnorderedAccess});
        };
        const auto bright = meter();
        const auto dark = meter();
        const auto adapted = meter();
        const auto* material = Shaders.Builtin("test:kernel");
        ASSERT_TRUE(luciora::UrpExposure::Build(Shaders, *material, graph, flat, targets[1].Texture, bright, .016f, true));
        const auto dim = texture(TextureFormat::RGBA16_FLOAT, TextureUse::RenderTarget | TextureUse::Resource);
        graph.AddClearColor(dim, {{.001f, .001f, .001f, 0}});
        ASSERT_TRUE(luciora::UrpExposure::Build(Shaders, *material, graph, dim, bright, dark, 1.45f, false));
        ASSERT_TRUE(luciora::UrpExposure::Build(Shaders, *material, graph, flat, dark, adapted, .32f, false));
        ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 6, bright));
        ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 7, dark));
        ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 8, adapted));

        const auto* bloom = material->Find("test:bloom", 0);
        ASSERT_TRUE(bloom);
        const radray::array bloomArgs{KernelPass::Binding{.Name = "Radiance", .Texture = flat},
                                      KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = slot.GetDevice().GetOrCreateSampler({}).Get()}};
        struct Filter {
            float Width, Height, Weight;
            uint32_t Stage;
        };
        const Filter mix{.25f, .5f, .4f, 2};
        auto scatter = KernelPass::Create(Shaders, *bloom, 0, bloomArgs, std::as_bytes(std::span{&mix, 1}));
        const KernelPass::Target lens{.Texture = texture(TextureFormat::RGBA32_FLOAT, TextureUse::RenderTarget | TextureUse::CopySource),
                                      .Load = LoadAction::Clear,
                                      .Clear = {{4, 4, 4, .7f}}};
        ASSERT_TRUE(scatter && std::move(*scatter).AddFullscreenRaster(graph, "Test.Lens", area, {&lens, 1}));
        ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 9, lens.Texture));

        // Exercise every stored half-level, coat, sheen, transmission, occlusion
        // and animation code through an actual unblended half-float attachment.
        const auto* channels = material->Find("test:channels", 0);
        const auto* unpack = material->Find("test:unpack_channels", 0);
        ASSERT_TRUE(channels && unpack);
        const auto channelTexture = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 256, .Height = 224, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::RGBA16_FLOAT, .Usage = TextureUse::RenderTarget | TextureUse::Resource});
        const auto normals = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 256, .Height = 224,
            .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::RGBA8_UNORM, .Usage = TextureUse::RenderTarget | TextureUse::Resource});
        const radray::array surfaces{KernelPass::Target{.Texture = channelTexture, .Load = LoadAction::DontCare},
                                     KernelPass::Target{.Texture = normals, .Load = LoadAction::DontCare}};
        auto packSurface = KernelPass::Create(Shaders, *channels, 0, {});
        ASSERT_TRUE(packSurface && std::move(*packSurface).AddFullscreenRaster(graph, "Test.Channels", {0, 0, 256, 224}, surfaces));
        const auto errors = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 256, .Height = 224, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::R32_FLOAT, .Usage = TextureUse::UnorderedAccess | TextureUse::CopySource});
        const radray::array channelArgs{KernelPass::Binding{.Name = "PackedSurface", .Texture = channelTexture},
                                        KernelPass::Binding{.Name = "Normals", .Texture = normals},
                                        KernelPass::Binding{.Name = "Error", .Texture = errors}};
        auto unpackSurface = KernelPass::Create(Shaders, *unpack, 0, channelArgs);
        ASSERT_TRUE(unpackSurface && std::move(*unpackSurface).AddCompute(graph, "Test.UnpackChannels", {32, 28, 1}));
        ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 13, errors));

        const auto* energy = material->Find("test:ggx_energy", 0);
        const auto* furnace = material->Find("test:white_furnace", 0);
        ASSERT_TRUE(energy && furnace);
        const auto lookup = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 194, .Height = 64, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::RGBA16_FLOAT, .Usage = TextureUse::UnorderedAccess | TextureUse::Resource});
        const KernelPass::Binding lut{.Name = "Result", .Texture = lookup};
        auto bake = KernelPass::Create(Shaders, *energy, 0, {&lut, 1});
        ASSERT_TRUE(bake && std::move(*bake).AddCompute(graph, "Test.Reflectance", {1, 64, 1}));
        const auto flux = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 5, .Height = 60, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::RGBA32_FLOAT, .Usage = TextureUse::UnorderedAccess | TextureUse::CopySource});
        const radray::array evaluate{KernelPass::Binding{.Name = "Result", .Texture = flux},
                                     KernelPass::Binding{.Name = "UrpGgxEnergy", .Texture = lookup},
                                     KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = luciora::GetTextureSampler(slot.GetDevice(), 28, {0, 1, 0.f, 1})}};
        auto measure = KernelPass::Create(Shaders, *furnace, 0, evaluate);
        ASSERT_TRUE(measure && std::move(*measure).AddCompute(graph, "Test.WhiteFurnace", {1, 14, 1}));
        ASSERT_TRUE(Readbacks.EnqueueTexture(graph, 10, flux));

        // The camera occupies cell (63,48,48). Both occluders are in neighbouring sections.
        Field.sections[172].opaque[0] = 1;
        Field.sections[164].opaque[7] = 1u << 31;
        Field.sections[172].media[0] = 0x83043c1eu;
        Field.sections[172].media[1] = 0x8100785au;
        // Two separated pools in one column at the edge of the section.
        // The upper pool crosses a word boundary and a section boundary.
        Field.water_count = 3;
        Field.water_index[171] = 1;
        Field.water_index[220] = 2;
        Water[0].levels[124] = 0x88880488u;
        Water[0].levels[92] = 0x88888888u;
        for (int z = 11; z <= 13; ++z) {
            for (int x = 3; x <= 9; ++x) {
                Water[0].levels[2 * (x + 16 * z)] = 0x88888888u;
                for (int y = 0; y < 2; ++y) Water[0].optics[(x / 4) + (z / 4) * 4 + y * 16] = 0x00ffffffu;
            }
        }
        Water[0].exposure[15] = 0x00210100u;
        Water[0].levels[125] = 0x88888888u;
        Water[1].levels[124] = 6;
        Water[0].optics[3] = 0x22446688u;
        for (const auto y : {1, 2, 3}) Water[0].optics[3 + 16 * y] = 0x00ffffffu;
        Water[1].optics[3] = 0x00ffffffu;
        Field.water_index[168] = 3;
        Water[2].levels[0] = 8;
        Water[2].optics[0] = 0x00ffffffu;
        Water[0].levels[118] = 0x00080488u;
        Field.sections[171].opaque[9] = 1u << 28;  // x=12, y=1, z=3, beside the lower pool
        Water[0].optics[2] = Water[0].optics[18] = 0x00ffffffu;
        // At Y=1, Z=8 the row contains a slab, two coloured cubes, and
        // a two-box stair with a riser on the positive Z side.
        Field.detail_words = uint32_t(Geometry.size());
        Field.detail_offset[172] = (sizeof(Field) + sizeof(Water)) / sizeof(uint32_t);
        Geometry[24] = (256u << 16) | 0xb2u;
        constexpr uint32_t kSlab = (31u << 15) | (15u << 20) | (31u << 25);
        constexpr uint32_t kFull = 0x3fff8000u;
        constexpr radray::array<uint32_t, 13> kProfiles{
            260, 262, 264, 266,
            0x01000000u, kSlab, 0x01ff8040u, kFull, 0x0180ff80u, kFull | (1u << 30),
            0x02000000u, kSlab, kFull | (16u << 5) | (16u << 10)};
        std::copy(kProfiles.begin(), kProfiles.end(), Geometry.begin() + 256);
        // The central section follows a completely empty slot. Return
        // samples in the upper pool use the adjacent water's light levels.
        Field.reflection_mask = (1u << 13) | 1;
        // Last three 4^3 tiles share a selector word. Exercise every
        // address across both the 32-bit and 16-index word boundaries.
        auto& palette = Water[0];
        palette.optics_mode[3] = (1u << 26) | (2u << 28) | (3u << 30);
        palette.optics[61] = Field.detail_offset[172] + 269;
        palette.optics[62] = palette.optics[61] + 4;
        palette.optics[63] = palette.optics[62] + 8;
        for (const int x : {4, 8, 12}) palette.levels[2 * (x + 12 * 16) + 1] = 0x88880000u;
        Geometry[269] = 0x12345678u;
        Geometry[270] = 0xabcdef01u;
        Geometry[271] = 0xaaaaaaaau;
        Geometry[272] = 0x55555555u;
        for (uint32_t i = 0; i < 4; ++i) {
            Geometry[273 + i] = 0x12345670u + i;
            Geometry[277 + i] = 0xe4e4e4e4u ^ (i * 0x55555555u);
        }
        for (uint32_t i = 0; i < 64; ++i) Geometry[281 + i] = 0xabcdef00u + i;
        Field.reflection_base = Field.detail_offset[172] + 269 + 76;
        constexpr uint32_t kBed = 269 + 76 + 4096 + 16 * 3 + 14;
        for (uint32_t y = 4; y <= 6; ++y) Geometry[kBed + 256 * y] = 0x1c5;
        Geometry[kBed + 3 * 256] = 0xc0000000u | (15u << 26) | (0xf80u << 14);
        constexpr uint32_t kMaterial = 269 + 76 + 2 * 4096;
        // Untouched faces fall back to square-root RGB. Top has tint,
        // east swaps and mirrors UV. South is a single-texel sprite.
        Geometry[kMaterial + 3 + 1] = 0x00020004u;
        Geometry[kMaterial + 3 + 2] = 8;
        Geometry[kMaterial + 6] = 0x00030004u;
        Geometry[kMaterial + 6 + 1] = 0x00010001u;
        Geometry[kMaterial + 9] = 3;
        Geometry[kMaterial + 9 + 1] = 0x00010001u;
        Geometry[kMaterial + 12 + 2] = 0xff8040u;
        Geometry[kMaterial + 15 + 1] = 0x00020004u;
        Geometry[kMaterial + 15 + 2] = 5;
        Geometry[kBed + 6 * 256 - 1] = 0x1c5;
        Geometry[kBed + 3 * 256 - 1] = 0x8fff8040;
        const auto voxels = luciora::UrpClusters::UploadVolume(graph, Field, Water.data(), Geometry.data());
        const auto fogScan = [&](radray::RDGBufferHandle fogView, uint32_t id) {
            const auto integrated = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 1280, .Height = 720, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::RGBA16_FLOAT, .Usage = TextureUse::UnorderedAccess | TextureUse::CopySource});
            const radray::array fogInputs{KernelPass::Binding{.Name = "PerView", .Buffer = fogView},
                                          KernelPass::Binding{.Name = "UrpWorldVolume", .Buffer = voxels, .Stride = sizeof(uint32_t)},
                                          KernelPass::Binding{.Name = "Scattering", .Texture = source, .View = view3D},
                                          KernelPass::Binding{.Name = "Integrated", .Texture = integrated}};
            auto integrate = KernelPass::Create(Shaders, *scan, 0, fogInputs);
            ASSERT_TRUE(integrate && std::move(*integrate).AddCompute(graph, "Test.FogIntegral", {20, 12, 1}));
            ASSERT_TRUE(Readbacks.EnqueueTexture(graph, id, integrated, radray::gpu::TextureRegion2D{0, 0, 1278, 719, 2, 1}));
        };
        fogScan(globals, 5);
        auto& immersed = *slot.Emplace<luciora::PerViewUniforms>();
        immersed = View;
        immersed.Camera.medium = LC_WORLD_WATER;
        immersed.Camera.surface_y = 3;
        immersed.Camera.camera_block[0] -= 11;
        immersed.Camera.camera_block[1] += 4;
        immersed.Camera.camera_block[2] += 13;
        fogScan(luciora::FrameConstantBuffer(graph, std::as_bytes(std::span{&immersed, 1})), 36);
        const auto* filters = material->Find("test:filters", 0);
        ASSERT_TRUE(filters);
        constexpr radray::Rect kFilterArea{0, 0, 4, 3};
        const auto layer = [&]() {
            const auto target = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = kFilterArea.Width, .Height = kFilterArea.Height,
                    .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::RGBA16_FLOAT,
                    .Usage = TextureUse::RenderTarget | TextureUse::Resource});
            return KernelPass::Target{.Texture = target,
                                      .Load = LoadAction::Clear, .Clear = {{0.f, 0.f, 0.f, -256.f}}};
        };
        const radray::array layers{layer(), layer()};
        auto accumulate = KernelPass::Create(Shaders, *filters, 0, {});
        ASSERT_TRUE(accumulate && std::move(*accumulate).AddProceduralRaster(graph, "Test.Filters", kFilterArea, layers, nullptr, 3, 2));
        constexpr auto kBytes = kVisibilityFloats * sizeof(float);
        const auto mask = graph.CreateBuffer({.Size = kBytes, .Usage = BufferUse::UnorderedAccess | BufferUse::CopySource});
        const radray::array volumeArgs{KernelPass::Binding{.Name = "PerView", .Buffer = globals},
                                       KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = luciora::GetTextureSampler(slot.GetDevice(), 28, {0, 1, 1000.f, 1})},
                                       KernelPass::Binding{.Name = "UrpWorldVolume", .Buffer = voxels, .Stride = sizeof(uint32_t)},
                                       KernelPass::Binding{.Name = "Farthest", .Texture = farthest},
                                       KernelPass::Binding{.Name = "OpticalTotal", .Texture = layers[0].Texture},
                                       KernelPass::Binding{.Name = "OpticalMoment", .Texture = layers[1].Texture},
                                       KernelPass::Binding{.Name = "Output", .Buffer = mask, .Stride = 16}};
        const auto* visibility = material->Find("test:visibility", 0);
        ASSERT_TRUE(visibility);
        auto rays = KernelPass::Create(Shaders, *visibility, 0, volumeArgs);
        ASSERT_TRUE(rays && std::move(*rays).AddCompute(graph, "Test.VoxelVisibility", {1, 1, 1}));
        ASSERT_TRUE(Readbacks.EnqueueBuffer(graph, 11, mask, 0, kBytes));
        RecordWaves(graph, *material, dim);
        RecordPlanes(graph, *material, slot);
        RecordProbe(graph, *material, slot.GetDevice());
        RecordAtmosphere(graph, *material, slot);
        RecordClouds(graph, *material, slot.GetDevice());
    } catch (...) {
        ADD_FAILURE();
    }
};

class KernelPassTest : public testing::TestWithParam<radray::gpu::GpuBackend> {};

// Sum individual paths in both directions independently of the shader's
// closed form. The returning beam must have crossed the pigment twice.
void CheckSlabs(const float* results) {
    constexpr radray::array indices{1.52, 1.52, 1.52, 1.31, 1.49, 1.38};
    constexpr radray::array thicknesses{1., .125, 1., 1., .875, 1.};
    constexpr radray::array dye{1., .25, .0625};
    constexpr radray::array ice{.36, .16, .063}, honey{.27, .87, 2.32}, gel{.98, .19, .85};
    for (size_t i = 0; i < 30; ++i) {
        SCOPED_TRACE(i);
        const auto family = i / 5;
        const double cosine = .25 * double(i % 5), index = indices[family];
        const double interior = std::sqrt(1 - (1 - cosine * cosine) / (index * index));
        const double path = thicknesses[family] / interior;
        const double perpendicular = (cosine - index * interior) / (cosine + index * interior);
        const double parallel = (interior - index * cosine) / (interior + index * cosine);
        const double f = (perpendicular * perpendicular + parallel * parallel) * .5;
        EXPECT_NEAR(results[i * 8 + 3], path, .00001);
        double common = 1.;
        for (size_t c = 0; c < 3; ++c) {
            const double absorption = -std::log(dye[c]);
            const double k = family == 5 ? gel[c] + .35 * absorption
                           : family == 4 ? honey[c] + .28 * absorption
                           : family == 3 ? ice[c] + .32 * absorption
                                         : .19 * .64 - std::log(.2 + .8 * dye[c]) + (family == 2 ? 1.8 : 0.);
            const double survive = std::exp(-path * k);
            double reflect = f, through = 0., incident = 1 - f;
            for (unsigned bounce = 0; bounce < 128; ++bounce) {
                incident *= survive;
                (bounce & 1 ? reflect : through) += incident * (1 - f);
                incident *= f;
            }
            common = std::min(common, through);
            EXPECT_NEAR(results[i * 8 + c], through, .00001);
            EXPECT_NEAR(results[i * 8 + 4 + c], reflect, .00001);
            EXPECT_LE(results[i * 8 + c] + results[i * 8 + 4 + c], 1.00001f);
        }
        EXPECT_GE(results[i * 8 + 7], 1 - common - .00001);
        EXPECT_LE(results[i * 8 + 7], 1);
    }
}

void CheckLocalTransmission(const float* rays) {
    constexpr float kHalf = 128.f / 255, kQuarter = 64.f / 255;
    const auto factor = [](float cosine, float index) {
        const float transmitted = std::sqrt(index * index - 1 + cosine * cosine);
        const float a = (cosine - transmitted) / (cosine + transmitted);
        const float b = (index * index * cosine - transmitted) / (index * index * cosine + transmitted);
        return (a * a + b * b) * .5f;
    };
    const auto twoSurfaces = [](float f, float bulk) {
        return (1 - f) * (1 - f) * bulk / (1 - (f * bulk) * (f * bulk));
    };
    const float glass = factor(1, 1.52f);
    const float ice = factor(1, 1.31f);
    const float red = twoSurfaces(glass, 1) * twoSurfaces(ice, kHalf);
    const float green = twoSurfaces(glass, kHalf) * twoSurfaces(ice, 1);
    const float blue = twoSurfaces(glass, kQuarter) * twoSurfaces(ice, kHalf);
    const float halfPath = (1 - glass) * std::sqrt(kHalf);
    const radray::array<float, 16> kShapes{
        0.f, 1.f, 1.f, 1.f,
        red, green, blue, blue,
        halfPath, halfPath, (1 - glass) * std::sqrt(kQuarter), 1 - glass,
        1.f, 0.f, 0.f, 1.f};
    const float slanted = factor(2 / std::sqrt(5.f), 1.52f);
    const float chord = 1 / std::sqrt(1 - .2f / (1.52f * 1.52f));
    const radray::array<float, 8> kInside{
        twoSurfaces(slanted, 1), twoSurfaces(slanted, std::pow(kHalf, chord)),
        twoSurfaces(slanted, std::pow(kQuarter, chord)), twoSurfaces(slanted, std::pow(kQuarter, chord)),
        1.f, std::sqrt(kHalf), std::sqrt(kQuarter), std::sqrt(kHalf)};
    for (size_t i = 0; i < kInside.size(); ++i) EXPECT_NEAR(rays[189 * 4 + i], kInside[i], .00001f) << i;
    for (size_t i = 0; i < kShapes.size(); ++i) EXPECT_NEAR(rays[160 + i], kShapes[i], .00001f) << i;
}

void CheckProbe(radray::AsyncReadbackQueue& queue) {
    // Reference integral in reflected direction space. For N=V the
    // half-vector Jacobian cancels N.H. Weight incident radiance by
    // D(H) * N.L, integrating the cap's azimuthal coverage analytically.
    for (uint32_t level = 1; level < luciora::UrpAtmosphere::kProbeLevels; ++level) {
        const auto size = KernelPipeline::kProbeSize >> level;
        radray::vector<radray::array<Eigen::half, 4>> pixels(size * size);
        radray::ReadbackResultInfo info{};
        ASSERT_EQ(queue.Poll(29 + level, 1, info, reinterpret_cast<radray::byte*>(pixels.data()), pixels.size() * sizeof(pixels.front())), radray::ReadbackStatus::Ready);
        for (const auto& sample : pixels) {
            ASSERT_NEAR(float(sample[1]), .75f, .001f);
            ASSERT_EQ(float(sample[3]), 1.f);
        }
        const double a2 = std::exp2(3 * (double(level) - 5));
        const double offset = size % 2 ? 0. : 1.125 / size;
        const double y = 1 - 2 * offset * offset;
        double weight = 0., red = 0., blue = 0.;
        constexpr uint32_t kSteps = 32768;
        for (uint32_t i = 0; i < kSteps; ++i) {
            double z = (i + .5) / kSteps;
            double divisor = 1 + (a2 - 1) * (.5 + .5 * z);
            double w = z / (divisor * divisor);
            double radius = std::sqrt((1 - z * z) * (1 - y * y));
            double boundary = (.94 - y * z) / std::max(1e-12, radius);
            weight += w;
            red += w * std::acos(std::clamp(boundary, -1., 1.)) / std::numbers::pi;
            blue += w * (.5 + .5 * y * z);
        }
        const auto& center = pixels[(size / 2) * size + size / 2];
        EXPECT_NEAR(float(center[0]), red / weight, .045) << level;
        EXPECT_NEAR(float(center[2]), blue / weight, .005) << level;
    }
}

void CheckClouds(radray::AsyncReadbackQueue& queue) {
    constexpr auto kSize = KernelPipeline::kCloudSize;
    radray::array<radray::vector<radray::array<Eigen::half, 4>>, 2> optical;
    for (uint32_t i = 0; i < optical.size(); ++i) {
        auto& layers = optical[i];
        layers.resize(kSize * kSize);
        radray::vector<radray::array<float, 4>> visibility(layers.size());
        radray::ReadbackResultInfo info{};
        ASSERT_EQ(queue.Poll(17 + 2 * i, 1, info, reinterpret_cast<radray::byte*>(layers.data()), layers.size() * sizeof(layers.front())), radray::ReadbackStatus::Ready);
        ASSERT_EQ(queue.Poll(18 + 2 * i, 1, info, reinterpret_cast<radray::byte*>(visibility.data()), visibility.size() * sizeof(visibility.front())), radray::ReadbackStatus::Ready);
        float lo = 1.f, hi = 0.f;
        for (uint32_t y = 5; y < kSize - 5; ++y) {
            for (uint32_t x = 5; x < kSize - 5; ++x) {
                const auto pixel = y * kSize + x;
                const auto& values = layers[pixel];
                const auto& light = visibility[pixel];
                float previous = 7.45f;
                for (uint32_t band = 0; band < 4; ++band) {
                    const auto tau = float(values[band]);
                    ASSERT_GE(tau, 0.f);
                    ASSERT_LE(tau, previous);
                    if (i) ASSERT_NEAR(tau, float(optical[0][pixel + 1][band]), .01f);
                    ASSERT_NEAR(light[band], band == 3 ? 1.f : std::exp(-tau), 1e-5f);
                    previous = tau;
                }
                lo = std::min(lo, light[0]);
                hi = std::max(hi, light[0]);
            }
        }
        EXPECT_LT(lo, .1f);
        EXPECT_GT(hi, .9f);
    }
}

void CheckWaves(radray::AsyncReadbackQueue& queue) {
    constexpr auto kSize = luciora::UrpRipples::kExtent;
    static_assert(sizeof(Eigen::half) == 2);
    radray::array<radray::vector<radray::array<Eigen::half, 4>>, 3> results;
    for (uint32_t i = 0; i < results.size(); ++i) {
        auto& image = results[i];
        image.resize(2 * kSize * kSize);
        radray::ReadbackResultInfo info{};
        ASSERT_EQ(queue.Poll(14 + i, 1, info, reinterpret_cast<radray::byte*>(image.data()), image.size() * sizeof(image.front())), radray::ReadbackStatus::Ready);
        ASSERT_TRUE(std::ranges::all_of(image, [](const auto& cell) {
            return std::ranges::all_of(cell, [](Eigen::half x) { return std::isfinite(float(x)); }) && std::abs(float(cell[0])) < .5f;
        }));
    }
    const auto height = [&](size_t step, size_t tile, size_t x, size_t z) {
        return float(results[step][(tile * kSize + z) * kSize + x][0]);
    };
    const float entrained = float(results[0][96 * kSize + 96][2]);
    const float dissipated = float(results[1][96 * kSize + 96][2]);
    EXPECT_GT(entrained, .35f);
    EXPECT_GT(dissipated, 0.f);
    EXPECT_LT(dissipated, entrained);
    EXPECT_LT(height(0, 0, 96, 96), -.01f);
    EXPECT_EQ(height(0, 0, 108, 96), 0.f);
    float ring = 0;
    for (size_t x = 106; x < 112; ++x) ring = std::max(ring, std::abs(height(1, 0, x, 96)));
    EXPECT_GT(ring, .0005f);
    float leak = 0;
    float error = 0;
    for (size_t z = 0; z < kSize; ++z) {
        for (size_t x = 0; x < kSize; ++x) {
            if (x >= 104) leak += std::abs(height(1, 1, x, z));
            if (x < 8 || z >= kSize - 16) continue;
            for (size_t i = 0; i < 2; ++i)
                error = std::max(error, std::abs(height(1, i, x, z) - height(2, 1 - i, x - 8, z + 16)));
        }
    }
    EXPECT_EQ(leak, 0.f);
    EXPECT_EQ(error, 0.f);
    EXPECT_EQ(luciora::UrpRipples::Patch::Mapping(0, -24, 0), 0u);
}

// Independently tilt a mirror, intersect the reflected ray with a
// world-space plane, project to the test viewport and difference the hits.
Eigen::Matrix2d MirrorFootprint(size_t row, size_t pixel) {
    const double x = (double(pixel) + .5) / 256 - 1;
    const Eigen::Vector3d p{1, -2, -3};
    const Eigen::Vector3d q{12 * x, 3, -15};
    const Eigen::Vector3d r = (q - p).normalized();
    const Eigen::Vector3d normal = Eigen::Vector3d(.12 * x, 1, -.05 - .25 * std::abs(x)).normalized();
    const Eigen::Vector3d eye = 2 * normal.dot(r) * normal - r;
    const Eigen::Vector3d plane = row == 5 ? Eigen::Vector3d(0, 0, 1) :
                                  row == 6 ? Eigen::Vector3d(.82, -.5, 1) : Eigen::Vector3d(0, 1, .41);
    const auto trace = [&](const Eigen::Vector3d& h) {
        const Eigen::Vector3d ray = 2 * h.dot(eye) * h - eye;
        const Eigen::Vector3d hit = p + ray * (plane.dot(q - p) / plane.dot(ray));
        return Eigen::Vector2d{128.5 * (1 - hit.x() / hit.z()), 80.5 * (1 - hit.y() / hit.z())};
    };
    const double roughness = .17 + .09 * x;
    const auto axis = [&](const Eigen::Vector3d& t) -> Eigen::Vector2d {
        constexpr double epsilon = 1e-6;
        const Eigen::Vector2d diff = trace((normal + epsilon * t).normalized()) - trace((normal - epsilon * t).normalized());
        return diff * (roughness * roughness / (2 * epsilon));
    };
    const auto tangent = normal.unitOrthogonal();
    Eigen::Matrix2d jacobian;
    jacobian.col(0) = axis(tangent);
    jacobian.col(1) = axis(normal.cross(tangent));
    const Eigen::Matrix2d gram = jacobian * jacobian.transpose();
    const double angle = .5 * std::atan2(2 * gram(0, 1), gram(0, 0) - gram(1, 1));
    const Eigen::Vector2d major{std::cos(angle), std::sin(angle)};
    const Eigen::Vector2d minor{-major.y(), major.x()};
    const double a = std::min(144., major.dot(gram * major));
    const double b = std::min(144., minor.dot(gram * minor));
    return a * major * major.transpose() + b * minor * minor.transpose();
}

// At ground level with overhead sun the lower hemisphere is Lambertian.
// For the upper hemisphere integrate in equal solid angles and evaluate
// the nearly vertical solar column analytically at each sample height.
double GroundIrradiance(size_t channel, double turbidity) {
    constexpr radray::array kRayleigh{.005802, .013558, .0331};
    constexpr radray::array kOzone{.000650, .001881, .000085};
    const double aerosol = .003996 * turbidity;
    const auto sunlight = [&](double h) {
        const double ozone = h < 25 ? 15 - std::pow(std::max(0., h - 10), 2) / 30 : std::pow(std::max(0., 40 - h), 2) / 30;
        const double tau = 8 * kRayleigh[channel] * std::exp(-h / 8) + 1.2 * aerosol * std::exp(-h / 1.2) / .9 + kOzone[channel] * ozone;
        return std::exp(-tau);
    };
    double returned = .18 / 2, incident = returned * sunlight(0) / std::numbers::pi;
    constexpr int kDirections = 256, kSteps = 512;
    for (int i = 0; i < kDirections; ++i) {
        const double b = 6360 * ((i + .5) / kDirections);
        const double ds = (std::sqrt(b * b + 100 * 12820) - b) / kSteps;
        double throughput = .5 / kDirections;
        for (int j = 0; j < kSteps; ++j) {
            const double d = ds * (j + .5);
            const double h = std::sqrt(6360. * 6360. + d * (d + 2 * b)) - 6360;
            const double mie = aerosol * std::exp(-h / 1.2);
            const double scattering = kRayleigh[channel] * std::exp(-h / 8) + mie;
            const double extinction = scattering + mie / 9 + kOzone[channel] * std::max(0., 1 - std::abs(h - 25) / 15);
            const double fraction = throughput * scattering * -std::expm1(-extinction * ds) / extinction;
            returned += fraction;
            incident += fraction * sunlight(h) / (4 * std::numbers::pi);
            throughput *= std::exp(-extinction * ds);
        }
    }
    return incident / (1 - returned);
}

void CheckAtmosphere(radray::AsyncReadbackQueue& readbacks) {
    radray::array<uint16_t, 32 * 32 * 4> samples{};
    for (uint32_t i = 0; i < 2; ++i) {
        radray::ReadbackResultInfo info{};
        ASSERT_EQ(readbacks.Poll(37 + i, 1, info, reinterpret_cast<radray::byte*>(samples.data()), sizeof(samples)), radray::ReadbackStatus::Ready);
        for (size_t channel = 0; channel < 3; ++channel) {
            const auto value = [&](size_t x, size_t y) { return float(std::bit_cast<Eigen::half>(samples[4 * (32 * y + x) + channel])); };
            EXPECT_NEAR(value(31, 0), GroundIrradiance(channel, 1 + i * 3), .00016) << i << " " << channel;
            for (size_t y = 0; y < 32; ++y) {
                EXPECT_EQ(value(0, y), 0.f);
                EXPECT_GT(value(16, y), value(15, y));
                for (size_t x = 1; x < 32; ++x) {
                    EXPECT_GE(value(x, y), value(x - 1, y));
                    EXPECT_LT(value(x, y), .1f);
                }
            }
        }
    }
}

void CheckPlanes(radray::AsyncReadbackQueue& readbacks) {
    radray::vector<float> samples(512 * 8 * 4);
    radray::ReadbackResultInfo info{};
    ASSERT_EQ(readbacks.Poll(35, 1, info, reinterpret_cast<radray::byte*>(samples.data()), samples.size() * sizeof(float)), radray::ReadbackStatus::Ready);
    for (size_t row = 0; row < 5; ++row) {
        SCOPED_TRACE(row);
        uint32_t hits = 0;
        float pixelError = 0, depthError = 0;
        for (size_t x = 0; x < 512; ++x) {
            auto* values = samples.data() + (row * 512 + x) * 4;
            if (values[0] != 1.f) continue;
            ++hits;
            pixelError = std::max({pixelError, values[1], values[2]});
            depthError = std::max(depthError, values[3]);
        }
        EXPECT_EQ(hits, row < 2 ? 512u : 0u);
        EXPECT_LT(pixelError, .001f);
        EXPECT_LT(depthError, .0001f);
    }
    for (size_t row = 5; row < 8; ++row) {
        SCOPED_TRACE(row);
        double worst = 0;
        for (size_t x = 0; x < 512; ++x) {
            const auto* values = samples.data() + (row * 512 + x) * 4;
            const Eigen::Vector2d a{values[0], values[1]}, b{values[2], values[3]};
            ASSERT_TRUE(a.allFinite() && b.allFinite());
            const auto target = MirrorFootprint(row, x);
            const Eigen::Matrix2d actual = a * a.transpose() + b * b.transpose();
            worst = std::max(worst, (actual - target).norm() / target.norm());
        }
        EXPECT_LT(worst, .0005);
    }
}

TEST_P(KernelPassTest, DepthOnlyThenIndependentMrtAndCompute) {
    auto env = radray::Environment::Create(GetParam(), true).Release();
    ASSERT_TRUE(env);
    auto device = radray::DeviceContext::Create(*env).Release();
    ASSERT_TRUE(device);
    luciora::SrpShaderLibrary shaders(*device);
    auto pack = radray::make_shared<luciora::SrpPackSource>();
    const auto bytes = radray::ReadBinaryFile(LUCIORA_KERNEL_OUTPUT_PATH);
    ASSERT_TRUE(bytes && luciora::ReadSrpShaderPack(*bytes, pack->Pack));
    ASSERT_TRUE(shaders.LoadDefaults(pack));
    auto owner = radray::make_unique<KernelPipeline>(*device, shaders);
    auto& pipeline = *owner;
    auto scheduler = radray::FrameScheduler::Create(*device, std::move(owner), 1).Release();
    ASSERT_TRUE(scheduler);
    ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
    pipeline.Readbacks.MarkSubmitted(1);
    scheduler->WaitIdle();
    CheckWaves(pipeline.Readbacks);
    CheckClouds(pipeline.Readbacks);
    CheckProbe(pipeline.Readbacks);
    CheckPlanes(pipeline.Readbacks);
    CheckAtmosphere(pipeline.Readbacks);
    radray::array<radray::array<float, 4>, 8> pixels{};
    radray::ReadbackResultInfo info{};
    ASSERT_EQ(pipeline.Readbacks.Poll(1, 1, info, reinterpret_cast<radray::byte*>(pixels.data()), sizeof(pixels)), radray::ReadbackStatus::Ready);
    for (const auto& pixel : pixels) {
        EXPECT_NEAR(pixel[0], 1.21586f, 0.002f);
        EXPECT_FLOAT_EQ(pixel[1], 2.625f);
        EXPECT_FLOAT_EQ(pixel[2], 3.375f);
        EXPECT_FLOAT_EQ(pixel[3], 5.f);
    }
    radray::array<float, 18> mip{};
    ASSERT_EQ(pipeline.Readbacks.Poll(2, 1, info, reinterpret_cast<radray::byte*>(mip.data()), sizeof(mip)), radray::ReadbackStatus::Ready);
    for (size_t i = 0; i < mip.size(); ++i)
        EXPECT_FLOAT_EQ(mip[i], i == 17 ? .9f : (i == 8 || i == 9) ? .8f
                                                                   : .5f);
    float nearest{};
    ASSERT_EQ(pipeline.Readbacks.Poll(3, 1, info, reinterpret_cast<radray::byte*>(&nearest), sizeof(nearest)), radray::ReadbackStatus::Ready);
    EXPECT_FLOAT_EQ(nearest, .9f);
    radray::array<radray::gpu::DrawIndexedIndirectArguments, 5> culled{};
    ASSERT_EQ(pipeline.Readbacks.Poll(12, 1, info, reinterpret_cast<radray::byte*>(culled.data()), sizeof(culled)), radray::ReadbackStatus::Ready);
    for (size_t i = 0; i < culled.size(); ++i) {
        SCOPED_TRACE(i);
        EXPECT_EQ(culled[i].IndexCount, i == 0 ? 0u : 36u);
        EXPECT_EQ(culled[i].InstanceCount, i == 4 ? 2u : 1u);
        EXPECT_EQ(culled[i].FirstIndex, 7u);
        EXPECT_EQ(culled[i].VertexOffset, -4);
        EXPECT_EQ(culled[i].FirstInstance, 3u);
    }
    const auto layout = luciora::UrpClusters::Layout(96, 96, KernelPipeline::kCount);
    radray::vector<uint32_t> grid(layout.Bytes / 4);
    ASSERT_EQ(pipeline.Readbacks.Poll(4, 1, info, reinterpret_cast<radray::byte*>(grid.data()), layout.Bytes), radray::ReadbackStatus::Ready);
    const auto center = ((10 * 3 + 1) * 3 + 1) * layout.WordsPerCell;
    EXPECT_EQ(grid[center], 0xffffffffu);
    EXPECT_EQ(grid[center + 1], 1u);
    EXPECT_EQ(grid[center + 2], 0x7fffffffu);
    EXPECT_EQ(grid[center + 3], 0xfffffff8u);
    EXPECT_EQ(grid[center + 34], 1u);
    EXPECT_EQ(grid[center + layout.WordsPerCell + 3], 2u);
    EXPECT_EQ(grid[center - layout.WordsPerCell], 0u);
    EXPECT_EQ(grid[grid.size() - layout.WordsPerCell + 3], 4u);
    ASSERT_EQ(pipeline.Readbacks.Poll(28, 1, info, reinterpret_cast<radray::byte*>(grid.data()), layout.Bytes), radray::ReadbackStatus::Ready);
    // The 16 m immersed sphere adds the light behind the camera (31),
    // excludes the out-of-reach light (32), and still includes the hand (34).
    EXPECT_EQ(grid[grid.size() - layout.WordsPerCell + 2], 0xffffffffu);
    EXPECT_EQ(grid[grid.size() - layout.WordsPerCell + 3], 0xfffffffeu);
    const auto& emitters = KernelPipeline::kBoundsLamps;
    const auto wide = luciora::UrpClusters::Layout(17 * 32, 13 * 32, uint32_t(emitters.size()));
    radray::vector<uint32_t> cells(wide.Bytes / 4);
    ASSERT_TRUE(pipeline.Readbacks.Poll(29, 1, info, reinterpret_cast<radray::byte*>(cells.data()), wide.Bytes) == radray::ReadbackStatus::Ready);
    uint32_t sampled = 0;
    for (uint32_t slice = 0; slice < 24; ++slice) {
        const float z = std::exp2(.5f * slice - 1.75f);
        for (uint32_t y = 0; y < wide.Height; ++y) {
            for (uint32_t x = 0; x < wide.Width; ++x) {
                const auto index = ((slice * wide.Height + y) * wide.Width + x) * wide.WordsPerCell;
                const auto bits = cells[index + 1];
                EXPECT_EQ(cells[index], bits ? 1u : 0u);
                EXPECT_EQ(bits & 4u, 0u);
                if (slice == 11 && x == 16) EXPECT_EQ(bits & 1u, 0u);
                const Eigen::Vector3f p(((2.f * x + 1) / wide.Width - 1 + .17f) * z,
                                        ((2.f * y + 1) / wide.Height - 1 + .09f) * z / -1.21f, -z);
                for (uint32_t i = 0; i < emitters.size(); ++i) {
                    const auto& emitter = emitters[i];
                    if ((p - Eigen::Map<const Eigen::Vector3f>(emitter.position)).norm() >= emitter.radius) continue;
                    sampled |= 1u << i;
                    EXPECT_NE(bits & (1u << i), 0u);
                }
            }
        }
    }
    EXPECT_EQ(sampled, 0x1bu);
    radray::array<uint16_t, 8> fog{};
    ASSERT_EQ(pipeline.Readbacks.Poll(5, 1, info, reinterpret_cast<radray::byte*>(fog.data()), sizeof(fog)), radray::ReadbackStatus::Ready);
    // The clipped column retains the prefix through slice 32. The next
    // column sees the same uniform medium for the full 255.875 blocks.
    for (size_t i = 0; i < 2; ++i) {
        const float distance = .125f * (std::exp2(5.5f * float(i + 1)) - 1.f);
        const float t = std::exp(-.01f * distance);
        const radray::array expectedFog{1 - t, .5f * (1 - t), .25f * (1 - t), t};
        for (size_t c = 0; c < 4; ++c)
            EXPECT_NEAR(float(std::bit_cast<Eigen::half>(fog[4 * i + c])), expectedFog[c], .0006f);
    }
    ASSERT_EQ(pipeline.Readbacks.Poll(36, 1, info, reinterpret_cast<radray::byte*>(fog.data()), sizeof(fog)), radray::ReadbackStatus::Ready);
    // The -Z ray leaves the white 3 m bath after 2.5 m. Farther light
    // sees the whole water segment and an independently growing air path.
    for (size_t i = 0; i < 2; ++i) {
        const float distance = .125f * (std::exp2(5.5f * float(i + 1)) - 1.f);
        constexpr radray::array kWaterSigma{.256f * .66f + .012f, .043f * .66f + .012f, .017f * .66f + .012f};
        for (size_t c = 0; c < 3; ++c) {
            float sigma = .01f + kWaterSigma[c];
            float startT = std::exp(-2.5f * sigma);
            float water = (1 - startT) * .01f / sigma;
            float air = startT * (1 - std::exp(-.01f * (distance - 2.5f)));
            EXPECT_NEAR(float(std::bit_cast<Eigen::half>(fog[4 * i + c])), (water + air) / float(1u << c), .0008f);
        }
        EXPECT_NEAR(float(std::bit_cast<Eigen::half>(fog[4 * i + 3])), std::exp(-.01f * distance), .0006f);
    }
    radray::array<float, 3> ev{};
    for (uint32_t i = 0; i < 3; ++i)
        ASSERT_EQ(pipeline.Readbacks.Poll(6 + i, 1, info, reinterpret_cast<radray::byte*>(&ev[i]), sizeof(float)), radray::ReadbackStatus::Ready);
    EXPECT_FLOAT_EQ(ev[0], -1.5f);
    EXPECT_NEAR(ev[1], 2.75f - 4.25f * std::exp(-1.f), .0001f);
    EXPECT_NEAR(ev[2], -1.5f + (ev[1] + 1.5f) * std::exp(-1.f), .0001f);
    ASSERT_EQ(pipeline.Readbacks.Poll(9, 1, info, reinterpret_cast<radray::byte*>(pixels.data()), sizeof(pixels)), radray::ReadbackStatus::Ready);
    for (const auto& pixel : pixels) {
        for (size_t c = 0; c < 3; ++c) EXPECT_NEAR(pixel[c], 4.f, .001f);
        EXPECT_NEAR(pixel[3], .7f, .001f);
    }
    radray::array<float, KernelPipeline::kVisibilityFloats> rays{};
    ASSERT_EQ(pipeline.Readbacks.Poll(11, 1, info, reinterpret_cast<radray::byte*>(rays.data()), sizeof(rays)), radray::ReadbackStatus::Ready);
    CheckSlabs(rays.data() + 516);
    // Independent midpoint quadrature of the point kernel including the support boundary.
    const auto line = [](double radial2, double begin, double end) {
        constexpr int kSamples = 16384;
        double sum = 0;
        const double step = (end - begin) / kSamples;
        for (int i = 0; i < kSamples; ++i) {
            const double along = begin + (double(i) + .5) * step;
            const double r2 = radial2 + along * along;
            if (r2 >= 64) continue;
            const double cutoff = 1 - (r2 * r2) / 4096;
            sum += cutoff * cutoff / (.25 + r2);
        }
        return float(sum * step);
    };
    const float beam = line(9, -4, 4);
    const float whole = line(9, -4, 8);
    const float axial = 3.f * 31.f / std::sqrt(float(256 * 256 + 224 * 224 + 31 * 31));
    const float tilt = axial * axial / 3;
    const radray::array<float, 24> attack{
        0, 0, 3, whole, 4, 0, 3, line(9, 4, 8), 0, 0, 3, beam, 0, 3, 0, whole,
        -tilt * 256 / 31, -tilt * 224 / 31, 3 - tilt, line(9 - axial * axial, axial - 6, axial + 6),
        0, 8, 0, 0};
    for (size_t i = 0; i < attack.size(); ++i) EXPECT_NEAR(rays[360 + i], attack[i], .00001f) << i;
    EXPECT_NEAR(rays[363], rays[367] + rays[371], .00001f);
    for (int i = 0; i < 3; ++i) {
        for (int c = 0; c < 3; ++c) EXPECT_NEAR(rays[384 + 4 * i + c], 0.f, .00001f) << i << " " << c;
        EXPECT_NEAR(rays[387 + 4 * i], 2.5f + 8.f / 9, .00001f);
    }
    const radray::array<float, 16> expected{0, 0, 1, 1, 0, 1, beam, beam, .25f, .5f, .5f, 1.6f, .5f, .75f, .25f, 1.95f};
    for (size_t i = 0; i < expected.size(); ++i) EXPECT_NEAR(rays[i], expected[i], .00001f) << i;
    const float reflectance = (.333f / 2.333f) * (.333f / 2.333f);
    EXPECT_NEAR(rays[16], reflectance, .00001f);
    EXPECT_NEAR(rays[17], reflectance, .00001f);
    EXPECT_LT(rays[18], 1.f);
    EXPECT_GT(rays[18], .60f);
    EXPECT_EQ(rays[19], 1.f);
    const float red = std::exp(-8.f * (.256f * .66f + .012f));
    const float green = std::exp(-8.f * (.043f * .66f + .012f));
    const float blue = std::exp(-8.f * (.017f * .66f + .012f));
    EXPECT_NEAR(rays[20], red, .00001f);
    EXPECT_NEAR(rays[21], green, .00001f);
    EXPECT_NEAR(rays[22], blue, .00001f);
    EXPECT_EQ(rays[23], 1.f);
    EXPECT_EQ(rays[24], .75f);
    EXPECT_NEAR(rays[25], .625f + .375f * green, .00001f);
    EXPECT_NEAR(rays[26], .5f + 2.f * blue, .00001f);
    EXPECT_EQ(rays[27], 0.f);
    const radray::array<float, 12> column{68.f / 255, 102.f / 255, 136.f / 255, 34.f / 255, 1.5f + 4.f / 9, 0, 0, 11.5f + 6.f / 9, 6.5f + 6.f / 9, 1.f / 6, 0, 0};
    for (size_t i = 0; i < column.size(); ++i) EXPECT_NEAR(rays[28 + i], column[i], .00001f) << i;
    const radray::array<float, 3> extinction{.256f * .66f + .012f, .043f * .66f + .012f, .017f * .66f + .012f};
    for (size_t i = 0; i < extinction.size(); ++i) {
        EXPECT_NEAR(rays[40 + i], std::exp(-12.f * extinction[i]), .00001f);
        EXPECT_NEAR(rays[44 + i], std::exp(-(1.5f + 12.f / 9) * extinction[i]), .00001f);
        EXPECT_EQ(rays[48 + i], 1.f);
    }
    EXPECT_NEAR(rays[43], rays[40], .00001f);
    EXPECT_NEAR(rays[47], rays[44], .00001f);
    EXPECT_NEAR(rays[51], std::exp(-(4.f / 9 - .1f) * extinction[0]), .00001f);
    for (size_t i = 0; i < extinction.size(); ++i)
        EXPECT_NEAR(rays[52 + i], std::exp(-.1f - extinction[i]), .00001f);
    EXPECT_NEAR(rays[55], rays[52], .00001f);
    EXPECT_NEAR(rays[56], std::exp(-.4f), .00001f);
    EXPECT_NEAR(rays[57], std::exp(-extinction[0]), .00001f);
    EXPECT_EQ(rays[58], 0.f);
    EXPECT_EQ(rays[59], 0.f);
    constexpr radray::array<float, 24> kLayers{
        0.f, 0.f, 0.f, 0.f,
        .125f, 1.f, .5f, .5f,
        1.625f, 1.25f, 1.25f, 1.25f,
        .625f, -.625f, .625f, -.625f,
        .125f, 1.f, .5f, 0.f,
        .125f, 1.f, .5f, .5f};
    for (size_t i = 0; i < kLayers.size(); ++i) EXPECT_NEAR(rays[60 + i], kLayers[i], .00001f) << i;
    constexpr auto kPi = std::numbers::pi_v<float>;
    const auto phi = .5f * (1.f + std::sqrt(5.f));
    const auto side = kPi / (std::sqrt(5.f) * (1.f + phi));
    const radray::array<float, 28> disks{
        0.f, -kPi / 2, 0.f, 16.f,
        0.f, kPi / 5, 0.f, 16.f,
        side, -side * phi, 0.f, 16.f,
        0.f, 0.f, 0.f, 0.f,
        0.f, 0.f, kPi / 2, 16.f,
        0.f, 0.f, 0.f, 16.f,
        kPi, 0.f, 0.f, 16.f};
    for (size_t i = 0; i < disks.size(); ++i) EXPECT_NEAR(rays[84 + i], disks[i], .00001f) << i;
    constexpr radray::array kLengths{1.5f + 4.f / 9, 11.5f + 6.f / 9, .5f / .6f};
    for (size_t i = 0; i < kLengths.size(); ++i) {
        const size_t offset = 112 + i * 4;
        EXPECT_NEAR(rays[offset + 3], kLengths[i], .00001f);
        for (size_t c = 0; c < extinction.size(); ++c) EXPECT_NEAR(rays[offset + c], kLengths[i] * extinction[c], .00001f);
    }
    EXPECT_EQ(rays[124], 0.f);
    EXPECT_EQ(rays[125], 1.f);
    EXPECT_NEAR(rays[126], .5f / .6f, .00001f);
    EXPECT_EQ(rays[127], 0.f);
    EXPECT_NEAR(rays[128], 1.f, .00001f);
    EXPECT_GT(rays[129], rays[130]);
    EXPECT_GT(rays[130], rays[131]);
    EXPECT_GT(rays[131], 1.f);
    // Independently differentiate a projected quadratic height field.
    for (int angle = 0; angle < 3; ++angle) {
        const Eigen::Vector3d light = Eigen::Vector3d(.52 * angle, 1, -.64).normalized();
        const auto project = [&light](double x, double z) -> Eigen::Vector2d {
            const double depth = 4.75 - .16 * x + .11 * z + .09 * x * x - .05 * x * z - .045 * z * z;
            const Eigen::Vector3d n = Eigen::Vector3d(.16 - .18 * x + .05 * z, 1, -.11 + .05 * x + .09 * z).normalized();
            const Eigen::Vector3d tangent = (light - n * n.dot(light)) / 1.333;
            const Eigen::Vector3d ray = tangent + n * std::sqrt(1 - tangent.squaredNorm());
            return Eigen::Vector2d(x - depth * ray.x() / ray.y(), z - depth * ray.z() / ray.y());
        };
        constexpr double kDelta = 1.e-5;
        const Eigen::Vector2d dx = (project(kDelta, 0) - project(-kDelta, 0)) / (2 * kDelta);
        const Eigen::Vector2d dz = (project(0, kDelta) - project(0, -kDelta)) / (2 * kDelta);
        for (int c = 0; c < 2; ++c) {
            EXPECT_NEAR(rays[396 + 4 * angle + c], dx[c], .00001);
            EXPECT_NEAR(rays[398 + 4 * angle + c], dz[c], .00001);
        }
    }
    EXPECT_NEAR(rays[408], 1.f, .00001f);
    EXPECT_NEAR(rays[409], std::sqrt(17.f), .00001f);
    EXPECT_NEAR(rays[410], 5.f, .00001f);
    EXPECT_NEAR(rays[411], 9.f / std::sqrt(113.f), .00001f);
    for (size_t i = 0; i < 4; ++i) {
        const double rho = std::sqrt(6460. * 6460 - 6360. * 6360) * ((i & 2) ? 54. : 1.) / 63;
        const double radius = std::hypot(6360., rho);
        const double h = radius - 6360.;
        const double d = std::lerp(100. - h, rho + std::sqrt(6460. * 6460 - 6360. * 6360), (i & 1) ? 1. : 109. / 255.);
        EXPECT_NEAR(rays[412 + 4 * i], h, .00003);
        EXPECT_NEAR(rays[413 + 4 * i], (6460. * 6460 - radius * radius - d * d) / (2 * radius * d), .000002);
        EXPECT_NEAR(rays[414 + 4 * i], d, .0006);
        EXPECT_LT(rays[415 + 4 * i], .0003);
        EXPECT_NEAR(rays[428 + 4 * i], 100, .0001);
        if (i & 1) EXPECT_NEAR(rays[429 + 4 * i], 0., .0001);
        const double x = std::clamp(double(i) - 1.5, -1., 1.);
        const double area = std::acos(-x) + x * std::sqrt(1 - x * x);
        EXPECT_NEAR(rays[430 + 4 * i], area / std::numbers::pi, .0001);
        const double centroid = area == 0 ? 0 : 2 * std::pow(1 - x * x, 1.5) / (3 * area);
        EXPECT_NEAR(rays[431 + 4 * i], centroid, .0001);
    }
    EXPECT_NEAR(rays[444], .00025, 1e-9);
    EXPECT_EQ(rays[445], 1);
    EXPECT_NEAR(rays[446], .5, .0001);
    EXPECT_NEAR(rays[447], 4 / (3 * std::numbers::pi), .0001);
    EXPECT_NEAR(rays[448], .1, 1e-7);
    EXPECT_NEAR(rays[449], .1, 1e-7);
    EXPECT_NEAR(rays[450], -std::expm1(-.035) / .35, 1e-6);
    EXPECT_NEAR(rays[451], 99.99, .0001);
    // Independent midpoint integration in kilometres. Tangent paths
    // starting above the ozone layer can cross both limbs of the shell.
    for (size_t k = 0; k < 4; ++k) {
        const double height = k == 3 ? 99. : (k == 2 ? 1. : 0.);
        const double r = 6360. + height;
        const double b = k == 0 ? r : -std::sqrt(r * r - 6360. * 6360.);
        const double distance = std::sqrt(b * b + 6460. * 6460. - r * r) - b;
        constexpr size_t kSamples = 16384;
        const double ds = distance / kSamples;
        double rayleigh = 0, aerosol = 0, ozone = 0;
        for (size_t j = 0; j < kSamples; ++j) {
            const double d = (double(j) + .5) * ds;
            const double h = std::sqrt(r * r + d * (2 * b + d)) - 6360.;
            rayleigh += ds * std::exp(-h / 8);
            aerosol += ds * std::exp(-h / 1.2);
            ozone += ds * std::max(0., 1 - std::abs(h - 25) / 15);
        }
        EXPECT_NEAR(rays[452 + 4 * k], rayleigh, .002);
        EXPECT_NEAR(rays[453 + 4 * k], aerosol, .003);
        EXPECT_NEAR(rays[454 + 4 * k], ozone, .12);
        EXPECT_NEAR(rays[455 + 4 * k], 3 * .003996 * aerosol / .9, .00005);
    }
    for (size_t k = 0; k < 8; ++k) {
        EXPECT_LT(rays[468 + 4 * k], .0001) << k;
        EXPECT_GE(rays[469 + 4 * k], .49998f);
        EXPECT_LE(rays[469 + 4 * k], 190.50002f);
        EXPECT_NEAR(rays[470 + 4 * k], 191.5f, .00002f);
        EXPECT_EQ(rays[471 + 4 * k], 0.f);
    }
    // Independently project a uniform emitter through a flat or tilted
    // interface. Stratify in squared radius for uniform disc area.
    for (int i = 0; i < 4; ++i) {
        const Eigen::Vector3d light = (i == 0 ? Eigen::Vector3d(0, 1, 0) : Eigen::Vector3d(.7, 1.55 - .5 * i, -.45)).normalized();
        const Eigen::Vector3d normal = (i < 2 ? Eigen::Vector3d(0, 1, 0) : Eigen::Vector3d(.16, 1, -.11)).normalized();
        const Eigen::Vector3d du = light.cross(Eigen::Vector3d::UnitX()).normalized();
        const Eigen::Vector3d dv = light.cross(du);
        const auto project = [&normal](const Eigen::Vector3d& direction) -> Eigen::Vector2d {
            const Eigen::Vector3d tangent = (direction - normal * normal.dot(direction)) / 1.333;
            const Eigen::Vector3d refracted = tangent + normal * std::sqrt(1 - tangent.squaredNorm());
            return Eigen::Vector2d(refracted.x(), refracted.z()) / refracted.y();
        };
        const Eigen::Vector2d center = project(light);
        const double depth = 1 / std::sqrt(1 + center.squaredNorm());
        constexpr double kRadius = .0001;
        Eigen::Matrix2d covariance = Eigen::Matrix2d::Zero();
        for (int r = 0; r < 16; ++r) {
            const double radius = kRadius * std::sqrt((r + .5) / 16);
            for (int s = 0; s < 64; ++s) {
                const double angle = s * (std::numbers::pi / 32);
                const Eigen::Vector3d sample = (light + radius * (du * std::cos(angle) + dv * std::sin(angle))).normalized();
                const Eigen::Vector2d offset = (project(sample) - center) * (depth / kRadius);
                covariance += offset * offset.transpose() / 256;
            }
        }
        EXPECT_NEAR(rays[500 + 4 * i], covariance(0, 0), .00001);
        EXPECT_NEAR(rays[501 + 4 * i], covariance(0, 1), .00001);
        EXPECT_NEAR(rays[502 + 4 * i], covariance(1, 1), .00001);
        Eigen::Matrix2d j;
        j << .45, .51, -.83, -.91;
        covariance *= .125;
        const double area = (j * j.transpose() + covariance).determinant();
        const double reference = (Eigen::Matrix2d::Identity() + covariance).determinant();
        EXPECT_NEAR(rays[503 + 4 * i], std::sqrt(reference / area), .0001);
    }
    // The root, sheltered blades, static lichen and a distant crown do not move.
    for (size_t i = 132; i < 136; ++i) EXPECT_EQ(rays[i], 0.f) << i;
    EXPECT_GT(rays[136], .001f);
    EXPECT_GT(rays[137], .001f);
    EXPECT_NEAR(rays[138], .5f, .00001f);
    EXPECT_EQ(rays[139], 0.f);
    constexpr radray::array<float, 20> kHistory{
        320.f, 180.f, 319.5f, 179.f, 0.f, 0.f, 2.f, 3.5f,
        0.f, .5f, 0.f, .5f,
        0.f, 0.f, 0.f, 0.f,
        .09375f, .75f, .375f, .75f};
    for (size_t i = 0; i < kHistory.size(); ++i) EXPECT_EQ(rays[140 + i], kHistory[i]) << i;
    CheckLocalTransmission(rays.data());
    constexpr float kHalf = 128.f / 255, kQuarter = 64.f / 255;
    constexpr radray::array<float, 12> kHeightField{
        1.5f / 64, .5f / 64, .5f, .75f,
        .5f, .75f, 1.f, .125f,
        0.f, 1.f, .5f, 1.f};
    for (size_t i = 0; i < kHeightField.size(); ++i) EXPECT_NEAR(rays[176 + i], kHeightField[i], .0001f) << i;
    // One hole in the 13x7 image overlaps two rows in the 7x4 min-Z
    // level. Bilinear support includes both neighbouring froxel columns.
    EXPECT_EQ(rays[188], 25.f);
    EXPECT_EQ(rays[189], 64.f);
    EXPECT_EQ(rays[190], 64.f);
    EXPECT_EQ(rays[191], 25.f);
    const radray::array<float, 16> bed{
        1.f, -1.f, 3.5f, 3.f, 1.f, kHalf * kHalf, kQuarter * kQuarter, 1.f,
        .8f, 5.f / 15, 1.f, 1.f, 0.f, 0.f, 0.f, 0.f};
    for (size_t i = 0; i < bed.size(); ++i) EXPECT_NEAR(rays[192 + i], bed[i], .00001f) << i;
    const radray::array<float, 20> faces{
        0.f, .24620133f, 0.f, 1.f,
        .125f, 1.f, .5f, 1.f,
        .125f, 1.f, .5f, 1.f,
        1.f, kHalf * kHalf, kQuarter * kQuarter, 0.f,
        0.f, 0.f, 0.f, 0.f};
    for (size_t i = 0; i < faces.size(); ++i) EXPECT_NEAR(rays[224 + i], faces[i], .0001f) << i;
    // A half-submerged eye, an air gap, then a second pool. Evaluate
    // both orders analytically. The two biomes' responses do not commute.
    constexpr float kLower = 1.5f + 4.f / 9;
    constexpr float kUpper = 12.f + 6.f / 9;
    constexpr float kSplit = kLower + 8.f / 9;
    constexpr float kSuspended = 34.f / 255;
    constexpr float kSediment = kSuspended * kSuspended;
    constexpr radray::array<float, 3> kClear{.256f, .043f, .017f};
    constexpr radray::array<float, 3> kOrganic{.16f, .1f, .38f};
    for (size_t i = 0; i < 3; ++i) {
        SCOPED_TRACE(i);
        float chroma = .5f + .25f * float(i);
        float absorption = std::lerp(kClear[i] * (1.25f - .59f * chroma), kOrganic[i] * (1.2f - .55f * chroma), kSediment);
        float scattering = (.012f + .095f * kSuspended + .42f * kSediment) * (.56f + .44f * chroma);
        float reduced = scattering * (1 - .78f * kSuspended);
        float turbid = std::exp(-(absorption + scattering) * kLower);
        float clear = std::exp(-extinction[i] * kUpper);
        float a = std::sqrt(absorption / (absorption + reduced));
        float b = std::sqrt(1 - .012f / extinction[i]);
        float lower = (1 - turbid) * (1 - a) / (1 + a) * (.45f + .55f * chroma);
        float upper = (1 - clear) * (1 - b) / (1 + b);
        EXPECT_NEAR(rays[244 + i], std::exp(-extinction[i] * kSplit), .00001f);
        EXPECT_NEAR(rays[248 + i], turbid * clear, .00001f);
        EXPECT_NEAR(rays[252 + i], lower + turbid * upper, .00001f);
        EXPECT_NEAR(rays[256 + i], upper + clear * lower, .00001f);
        EXPECT_EQ(rays[260 + i], 1.f);
        EXPECT_NEAR(rays[264 + i], rays[244 + i], .00001f);
        // The eye sees one connected body up to the air gap. Moving
        // one cell over joins both media into one eight-cell column.
        EXPECT_NEAR(rays[296 + i], turbid, .00001f);
        EXPECT_NEAR(rays[300 + i], lower, .00001f);
        float nearT = std::exp(-(absorption + scattering) * 3.5f);
        float farT = std::exp(-extinction[i] * (3.f + 8.f / 9));
        float nearS = (1 - nearT) * (1 - a) / (1 + a) * (.45f + .55f * chroma);
        float farS = (1 - farT) * (1 - b) / (1 + b);
        EXPECT_NEAR(rays[304 + i], nearT * farT, .00001f);
        EXPECT_NEAR(rays[308 + i], nearS + nearT * farS, .00001f);
    }
    EXPECT_NEAR(rays[247], kSplit, .00001f);
    EXPECT_NEAR(rays[251], kLower + kUpper, .00001f);
    EXPECT_NEAR(rays[255], 0.f, .00001f);
    EXPECT_NEAR(rays[259], kLower + kUpper, .00001f);
    EXPECT_EQ(rays[263], 0.f);
    constexpr radray::array<float, 20> kEdges{
        -.25f, .125f, 8.f, 1.f,
        -.25f, .125f, 32.f, 1.f,
        0.f, .03125f, 0.f, 0.f,
        0.f, .03125f, 8.f, 0.f,
        1.f, .25f, 0.f, 1.f};
    for (size_t i = 0; i < kEdges.size(); ++i) EXPECT_EQ(rays[268 + i], kEdges[i]) << i;
    EXPECT_EQ(rays[291], 1.f);
    EXPECT_EQ(rays[292], 1.f);
    EXPECT_EQ(rays[293], 0.f);
    EXPECT_EQ(rays[294], 1.f);
    EXPECT_EQ(rays[295], 0.f);
    EXPECT_NEAR(rays[299], kLower, .00001f);
    EXPECT_NEAR(rays[303], .5f, .00001f);
    EXPECT_NEAR(rays[307], 6.5f + 8.f / 9, .00001f);
    EXPECT_EQ(rays[311], .125f);
    for (int i = 332; i < 336; ++i) EXPECT_NEAR(rays[i], 0.f, .00001f) << i;
    // The froxel path integrates a homogeneous source identically
    // across the 3+5 split and stores air-only extinction in alpha.
    constexpr radray::array<float, 3> kLamp{.2f, .45f, 1.7f};
    for (size_t i = 0; i < 3; ++i) {
        float sigma = extinction[i] + .05f;
        float attenuation = std::exp(-8 * sigma);
        EXPECT_NEAR(rays[336 + i], kLamp[i] * (1 - attenuation) / sigma, .00002f);
        EXPECT_NEAR(rays[340 + i], attenuation, .00001f);
    }
    EXPECT_NEAR(rays[339], std::exp(-.4f), .00001f);
    EXPECT_EQ(rays[343], 1.5f);
    EXPECT_EQ(rays[344], 1.f);
    EXPECT_NEAR(rays[345], 1.f, .000001f);
    EXPECT_NEAR(rays[346], .99995f, .000001f);
    EXPECT_EQ(rays[347], 1.5f);
    EXPECT_EQ(rays[348], 1.f);
    EXPECT_EQ(rays[349], 1.f);
    EXPECT_EQ(rays[350], 1.f);
    EXPECT_EQ(rays[351], 0.f);
    for (uint32_t i = 352; i < 356; ++i) EXPECT_EQ(rays[i], 0.f) << i;
    EXPECT_EQ(rays[356], -65.f);
    EXPECT_EQ(rays[357], 2032.f);
    for (uint32_t i = 0; i < 2; ++i) {
        const auto travel = rays[358 + i];
        EXPECT_NEAR(std::sqrt(2.f * 9.81f * (8.f / 9.f)) * travel + 4.905f * travel * travel, i ? 19.f : 1.f, .00001f);
    }
    // Only one of four adjacent columns is open to rain. The other
    // three provide zero storm energy at the quad's shared corner.
    constexpr radray::array<float, 20> kExposure{
        1.f, 1.f, 0.f, 0.f,
        1.f, 0.f, 0.f, .25f,
        -.9375f, -.9375f, 3.515625f, 0.f,
        1.66f, .615f, 2.275f, 0.f,
        .185f, 8.66125f, 1.415f, 0.f};
    for (size_t i = 0; i < kExposure.size(); ++i) EXPECT_NEAR(rays[312 + i], kExposure[i], .00001f) << i;
    constexpr radray::array<float, 16> kTemporal{
        1.f / 3, 0.f, 1.f / 3, .5f,
        0.f, 0.f, 0.f, 0.f,
        21.f / 53, -6.f / 53, 11.f / 53, .75f,
        0.f, 0.f, 0.f, 0.f};
    for (size_t i = 0; i < kTemporal.size(); ++i) EXPECT_NEAR(rays[208 + i], kTemporal[i], .00001f) << i;
    radray::vector<float> errors(256 * 224);
    ASSERT_EQ(pipeline.Readbacks.Poll(13, 1, info, reinterpret_cast<radray::byte*>(errors.data()), errors.size() * sizeof(float)), radray::ReadbackStatus::Ready);
    const auto mismatch = std::ranges::find_if(errors, [](float value) { return !(value < .000001f); });
    ASSERT_EQ(mismatch, errors.end()) << "Surface channel code " << mismatch - errors.begin();
    radray::array<radray::array<float, 4>, 300> flux{};
    ASSERT_EQ(pipeline.Readbacks.Poll(10, 1, info, reinterpret_cast<radray::byte*>(flux.data()), sizeof(flux)), radray::ReadbackStatus::Ready);
    for (size_t i = 0; i < flux.size(); ++i) {
        SCOPED_TRACE(i);
        if (i >= 200) {
            for (uint32_t band = 0; band < 3; ++band) {
                if (i < 240) {
                    EXPECT_NEAR(flux[i][band], 1.f, .004f);
                } else {
                    EXPECT_GT(flux[i][band], 0.f);
                    EXPECT_LT(flux[i][band], 1.f);
                }
            }
            EXPECT_LT(flux[i][3], .004f);
            continue;
        }
        if (i >= 180) {
            // First transmission crosses two interfaces. Subsequent
            // reflections recover part of that loss and obey reciprocity.
            EXPECT_GT(flux[i][0], 0.f);
            EXPECT_LT(flux[i][0], flux[i - 140][3] * .95f);
            EXPECT_LT(flux[i][0], flux[i - 80][3]);
            EXPECT_LT(flux[i][1], .001f);
            continue;
        }
        if (i >= 140) {
            // Coloured and transmitting substrates must return the same
            // energy under direct hemispherical integration and uniform IBL.
            for (uint32_t band = 0; band < 3; ++band) {
                EXPECT_GT(flux[i][band], 0.f);
                EXPECT_LT(flux[i][band], 1.f);
            }
            EXPECT_LT(flux[i][3], .004f);
            continue;
        }
        if (i >= 120) {
            EXPECT_LT(flux[i][0], .0001f);
            EXPECT_GT(flux[i][1], i % 5 == 0 ? .4f : .039f);
            EXPECT_LT(flux[i][2], .00001f);
            EXPECT_LT(flux[i][3], .00001f);
            continue;
        }
        if (i >= 80) {
            // A lossless substrate remains conservative under a clear coat.
            for (uint32_t band = 0; band < 3; ++band) EXPECT_NEAR(flux[i][band], 1.f, .004f);
            if (i >= 100) {
                EXPECT_GT(flux[i][3], 0.f);
                EXPECT_LT(flux[i][3], flux[i - 60][3]);
            }
            continue;
        }
        if (i >= 20) {
            // A lossless white substrate returns the incident energy for every F0.
            for (uint32_t band = 0; band < 3; ++band) EXPECT_NEAR(flux[i][band], 1.f, .004f);
            if (i >= 40) {
                EXPECT_GT(flux[i][3], .35f);
                if (i >= 60) EXPECT_NEAR(flux[i][3] * (4.f / 7.f), flux[i - 20][3], .001f);
            }
            continue;
        }
        EXPECT_NEAR(flux[i][2], 1.f, .0001f);
        EXPECT_NEAR(flux[i][3], 1.f, .004f);
        if (i < 15) continue;
        // For alpha = 1 the single-scatter cosine integral is the integral of x / (x + nv).
        const float nv = float(7 + (i % 5) * 14) / 63.f;
        EXPECT_NEAR(flux[i][0], 1.f - nv * std::log1p(1.f / nv), .0015f);
        EXPECT_NEAR(flux[i][1], (4.f / 3.f) * (1.f - std::log(2.f)), .0015f);
    }
}

TEST(UrpClustersTest, SamplesBlackbodyLightOnceAtTheFrameTime) {
    lc_world_light lamp{{1, 2, 3}, 16, 1000, 5, LC_LIGHT_BLACKBODY, .71f};
    uint32_t lastGreen = 0, lastBlue = 0;
    for (uint32_t t = 1000; t <= 4000; t += 25) {
        lamp.tint = t;
        const auto rgb = luciora::UrpClusters::SampleLight(lamp, 0);
        EXPECT_EQ(rgb.tint >> 16, 255u);
        EXPECT_EQ(rgb.intensity, 5);
        EXPECT_EQ(rgb.flags, 0u);
        const uint32_t green = (rgb.tint >> 8) & 255, blue = rgb.tint & 255;
        EXPECT_GE(green, lastGreen);
        EXPECT_GE(blue, lastBlue);
        lastGreen = green;
        lastBlue = blue;
        if (t == 2000) {
            EXPECT_NEAR(float(green), 65.f, 5.f);
            EXPECT_LE(blue, 5u);
        }
    }
    EXPECT_NEAR(float(lastGreen), 166.f, 10.f);
    EXPECT_NEAR(float(lastBlue), 96.f, 10.f);

    lamp.flags |= LC_LIGHT_FLAME | LC_LIGHT_HELD;
    lamp.tint = 2300;
    float low = 5, high = 5;
    uint32_t coolest = 255, hottest = 0;
    for (uint32_t i = 0; i < 100; ++i) {
        const auto sample = luciora::UrpClusters::SampleLight(lamp, .01f * i);
        EXPECT_EQ(sample.flags, uint32_t(LC_LIGHT_FLAME | LC_LIGHT_HELD));
        EXPECT_EQ(sample.radius, 16);
        EXPECT_EQ(sample.phase, lamp.phase);
        const auto green = (sample.tint >> 8) & 255;
        low = std::min(low, sample.intensity);
        high = std::max(high, sample.intensity);
        coolest = std::min(coolest, green);
        hottest = std::max(hottest, green);
    }
    EXPECT_LT(low, 4.95f);
    EXPECT_GT(high, 5.05f);
    EXPECT_LT(coolest, hottest);
    const auto next = luciora::UrpClusters::SampleLight(lamp, 0);
    const auto end = luciora::UrpClusters::SampleLight(lamp, 52428.8f);
    EXPECT_EQ(end.intensity, next.intensity);
    EXPECT_EQ(end.tint, next.tint);
    lamp.flags = LC_LIGHT_FLAME;
    lamp.tint = 0x21dbff;
    const auto cold = luciora::UrpClusters::SampleLight(lamp, 1.4f);
    EXPECT_EQ(cold.tint, lamp.tint);
    EXPECT_NE(cold.intensity, lamp.intensity);
}

TEST(UrpClustersTest, DiskFlickerIsIndependentOfAperture) {
    constexpr uint32_t kSeed = 0xb57au;
    constexpr uint32_t kThermal = LC_LIGHT_FLAME | LC_LIGHT_BLACKBODY;
    lc_world_light flame{{1, 2, 3}, 14, 1750, 5, kThermal, kSeed * (2 * std::numbers::pi_v<float> / 65536)};
    auto disk = flame;
    disk.flags |= LC_LIGHT_DISK_POS_Z | (kSeed << 12);
    for (uint32_t i = 0; i < 64; ++i) {
        const float time = .05f * i;
        const auto reference = luciora::UrpClusters::SampleLight(flame, time);
        for (float extent : {.07f, .21f, .5f}) {
            disk.phase = extent;
            const auto sample = luciora::UrpClusters::SampleLight(disk, time);
            EXPECT_EQ(sample.phase, extent);
            EXPECT_EQ(sample.tint, reference.tint);
            EXPECT_EQ(sample.intensity, reference.intensity);
            EXPECT_EQ(sample.flags, uint32_t(LC_LIGHT_FLAME | LC_LIGHT_DISK_POS_Z));
        }
    }
}

TEST(UrpClustersTest, ScalesTheGridWithoutDroppingLights) {
    EXPECT_EQ(luciora::UrpClusters::Layout(3840, 2160, 0).Bytes, 0u);
    const auto layout = luciora::UrpClusters::Layout(7680, 4320, 131072);
    EXPECT_EQ(layout.WordsPerCell, 4096u + 128u);
    EXPECT_LE(layout.Bytes, 24ull << 20);
}

TEST(UrpConfiguration, RetiresStructuralChangesAndPreservesHistoryForScalars) {
    const luciora::RendererConfig defaults{};
    auto hot = defaults;
    hot.ExposureEv = 1.5f;
    hot.Tonemap = luciora::TonemapOperator::Neutral;
    hot.IndirectLight = .35f;
    hot.AmbientOcclusion = 1.25f;
    hot.Bloom = .1f;
    hot.Sharpness = 0.f;
    EXPECT_FALSE(defaults.RequiresRebuild(hot));
    auto structural = hot;
    structural.ColoredShadows = false;
    EXPECT_TRUE(defaults.RequiresRebuild(structural));
    structural = hot;
    structural.RenderScale = .5f;
    EXPECT_TRUE(defaults.RequiresRebuild(structural));
    structural = hot;
    structural.AutoExposure = false;
    EXPECT_TRUE(defaults.RequiresRebuild(structural));
    structural = hot;
    structural.TemporalAntiAliasing = false;
    EXPECT_TRUE(defaults.RequiresRebuild(structural));
    structural = hot;
    structural.LightShafts = 0.f;
    EXPECT_TRUE(defaults.RequiresRebuild(structural));
}

TEST(UrpConfiguration, SeparatesWaterReflectionAndTransmission) {
    const auto water = luciora::RendererConfig::Parse("luciora:urp", R"({"waterReflections":false})");
    const auto mirror = luciora::RendererConfig::Parse("luciora:urp", R"({"waterRefraction":false})");
    ASSERT_TRUE(water);
    ASSERT_TRUE(mirror);
    EXPECT_TRUE(water->WaterRefraction);
    EXPECT_FALSE(water->WaterReflections);
    EXPECT_FALSE(mirror->WaterRefraction);
    EXPECT_TRUE(mirror->WaterReflections);
    EXPECT_TRUE(mirror->RequiresRebuild({}));
    EXPECT_TRUE(water->RequiresRebuild({}));
    EXPECT_FALSE(luciora::RendererConfig::Parse("luciora:urp", R"({"waterRefraction":1})"));
}

TEST(PassStateTest, RejectsUnknownKeysAndMalformedDeclarations) {
    for (auto text : {R"({"zTest":"less"})", R"({"cull":"invalid"})", R"({"depthWrite":1})", R"({"colorWriteMask":"rr"})",
                      R"({"attachments":[{"blend":{"src":"one"}}]})", R"({"srgbTextures":["Absent"]})", R"({"blend":"soft"})"})
        EXPECT_FALSE(luciora::SrpPassStateTemplate::Parse(text, {})) << text;
}
#ifdef RADRAY_ENABLE_D3D12
INSTANTIATE_TEST_SUITE_P(Windows, KernelPassTest, testing::Values(radray::gpu::GpuBackend::D3D12));
#endif
INSTANTIATE_TEST_SUITE_P(Vulkan, KernelPassTest, testing::Values(radray::gpu::GpuBackend::Vulkan));
}  // namespace
