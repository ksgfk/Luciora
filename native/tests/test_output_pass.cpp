#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <filesystem>
#include <optional>
#include <span>

#include <Eigen/Core>
#include <Eigen/Geometry>
#include <radray/file.h>
#include <radray/types.h>
#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/readback_queue.h>
#include <radray/runtime/render_graph_pipeline.h>
#include <luciora/graph/urp_lighting.h>
#include <luciora/graph/world_view_globals.h>
#include <luciora/shader/srp_shader_library.h>
#include <luciora/tape/output_pass.h>
#include <luciora/tape/command_tape.h>
#include <luciora/pipeline/urp_world_renderer.h>

namespace {
constexpr radray::array<radray::array<uint8_t, 4>, 4> kColors{{{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}}};

radray::shared_ptr<luciora::SrpPackSource> LoadPack(const std::filesystem::path& path) {
    const auto bytes = radray::ReadBinaryFile(path);
    auto pack = radray::make_shared<luciora::SrpPackSource>();
    if (!bytes || !luciora::ReadSrpShaderPack(*bytes, pack->Pack)) return {};
    return pack;
}

class PostChainTape final : public luciora::FrameTapePlan {
public:
    void Present(std::pmr::memory_resource& memory, luciora::CompiledWorldInput& world, luciora::RasterPassPlan* first,
                 luciora::RasterPassPlan* second, lc_texture& mirror) {
        std::pmr::vector<TapeOp> ops{&memory};
        ops.emplace_back(&world);
        if (first) ops.emplace_back(first);
        if (second) ops.emplace_back(second);
        auto& blit = luciora::FrameArray<Blit>(memory, 1).front();
        blit.Source = {&mirror, {0, 0, 0, 0, 3, 1}, true};
        ops.emplace_back(&blit);
        _commands = luciora::FreezeFrameArray(memory, ops);
        OutputFormat = radray::gpu::SwapChainFormat::BT709_G10_16BIT;
        Presentation = {2, 1, 5};
    }
};

class OutputPipeline final : public radray::RenderGraphFramePipeline {
public:
    OutputPipeline(radray::DeviceContext& device, luciora::SrpShaderLibrary& shaders)
        : RenderGraphFramePipeline(device, 1), Shaders(shaders), Readbacks(device.GetDevice()) {
        for (uint32_t y = 0; y < 4; ++y)
            for (uint32_t x = 0; x < 8; ++x) Source[y * 8 + x] = kColors[(y >= 2) * 2 + (x >= 4)];
    }
    luciora::SrpShaderLibrary& Shaders;
    radray::AsyncReadbackQueue Readbacks;
    radray::array<radray::array<uint8_t, 4>, 32> Source{};
    radray::gpu::TextureFormat Format{};
    uint32_t Width{}, Height{};
    bool Flip{};
    std::optional<radray::gpu::ColorClearValue> FloatSource;
    radray::gpu::SwapChainFormat OutputFormat{radray::gpu::SwapChainFormat::BT709_G22_8BIT};
    std::optional<radray::gpu::ColorClearValue> LayerColor;
    bool HdrSource{};
    float WhiteScale{};
    bool Overlay{};
    lc_texture Mirror{}, Temporary{}, Depth{};
    radray::unique_ptr<luciora::UrpWorldRenderer> Renderer;
    bool PostChain{}, Rewrite{};
    lc_pipeline Filter{};
    radray::array<lc_pipeline, 3> Draws;
    luciora::FrameTimestamps Queries;
    std::optional<float> Headroom;
    bool GradeWorld{};
    luciora::RendererConfig Transfer{.Tonemap = luciora::TonemapOperator::Neutral};
    static constexpr radray::array<float, 12> kRamp{0, 0.01f, 0.18f, 0.5f, 0.8f, 1, 1.5f, 2, 4, 8, 16, 50};
    radray::array<radray::array<float, 4>, kRamp.size()> Radiance{};

private:
    void SetupOverlay(radray::RDGBuilder& graph, radray::FrameSlot& slot) {
        using radray::gpu::TextureFormat;
        using radray::gpu::TextureUse;
        auto& memory = slot.GetMemoryResource();
        luciora::FrameTextureImports imports{graph, slot, slot.GetDevice().GetCapabilities().Limits};
        Mirror.Live = true;
        Mirror.Flags = LC_TEXTURE_ATTACHMENT;
        Mirror.Desc = {.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 3, .Height = 1, .ArrayLayers = 1, .MipLevels = 1, .Format = TextureFormat::RGBA8_UNORM, .Usage = TextureUse::RenderTarget | TextureUse::Resource | TextureUse::CopySource};
        Mirror.Texture = radray::GpuTexture::Create(slot.GetDevice(), Mirror.Desc).Release();
        ASSERT_TRUE(Mirror.Texture);
        const auto mirror = imports.Import(&Mirror, true);
        if (PostChain) {
            Depth.Live = true;
            Depth.Flags = Mirror.Flags;
            Depth.Desc = Mirror.Desc;
            Depth.Desc.Format = TextureFormat::D32_FLOAT;
            Depth.Desc.Usage = TextureUse::DepthStencilWrite;
            Depth.Texture = radray::GpuTexture::Create(slot.GetDevice(), Depth.Desc).Release();
            ASSERT_TRUE(Depth.Texture);
            luciora::CompiledWorldInput world{};
            world.Memory = &memory;
            lc_world_state camera{};
            camera.clear_color[0] = .537099f;
            camera.clear_color[1] = .735357f;
            camera.clear_color[2] = 1.f;
            world.Frame.flags = LC_WORLD_CLEAR;
            world.Frame.area = {0, 0, 3, 1};
            world.Frame.color.texture = &Mirror;
            world.Frame.depth.texture = &Depth;
            world.Frame.view = &camera;
            Temporary.Live = true;
            Temporary.Flags = Mirror.Flags;
            Temporary.Desc = Mirror.Desc;
            Temporary.Texture = radray::GpuTexture::Create(slot.GetDevice(), Temporary.Desc).Release();
            ASSERT_TRUE(Temporary.Texture);
            auto filter = [&](lc_texture& src, lc_texture& dst) {
                luciora::RasterPassPlan::Target color{{&dst, 0, 0}};
                auto* pass = luciora::RasterPassPlan::Create(memory, nullptr, {0, 0, 3, 1}, {&color, 1}, nullptr, false);
                auto& binding = luciora::FrameArray<lc_world_binding>(memory, 1).front();
                binding.resource = reinterpret_cast<uintptr_t>(&src);
                binding.kind = 5;
                binding.routing = 2;
                binding.sampling = {0, 1, 0, 1};
                lc_world_dynamic_draw draw{&Filter, {&binding, nullptr, 1, 0}, {0, 0, 3, 1}, 0, 3, 1, 0, 0, 0};
                std::pmr::vector<luciora::RasterOp> ops{&memory};
                if (!pass || !pass->AddDraw(memory, ops, draw, nullptr)) return static_cast<luciora::RasterPassPlan*>(nullptr);
                pass->Finish(memory, ops);
                return pass;
            };
            auto* first = Rewrite ? filter(Mirror, Temporary) : nullptr;
            auto* second = Rewrite ? filter(Temporary, Mirror) : nullptr;
            ASSERT_TRUE(!Rewrite || (first && second));
            PostChainTape tape;
            tape.Present(memory, world, first, second, Mirror);
            auto descriptor = *graph.GetTextureDescriptor(mirror);
            descriptor.Format = TextureFormat::RGBA32_FLOAT;
            const auto out = graph.CreateTexture(descriptor);
            luciora::FrameReadbacks reads;
            ASSERT_TRUE(tape.Replay(graph, imports, Shaders, Queries, reads, out, Renderer.get()));
            EXPECT_TRUE(Readbacks.EnqueueTexture(graph, 1, out));
            return;
        }
        graph.AddClearColor(mirror, {{0.6f, 0.4f, 0.2f, 1}});
        luciora::RasterPassPlan::LocalColor display{};
        display.Descriptor = *graph.GetTextureDescriptor(mirror);
        Temporary.Live = true;
        Temporary.Flags = Mirror.Flags;
        Temporary.Desc = Mirror.Desc;
        Temporary.Texture = radray::GpuTexture::Create(slot.GetDevice(), Temporary.Desc).Release();
        ASSERT_TRUE(Temporary.Texture);
        const auto ui = imports.Import(&Temporary, true);
        graph.AddClearColor(ui, {{0, 0, 0, 0}});
        display.Descriptor.Format = TextureFormat::RGBA16_FLOAT;
        display.Handle = graph.CreateTexture(display.Descriptor);
        graph.AddClearColor(display.Handle, {{2, 1, 0.5f, 1}});
        const luciora::RasterPassPlan::Target target{{&Temporary, 0, 0}};
        auto* pass = luciora::RasterPassPlan::Create(memory, nullptr, {0, 0, 3, 1}, {&target, 1}, nullptr, false);
        ASSERT_TRUE(pass);
        std::pmr::vector<luciora::RasterOp> commands{&memory};
        for (uint32_t i = 0; i < Draws.size(); ++i) {
            lc_world_dynamic_draw draw{};
            draw.pipeline = &Draws[i];
            if (i == 2) {
                auto& reference = luciora::FrameArray<lc_world_binding>(memory, 1).front();
                reference.kind = 5;
                reference.resource = reinterpret_cast<uintptr_t>(&Mirror);
                reference.routing = 2;
                reference.sampling = {0, 1, 0, 1};
                draw.bindings = {&reference, nullptr, 1, 0};
            }
            draw.scissor = {int32_t(i), 0, 1, 1};
            draw.count = 3;
            draw.instances = 1;
            ASSERT_TRUE(pass->AddDraw(memory, commands, draw, nullptr));
        }
        pass->Finish(memory, commands);
        pass->Replay(graph, imports, Queries, {}, {});
        ASSERT_TRUE(luciora::OutputPassResources::CompositeUi(graph, Shaders, mirror, ui, display.Handle, true));
        auto descriptor = display.Descriptor;
        descriptor.Format = TextureFormat::RGBA32_FLOAT;
        const auto out = graph.CreateTexture(descriptor);
        luciora::OutputPassResources::AddPass(graph, Shaders, mirror, out, 3, 1, 0, false, radray::gpu::SwapChainFormat::BT709_G10_16BIT,
                                              {2, 1, 5}, display.Handle, ui);
        EXPECT_TRUE(Readbacks.EnqueueTexture(graph, 1, out));
        EXPECT_TRUE(Readbacks.EnqueueTexture(graph, 2, mirror));
    }

    void SetupMapper(radray::RDGBuilder& graph, radray::FrameSlot& slot) {
        using radray::gpu::TextureFormat;
        using radray::gpu::TextureUse;
        constexpr uint32_t kCount = uint32_t(kRamp.size());
        for (uint32_t i = 0; i < kCount; ++i) Radiance[i] = {kRamp[i], kRamp[i] * 0.5f, kRamp[i] * 0.25f, 1};
        radray::gpu::TextureDescriptor desc{.Dim = radray::gpu::TextureDimension::Dim2D, .Width = kCount, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = TextureFormat::RGBA32_FLOAT, .Usage = TextureUse::Resource | TextureUse::CopyDestination};
        const auto source = graph.CreateTexture(desc);
        graph.UploadTexture(source, {0, 0, 0, 0, kCount, 1}, radray::RDGTextureUploadSource::BorrowedBytes(std::as_bytes(std::span{Radiance})));
        auto output = desc;
        output.Usage = TextureUse::RenderTarget | TextureUse::Resource | TextureUse::CopySource;
        output.Format = TextureFormat::RGBA8_UNORM;
        const auto mirror = graph.CreateTexture(output);
        output.Format = TextureFormat::RGBA16_FLOAT;
        const auto display = graph.CreateTexture(output);
        const auto mapper = luciora::UrpTonemap::Create(slot.GetDevice(), Shaders);
        ASSERT_TRUE(mapper);
        ASSERT_TRUE(mapper->Color(graph, {0, 0, kCount, 1}, {.Texture = source}, {.Texture = mirror, .Load = radray::gpu::LoadAction::DontCare},
                                  Transfer, false, display, *Headroom, GradeWorld));
        output.Format = TextureFormat::RGBA32_FLOAT;
        const auto target = graph.CreateTexture(output);
        luciora::OutputPassResources::AddPass(graph, Shaders, mirror, target, kCount, 1, 0, false,
                                              radray::gpu::SwapChainFormat::BT709_G10_16BIT, {}, display);
        EXPECT_TRUE(Readbacks.EnqueueTexture(graph, 1, target));
        EXPECT_TRUE(Readbacks.EnqueueTexture(graph, 2, mirror));
    }

    void Wait(radray::FrameSlot& slot) noexcept override { slot.GetQueue().Wait(); }
    void ExtractFrameData(radray::FrameSlot&) noexcept override {}
    void SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot& slot) noexcept override try {
        using radray::gpu::TextureUse;
        if (Overlay) {
            SetupOverlay(graph, slot);
            return;
        }
        if (Headroom) {
            SetupMapper(graph, slot);
            return;
        }
        const auto source = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 16, .Height = 8, .DepthOrArraySize = 1, .MipLevels = 2, .SampleCount = 1, .Format = FloatSource ? radray::gpu::TextureFormat::RGBA16_FLOAT : radray::gpu::TextureFormat::RGBA8_UNORM, .Usage = TextureUse::Resource | TextureUse::CopyDestination | TextureUse::RenderTarget});
        if (FloatSource)
            graph.AddClearColor(source, *FloatSource, radray::RDGAttachmentSlice{1, 0, 1});
        else
            graph.UploadTexture(source, {1, 0, 0, 0, 8, 4}, radray::RDGTextureUploadSource::BorrowedBytes(std::as_bytes(std::span{Source})));
        const auto target = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = Width, .Height = Height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = Format, .Usage = TextureUse::RenderTarget | TextureUse::CopySource});
        radray::RDGTextureHandle world, ui;
        if (HdrSource) {
            world = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 8, .Height = 4, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = radray::gpu::TextureFormat::RGBA16_FLOAT, .Usage = TextureUse::Resource | TextureUse::RenderTarget});
            graph.AddClearColor(world, *FloatSource);
        }
        if (LayerColor) {
            ui = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 8, .Height = 4, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = radray::gpu::TextureFormat::RGBA8_UNORM, .Usage = TextureUse::Resource | TextureUse::RenderTarget});
            graph.AddClearColor(ui, *LayerColor);
        }
        luciora::OutputPassResources::AddPass(graph, Shaders, source, target, 8, 4, 1, Flip, OutputFormat, {WhiteScale, 1, 5}, world, ui);
        EXPECT_TRUE(Readbacks.EnqueueTexture(graph, 1, target));
    } catch (...) {
        ADD_FAILURE();
    }
};

class OutputPassTest : public testing::TestWithParam<radray::gpu::GpuBackend> {};

TEST_P(OutputPassTest, MapsSceneHighlightsIntoBothDisplayRanges) {
    auto env = radray::Environment::Create(GetParam(), true).Release();
    ASSERT_TRUE(env);
    auto device = radray::DeviceContext::Create(*env).Release();
    ASSERT_TRUE(device);
    luciora::SrpShaderLibrary shaders(*device);
    ASSERT_TRUE(shaders.LoadDefaults(LoadPack(LUCIORA_SHADER_PACK_PATH)));
    auto owner = radray::make_unique<OutputPipeline>(*device, shaders);
    auto& pipeline = *owner;
    auto scheduler = radray::FrameScheduler::Create(*device, std::move(owner), 1).Release();
    ASSERT_TRUE(scheduler);
    decltype(pipeline.Radiance) hdr{};
    radray::array<radray::array<uint8_t, 4>, OutputPipeline::kRamp.size()> sdr{};
    const auto render = [&](float limit) {
        pipeline.Headroom = limit;
        ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
        pipeline.Readbacks.MarkSubmitted(1);
        scheduler->WaitIdle();
        radray::ReadbackResultInfo info{};
        ASSERT_EQ(pipeline.Readbacks.Poll(1, 1, info, reinterpret_cast<radray::byte*>(hdr.data()), sizeof(hdr)), radray::ReadbackStatus::Ready);
        ASSERT_EQ(pipeline.Readbacks.Poll(2, 1, info, reinterpret_cast<radray::byte*>(sdr.data()), sizeof(sdr)), radray::ReadbackStatus::Ready);
    };
    for (float limit : {1.f, 2.f, 5.f}) {
        ASSERT_NO_FATAL_FAILURE(render(limit));
        for (size_t i = 0; i < hdr.size(); ++i) {
            const float x = OutputPipeline::kRamp[i];
            const float knee = std::min(1.f, 0.8f * limit);
            const float expected = x <= knee ? x : knee + (limit - knee) * (x - knee) / (limit + x - 2 * knee);
            EXPECT_NEAR(hdr[i][0], expected, 0.004f);
            EXPECT_LE(hdr[i][0], limit);
            EXPECT_GE(hdr[i][2], 0.f);
            EXPECT_NEAR(hdr[i][1] - hdr[i][2], 0.5f * (hdr[i][0] - hdr[i][1]), 0.004f);
            if (i) {
                EXPECT_GT(hdr[i][0], hdr[i - 1][0]);
                EXPECT_GE(int(sdr[i][0]) + 2, sdr[i - 1][0]);
            }
            if (x == 0.18f) {
                EXPECT_NEAR(sdr[i][0], 118, 1);
            }
            if (x == 2) {
                EXPECT_LT(sdr[i][0], 255);
            }
        }
    }
    // Ungraded transfers preserve linear radiance below the shoulder.
    pipeline.Transfer.ExposureEv = 1.f;
    for (auto op : {luciora::TonemapOperator::Agx, luciora::TonemapOperator::Aces}) {
        pipeline.Transfer.Tonemap = op;
        ASSERT_NO_FATAL_FAILURE(render(5.f));
        const auto expected = op == luciora::TonemapOperator::Agx ? radray::array{163, 129, 99} : radray::array{188, 141, 92};
        for (size_t channel = 0; channel < 3; ++channel) {
            EXPECT_NEAR(hdr[2][channel], 2.f * pipeline.Radiance[2][channel], 0.001f);
            EXPECT_NEAR(sdr[2][channel], expected[channel], 2);
        }
    }

    // The graded world reuses the selected film curve up to reference
    // white, then restores the exposed hue without changing the SDR mirror.
    pipeline.GradeWorld = true;
    pipeline.Transfer.AntiAliasing = false;
    pipeline.Transfer.ExposureEv = 0;
    float previousMid = -1;
    for (auto op : {luciora::TonemapOperator::Agx, luciora::TonemapOperator::Aces}) {
        pipeline.Transfer.Tonemap = op;
        ASSERT_NO_FATAL_FAILURE(render(1.f));
        const auto reference = hdr;
        const auto mirror = sdr;
        EXPECT_GT(std::abs(reference[2][0] - previousMid), .01f);
        previousMid = reference[2][0];
        for (const float limit : {1.46f, 5.f}) {
            ASSERT_NO_FATAL_FAILURE(render(limit));
            EXPECT_EQ(sdr, mirror);
            for (size_t i = 0; i < hdr.size(); ++i) {
                const auto x = OutputPipeline::kRamp[i];
                if (i) {
                    EXPECT_GE(hdr[i][0] + .002f, hdr[i - 1][0]);
                }
                const auto excess = x > 1 ? (x - 1) * (x - 1) / x : 0;
                const auto added = (limit - 1) * excess / (limit - 1 + excess);
                for (size_t channel = 0; channel < 3; ++channel) {
                    EXPECT_NEAR(hdr[i][channel] - reference[i][channel], added / float(1u << channel), .005f);
                    EXPECT_LE(hdr[i][channel], limit + .001f);
                    EXPECT_GE(hdr[i][channel], 0.f);
                }
            }
            EXPECT_GT(hdr.back()[0], 1.f + .8f * (limit - 1));
        }
    }
}

TEST_P(OutputPassTest, PresentsLinearHighlightsAndSrgbAtDisplayWhite) {
    using radray::gpu::TextureFormat;
    auto env = radray::Environment::Create(GetParam(), true).Release();
    ASSERT_TRUE(env);
    auto device = radray::DeviceContext::Create(*env).Release();
    ASSERT_TRUE(device);
    luciora::SrpShaderLibrary shaders(*device);
    const auto builtin = LoadPack(LUCIORA_SHADER_PACK_PATH);
    ASSERT_TRUE(builtin && shaders.LoadDefaults(builtin));
    auto owner = radray::make_unique<OutputPipeline>(*device, shaders);
    auto& pipeline = *owner;
    auto scheduler = radray::FrameScheduler::Create(*device, std::move(owner), 1).Release();
    ASSERT_TRUE(scheduler);
    pipeline.Width = pipeline.Height = 1;
    pipeline.WhiteScale = 2;
    const auto read = [&](auto& pixel) {
        ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
        pipeline.Readbacks.MarkSubmitted(1);
        scheduler->WaitIdle();
        radray::ReadbackResultInfo info{};
        ASSERT_EQ(pipeline.Readbacks.Poll(1, 1, info, reinterpret_cast<radray::byte*>(&pixel), sizeof(pixel)), radray::ReadbackStatus::Ready);
    };
    pipeline.OutputFormat = radray::gpu::SwapChainFormat::BT709_G10_16BIT;
    pipeline.Format = TextureFormat::RGBA16_FLOAT;
    pipeline.HdrSource = true;
    pipeline.FloatSource = radray::gpu::ColorClearValue{{2.0f, -0.5f, 0.25f, 0.75f}};
    radray::array<uint16_t, 4> half{};
    read(half);
    EXPECT_EQ(half, (radray::array<uint16_t, 4>{0x4400, 0xbc00, 0x3800, 0x3c00}));
    pipeline.LayerColor = radray::gpu::ColorClearValue{{0.4f, 0, 0, 0.4f}};
    read(half);
    EXPECT_NEAR(half[0], 0x419a, 2);  // 4 * 0.6 + 0.4
    pipeline.LayerColor = radray::gpu::ColorClearValue{{0, 0.4f, 0, 0}};
    read(half);
    EXPECT_EQ(half[0], 0x4400);
    EXPECT_NEAR(half[1], 0xb8cd, 2);  // -1 + 0.4
    pipeline.LayerColor.reset();
    pipeline.HdrSource = false;
    pipeline.FloatSource = radray::gpu::ColorClearValue{{0.5f, 1, 0, 1}};
    read(half);
    EXPECT_NEAR(half[0], 0x32d9, 1);
    EXPECT_EQ(half[1], 0x3c00);
    pipeline.HdrSource = true;
    pipeline.OutputFormat = radray::gpu::SwapChainFormat::BT2020_G2084_10BIT;
    pipeline.Format = TextureFormat::RGB10A2_UNORM;
    pipeline.FloatSource = radray::gpu::ColorClearValue{{1, 0, 0, 1}};
    uint32_t packed{};
    read(packed);
    EXPECT_NEAR(packed & 1023, 520, 1);
    EXPECT_NEAR((packed >> 10) & 1023, 315, 1);
    EXPECT_NEAR((packed >> 20) & 1023, 209, 1);
    pipeline.OutputFormat = radray::gpu::SwapChainFormat::BT709_G22_8BIT;
    pipeline.Format = TextureFormat::RGBA8_UNORM;
    pipeline.FloatSource = radray::gpu::ColorClearValue{{0.5f, 2, 0, 1}};
    read(packed);
    EXPECT_EQ(packed >> 8, 0xff00ffu);
    EXPECT_NEAR(packed & 255u, 127.5, 0.5);
}

TEST(UrpLighting, SnappedCasterBoxesIncludeTheSunFacingInterval) {
    luciora::UrpLighting rig{};
    rig.Direction[1] = rig.ShadowRight[0] = rig.ShadowUp[2] = 1;
    EXPECT_EQ(rig.CascadeMask({0, 218, 0}, {1, 1, 1}), 15u);
    EXPECT_EQ(rig.CascadeMask({0, 258, 0}, {1, 1, 1}), 0u);
    EXPECT_EQ(rig.CascadeMask({0, -50, 0}, {1, 1, 1}), 12u);
    EXPECT_EQ(rig.CascadeMask({0, -98, 0}, {1, 1, 1}), 8u);
    EXPECT_EQ(rig.CascadeMask({0, -90, 199}, {1, 1, 8}), 8u);
    EXPECT_EQ(rig.CascadeMask({0, 0, 199}, {8, 8, 4}), 0u);
    EXPECT_EQ(rig.CascadeMask({19, 0, 0}, {1, 1, 1}), 15u);
    rig.ShadowOffset[0] = .01f;
    EXPECT_EQ(rig.CascadeMask({19, 0, 0}, {1, 1, 1}), 14u);
    EXPECT_EQ(rig.CascadeMask({-19, 0, 0}, {1, 1, 1}), 15u);
}

TEST(UrpLighting, ShadowDiskKeepsFilterFootprintWhileRejectingAtlasCorners) {
    luciora::UrpLighting rig{};
    rig.Direction[1] = rig.ShadowRight[0] = rig.ShadowUp[2] = 1;
    EXPECT_EQ(rig.CascadeMask({15, 230, 15}, {1, 1, 1}), 14u);
    EXPECT_EQ(rig.CascadeMask({-40, -15, 39}, {1, 1, 2}), 12u);
    EXPECT_EQ(rig.CascadeMask({92, 229, -82}, {3, 1, 2}), 8u);
    EXPECT_EQ(rig.CascadeMask({-160, 190, 160}, {8, 8, 8}), 0u);
    EXPECT_EQ(rig.CascadeMask({14, 230, 14}, {2, 1, 2}), 15u);
    for (uint32_t i = 0; i < luciora::UrpLighting::kRadii.size(); ++i) {
        const auto radius = luciora::UrpLighting::kRadii[i];
        const float texel = radius * 2 / 1024;
        rig.ShadowOffset[i * 2] = .5f * texel;
        rig.ShadowOffset[i * 2 + 1] = -.5f * texel;
        const float edge = .96f * radius + 13.3f * texel;
        EXPECT_NE(rig.CascadeMask({edge, 234, 0}, {}) & (1u << i), 0u);
        EXPECT_NE(rig.CascadeMask({.8f * edge, 234, -.6f * edge}, {}) & (1u << i), 0u);
    }
}

TEST(UrpLighting, ReceiverProjectionKeepsOffscreenCastersButRejectsUnreachableShadows) {
    luciora::UrpLighting rig{};
    rig.Direction[1] = 1;
    lc_world_state view{};
    Eigen::Map<Eigen::Matrix4f>(view.view_rotation).setIdentity();
    EXPECT_FALSE(luciora::UrpShadowReceivers::Create(view, rig, 1280, 720, 1024));
    Eigen::Map<Eigen::Matrix4f>(view.projection).setIdentity();
    EXPECT_FALSE(luciora::UrpShadowReceivers::Create(view, rig, 1280, 720, 1024));
    view.projection[10] = view.projection[15] = 0;
    view.projection[11] = -1;
    view.projection[14] = .05f;
    const auto visible = luciora::UrpShadowReceivers::Create(view, rig, 1280, 720, 1024);
    ASSERT_TRUE(visible);
    EXPECT_EQ(visible->Filter(15, {0, 234, -8}, {1, 1, 1}), 15u);
    EXPECT_EQ(visible->Filter(15, {0, 210, 12}, {2, 2, 2}), 15u);
    EXPECT_EQ(visible->Filter(8, {0, 20, 110}, {8, 8, 8}), 0u);
    EXPECT_EQ(visible->Filter(8, {140, 70, -60}, {8, 8, 8}), 0u);
    EXPECT_EQ(visible->Filter(8, {80, 70, -60}, {16, 8, 8}), 8u);
    // Opposite ends of the same atlas ray. The upper box can shade
    // visible ground. Its projection alone cannot reject the lower one.
    EXPECT_EQ(visible->Filter(8, {0, 145, -28}, {8, 8, 8}), 8u);
    EXPECT_EQ(visible->Filter(8, {0, -96, -28}, {8, 8, 8}), 0u);
    EXPECT_EQ(visible->Filter(8, {0, -45, -28}, {8, 8, 8}), 8u);
    // An off-screen receiver within 16 m can still use a foreshortened
    // PCSS footprint, including an extrapolated depth along -L.
    constexpr float kTexel = 2 * luciora::UrpLighting::kRadii.back() / 1024;
    EXPECT_EQ(visible->Filter(8, {0, -11.2f - 38 * kTexel, 11.2f + 10 * kTexel}, {}), 8u);
    // The caster is behind us, but the low sun projects it onto the ground ahead.
    rig.Direction[1] = .4f;
    rig.Direction[2] = 1;
    const auto sunset = luciora::UrpShadowReceivers::Create(view, rig, 1280, 720, 1024);
    ASSERT_TRUE(sunset);
    EXPECT_EQ(sunset->Filter(8, {0, 72, 120}, {1, 1, 1}), 8u);
}

TEST(UrpLighting, ReceiverProjectionContainsEveryRefractedAndJitteredFilterTap) {
    lc_world_state view{};
    luciora::UrpLighting rig{};
    view.projection[11] = -1;
    view.projection[14] = .05f;
    for (uint32_t step = 0; step < 48; ++step) {
        const float phase = .41f * step;
        const Eigen::Vector3f light = Eigen::Vector3f(std::cos(phase), .02f + std::abs(std::sin(phase * 1.3f)), std::sin(phase)).normalized();
        Eigen::Map<Eigen::Vector3f>(rig.Direction) = light;
        Eigen::Vector3f incident = light / 1.333f;
        incident.y() = std::sqrt(1.f - incident.x() * incident.x() - incident.z() * incident.z());
        const Eigen::Matrix3f rotation = (Eigen::AngleAxisf(.8f * phase, Eigen::Vector3f::UnitY()) *
                                          Eigen::AngleAxisf(std::sin(phase) * 1.5f, Eigen::Vector3f::UnitX())).toRotationMatrix();
        Eigen::Map<Eigen::Matrix4f> camera(view.view_rotation);
        camera.setIdentity();
        camera.topLeftCorner<3, 3>() = rotation.transpose();
        camera(1, 3) = .25f;
        view.projection[0] = .6f + .23f * (step % 9);
        view.projection[5] = view.projection[0] * 1.78f;
        view.projection[8] = -.1f;
        const auto bounds = luciora::UrpShadowReceivers::Create(view, rig, 641, 361, 1024);
        ASSERT_TRUE(bounds);
        for (uint32_t sample = 0; sample < 32; ++sample) {
            const float x = float(sample % 8) * 2.003f / 7 - 1.0015f;
            const auto row = sample / 8;
            const float y = float(row) * 2.005f / 3 - 1.0025f;
            const Eigen::Vector3f ray = rotation * Eigen::Vector3f((x + view.projection[8]) / view.projection[0], y / view.projection[5], -1).normalized();
            for (uint32_t i = 0; i < rig.kRadii.size(); ++i) {
                const float r = rig.kRadii[i];
                for (float depth : {0.f, .5f, 2.f}) {
                    const Eigen::Vector3f p = (ray + depth * incident).normalized() * (.94f * r) - .25f * rotation.col(1);
                    for (float travel : {0.f, .15f, 153.f}) {
                        const Eigen::Vector3f q = p + travel * light + (13 * 2 * r / 1024) * (sample & 1 ? 1.f : -1.f) * light.unitOrthogonal();
                        EXPECT_EQ(bounds->Filter(1u << i, {q.x(), q.y(), q.z()}, {}), 1u << i);
                    }
                }
            }
        }
    }
}

TEST(UrpLighting, LocalCasterBoxesStraddleCubeSeamsWithoutLosingAFace) {
    lc_world_light light{};
    light.position[0] = -2.5f;
    light.radius = 8;
    EXPECT_EQ(luciora::UrpLighting::PointFaceMask({-2.5f, 0, 0}, {1, 1, 1}, light), 63u);
    EXPECT_EQ(luciora::UrpLighting::PointFaceMask({6.5f, 0, 0}, {1, 1, 1}, light), 1u);
    EXPECT_EQ(luciora::UrpLighting::PointFaceMask({6.6f, 0, 0}, {1, 1, 1}, light), 0u);
    EXPECT_EQ(luciora::UrpLighting::PointFaceMask({-7.5f, -5, 0}, {1, 1, 1}, light), 10u);
    EXPECT_EQ(luciora::UrpLighting::PointFaceMask({-2.5f, 3, 5}, {1, 1, 1}, light), 20u);
    EXPECT_EQ(luciora::UrpLighting::PointFaceMask({-2.5f, 3, -5.5f}, {1, 1, 1}, light), 32u);
}

TEST(UrpLighting, EnvironmentAndWeatherAffectTheLinearRig) {
    lc_world_state camera{};
    EXPECT_EQ(luciora::UrpLighting::Evaluate(camera).Key[0], 0.f);
    camera.environment = LC_WORLD_ENV_SURFACE;
    camera.sky_angles[1] = 3.14159265f;
    const auto day = luciora::UrpLighting::Evaluate(camera);
    EXPECT_GT(day.Sun[1], .8f);
    EXPECT_GT(day.Key[0], day.Key[2]);
    EXPECT_GT(day.Ambient[2], day.Ambient[0]);
    camera.rainfall = camera.thunder = 1.f;
    const auto rain = luciora::UrpLighting::Evaluate(camera);
    EXPECT_LT(rain.Key[0], .1f * day.Key[0]);
    EXPECT_GT(rain.Haze[3], day.Haze[3]);
    camera.climate[1] = 1.f;
    const auto desert = luciora::UrpLighting::Evaluate(camera);
    EXPECT_GT(desert.Key[0], day.Key[0]);
    camera.rainfall = camera.thunder = camera.climate[1] = 0.f;
    std::swap(camera.sky_angles[0], camera.sky_angles[1]);
    camera.weather[2] = .5f;
    const auto night = luciora::UrpLighting::Evaluate(camera);
    EXPECT_GT(night.Direction[1], .8f);
    EXPECT_GT(night.Key[2], night.Key[0]);
    EXPECT_GT(night.Direction[3], .9f);
    camera.environment = LC_WORLD_ENV_END;
    const auto end = luciora::UrpLighting::Evaluate(camera);
    EXPECT_GT(end.Key[2], end.Key[1]);
    camera.environment = LC_WORLD_ENV_NETHER;
    const auto nether = luciora::UrpLighting::Evaluate(camera);
    EXPECT_LT(nether.Direction[1], 0.f);
    EXPECT_GT(nether.Bounce[0], nether.Ambient[0]);
}

TEST(UrpLighting, UsesStarBrightnessIndependentlyOfTheSolarClock) {
    lc_world_state camera{};
    camera.environment = LC_WORLD_ENV_SURFACE;
    camera.weather[2] = .18f;
    const auto day = luciora::UrpLighting::Evaluate(camera);
    EXPECT_NEAR(day.Direction[3], .36f, 1e-6f);
    camera.sky_angles[0] = 3.14159265f;
    EXPECT_EQ(luciora::UrpLighting::Evaluate(camera).Direction[3], day.Direction[3]);
    camera.weather[2] = 0;
    EXPECT_EQ(luciora::UrpLighting::Evaluate(camera).Direction[3], 0);
}

TEST(UrpLighting, LunarPhaseMatchesTheProjectedIlluminatedDisk) {
    lc_world_state camera{};
    camera.environment = LC_WORLD_ENV_SURFACE;
    camera.sky_angles[0] = std::numbers::pi_v<float>;
    const auto full = luciora::UrpLighting::Evaluate(camera);
    for (int day = 0; day < 8; ++day) {
        camera.moon_phase = float(day) / 8;
        const auto rig = luciora::UrpLighting::Evaluate(camera);
        const double phase = std::numbers::pi * day / 4;
        double value = 0;
        constexpr int kDiameter = 384;
        for (int i = 0; i < kDiameter; ++i) {
            const double x = (2. * i + 1) / kDiameter - 1;
            for (int j = 0; j < kDiameter; ++j) {
                const double y = (2. * j + 1) / kDiameter - 1;
                const double r = x * x + y * y;
                if (r < 1) value += std::max(0., std::sqrt(1 - r) * std::cos(phase) - x * std::sin(phase));
            }
        }
        const double fraction = value * 6 / (std::numbers::pi * kDiameter * kDiameter);
        EXPECT_NEAR(rig.Horizon[3], fraction, .0006);
        EXPECT_NEAR(rig.Key[2], full.Key[2] * fraction, .0003);
        EXPECT_NEAR(rig.Zenith[3], rig.Key[2], .000001);
    }
}

TEST(UrpLighting, FlashDirectionAndMoonPhaseReachTheShadowBasis) {
    lc_world_state camera{};
    camera.environment = LC_WORLD_ENV_SURFACE;
    camera.sky_angles[0] = 3.14159265f;
    const auto full = luciora::UrpLighting::Evaluate(camera);
    camera.moon_phase = .5f;
    const auto dark = luciora::UrpLighting::Evaluate(camera);
    EXPECT_GT(full.Key[2], dark.Key[2] + .3f);
    camera.flash[2] = 1.f;
    camera.flash[3] = .9f;
    const auto bolt = luciora::UrpLighting::Evaluate(camera);
    EXPECT_GT(bolt.Key[2], 6.f);
    EXPECT_NEAR(bolt.Direction[2], 1.f, .0001f);
    EXPECT_NEAR(std::abs(bolt.ShadowRight[1]), 1.f, .0001f);
    camera.environment = LC_WORLD_ENV_END;
    const auto end = luciora::UrpLighting::Evaluate(camera);
    EXPECT_GT(end.Key[0], end.Key[1]);
    EXPECT_GT(end.Key[2], end.Key[0]);
}

TEST(UrpLighting, NetherBlendsHotRockWithColdAmbientLight) {
    lc_world_state camera{};
    camera.environment = LC_WORLD_ENV_NETHER;
    camera.climate[0] = 1.f;
    const auto warped = luciora::UrpLighting::Evaluate(camera);
    EXPECT_GT(warped.Haze[1], warped.Haze[0]);
    EXPECT_GT(warped.Key[0], warped.Key[2]);
    camera.climate[0] = 0.f;
    camera.climate[3] = 1.f;
    const auto crimson = luciora::UrpLighting::Evaluate(camera);
    EXPECT_GT(crimson.Haze[0], crimson.Haze[2]);
    camera.climate[3] = camera.climate[0] = .5f;
    const auto edge = luciora::UrpLighting::Evaluate(camera);
    for (int i = 0; i < 4; ++i)
        EXPECT_NEAR(edge.Haze[i], .5f * (crimson.Haze[i] + warped.Haze[i]), 1e-6f);
}

TEST(UrpLighting, SnappedProjectionIsStableAtTheWorldBorder) {
    lc_world_state camera{};
    camera.environment = LC_WORLD_ENV_SURFACE;
    camera.camera_block[0] = -29999984;
    camera.camera_block[2] = 29999980;
    camera.camera_fraction[0] = .996f;
    camera.sky_angles[0] = .72f;
    camera.sky_angles[1] = 3.86159265f;
    const auto first = luciora::UrpLighting::Evaluate(camera);
    ++camera.camera_block[0];
    camera.camera_fraction[0] = .004f;
    const auto next = luciora::UrpLighting::Evaluate(camera);
    for (size_t i = 0; i < 2 * luciora::UrpLighting::kRadii.size(); ++i) {
        const auto* axis = (i & 1) ? first.ShadowUp : first.ShadowRight;
        const float radius = first.ShadowRadii[i / 2];
        ASSERT_EQ(radius, luciora::UrpLighting::kRadii[i / 2]);
        const float texel = 2 * radius / luciora::UrpLighting::kShadowResolution;
        EXPECT_LE(std::abs(first.ShadowOffset[i]), .5f * texel);
        const float displacement = next.ShadowOffset[i] - first.ShadowOffset[i] - .008f * axis[0];
        EXPECT_NEAR(std::remainder(displacement, texel), 0.f, 2e-6f);
    }
}

TEST(UrpLighting, ProjectionJitterIsCenteredAndReversibleAtOddResolution) {
    lc_world_state camera{};
    camera.projection[0] = 1.1f;
    camera.projection[5] = 1.9f;
    camera.projection[11] = -1.f;
    camera.projection[14] = .05f;
    Eigen::Map<Eigen::Matrix4f>(camera.view_rotation).setIdentity();
    const auto original = Eigen::Map<const Eigen::Matrix4f>(camera.projection);
    const Eigen::Vector4f p(.26f, -.37f, -7.f, 1.f);
    const Eigen::Vector4f base = original * p;
    radray::array<float, 2> sum{};
    for (uint32_t frame = 0; frame < 8; ++frame) {
        const auto view = luciora::WorldViewGlobals::Build(camera, 859, 483, 1280, 720, frame, camera.projection, true);
        const Eigen::Vector4f clip = Eigen::Map<const Eigen::Matrix4f>(view.ViewProj) * p;
        const Eigen::Vector4f back = Eigen::Map<const Eigen::Matrix4f>(view.InvViewProj) * clip;
        EXPECT_TRUE(back.isApprox(p, 1e-5f));
        EXPECT_TRUE(Eigen::Map<const Eigen::Matrix4f>(view.UnjitteredProjection).isApprox(original));
        EXPECT_TRUE(Eigen::Map<const Eigen::Matrix4f>(view.PrevViewProj).isApprox(original));
        for (uint32_t i = 0; i < 2; ++i) {
            const float displacement = (clip[i] - base[i]) / base.w() * .5f * view.ViewportRect[i];
            EXPECT_NEAR(displacement, view.JitterOffset[i], 1e-5f);
            EXPECT_LT(std::abs(displacement), .5f);
            sum[i] += view.JitterOffset[i];
        }
    }
    EXPECT_EQ(sum[0], 0.f);
    EXPECT_EQ(sum[1], 0.f);
}

TEST(UrpLighting, ReducedResolutionJitterCoversEverySubpixelStratum) {
    lc_world_state camera{};
    Eigen::Map<Eigen::Matrix4f>(camera.projection).setIdentity();
    Eigen::Map<Eigen::Matrix4f>(camera.view_rotation).setIdentity();
    radray::array<uint32_t, 2> mask{};
    for (uint32_t frame = 0; frame < 32; ++frame) {
        const auto view = luciora::WorldViewGlobals::Build(camera, 641, 361, 1281, 721, frame, camera.projection, true);
        for (size_t i = 0; i < mask.size(); ++i) {
            const auto bin = uint32_t((view.JitterOffset[i] + .5f) * 32.f);
            ASSERT_LT(bin, 32u);
            mask[i] |= 1u << bin;
        }
    }
    EXPECT_EQ(mask[0], UINT32_MAX);
    EXPECT_EQ(mask[1], UINT32_MAX);
}

TEST(UrpLighting, PreviousRasterPhaseMatchesTheStoredSampleWithoutMovingVelocity) {
    lc_world_state camera{};
    Eigen::Map<Eigen::Matrix4f>(camera.view_rotation).setIdentity();
    Eigen::Map<Eigen::Matrix4f>(camera.projection).setIdentity();
    for (const uint32_t width : {641u, 1281u}) {
        const uint32_t height = width == 641 ? 361 : 721;
        radray::array<float, 2> prior{};
        for (uint32_t i = 0; i <= 64; ++i) {
            auto sample = luciora::WorldViewGlobals::Build(camera, width, height, 1281, 721, i, i ? camera.projection : nullptr, true);
            EXPECT_EQ(sample.PreviousJitter, prior);
            if (i) {
                EXPECT_EQ(sample.PrevViewProj[12], 0.f);
                EXPECT_EQ(sample.PrevViewProj[13], 0.f);
            }
            std::copy_n(sample.JitterOffset, prior.size(), prior.begin());
        }
        auto debug = luciora::WorldViewGlobals::Build(camera, width, height, 1281, 721, 1, camera.projection, false);
        EXPECT_EQ(debug.PreviousJitter[0], 0.f);
        EXPECT_EQ(debug.PreviousJitter[1], 0.f);
    }
}

TEST(UrpLighting, TemporalHistoryRejectsCutsAndKeepsSubBlockMotionAtWorldBorder) {
    lc_world_state previous{};
    previous.environment = LC_WORLD_ENV_SURFACE;
    previous.view_rotation[10] = 1.f;
    previous.camera_block[0] = -29999984;
    previous.camera_fraction[0] = .99f;
    auto next = previous;
    ++next.camera_block[0];
    next.camera_fraction[0] = .04f;
    auto evaluate = [&] { return luciora::TemporalReprojection::Between(next, previous); };
    EXPECT_EQ(evaluate().Reset, 0u);
    EXPECT_NEAR(evaluate().Translation[0], .05f, 1e-6f);
    next.medium = LC_WORLD_WATER;
    EXPECT_EQ(evaluate().Reset, 1u);
    next = previous;
    next.environment = LC_WORLD_ENV_END;
    EXPECT_EQ(evaluate().Reset, 1u);
    next = previous;
    next.camera_block[2] = 50;
    EXPECT_EQ(evaluate().Reset, 1u);
    next = previous;
    next.view_rotation[10] = -1;
    EXPECT_EQ(evaluate().Reset, 1u);
    next = previous;
    next.sky_angles[0] = 3.14f;
    EXPECT_EQ(evaluate().Reset, 1u);
}

TEST(UrpLighting, ViewSnapshotKeepsLinearLightAndRenderDimensionsSeparate) {
    lc_world_state camera{};
    camera.environment = LC_WORLD_ENV_SURFACE;
    camera.block_light = .74f;
    const auto view = luciora::WorldViewGlobals::Build(camera, 429, 241, 640, 360, 7);
    EXPECT_EQ(view.Camera.block_light, .74f);
    EXPECT_EQ(view.LightCount, 0u);
    EXPECT_EQ(view.ViewportRect[0], 429.f);
    EXPECT_EQ(view.OutputRect[0], 640.f);
    EXPECT_EQ(view.FrameIndex, 7u);
    EXPECT_TRUE(std::isfinite(view.InvViewProj[0]));
    EXPECT_GT(view.Lighting.Key[0], 0.f);
}

TEST(ShaderPackIdentity, Sha256KnownVectors) {
    const std::string_view input{"abc"};
    const radray::array<uint32_t, 8> expected{0xba7816bf, 0x8f01cfea, 0x414140de, 0x5dae2223, 0xb00361a3, 0x96177a9c, 0xb410ff61, 0xf20015ad};
    EXPECT_EQ(luciora::PackDigest(std::as_bytes(std::span(input))), expected);
    const radray::string data129(129, 'x');
    const radray::array<uint32_t, 8> hash129{0x0ec9eb33, 0xe74510bc, 0xdd1f2ea5, 0x5206e82f, 0x21649c5c, 0x2becbf2b, 0x433eb475, 0xb34c01bd};
    EXPECT_EQ(luciora::PackDigest(std::as_bytes(std::span(data129))), hash129);
    const radray::string data64(64, 'x');
    const radray::array<uint32_t, 8> hash64{0x7ce10097, 0x1f64e700, 0x1e8fe5a5, 0x1973ecdf, 0xe1ced42b, 0xefe7ee8d, 0x5fd62195, 0x06b5393c};
    EXPECT_EQ(luciora::PackDigest(std::as_bytes(std::span(data64))), hash64);
    const radray::string data56(56, 'x');
    const radray::array<uint32_t, 8> hash56{0x04c26261, 0x370ee754, 0x1549d16d, 0xee320c72, 0x3e3fd146, 0x71e66a09, 0x9afe0a37, 0x7c16888e};
    EXPECT_EQ(luciora::PackDigest(std::as_bytes(std::span(data56))), hash56);
}

TEST_P(OutputPassTest, CreatesWaterCoverageFromBothResidentInputLayouts) {
    auto env = radray::Environment::Create(GetParam(), true).Release();
    ASSERT_TRUE(env);
    auto device = radray::DeviceContext::Create(*env).Release();
    ASSERT_TRUE(device);
    luciora::SrpShaderLibrary shaders(*device);
    auto pack = LoadPack(LUCIORA_SHADER_PACK_PATH);
    ASSERT_TRUE(shaders.LoadDefaults(pack));
    auto owner = radray::make_unique<OutputPipeline>(*device, shaders);
    owner->Format = radray::gpu::TextureFormat::RGBA8_UNORM;
    owner->Width = 8;
    owner->Height = 4;
    auto scheduler = radray::FrameScheduler::Create(*device, std::move(owner), 1).Release();
    ASSERT_TRUE(scheduler);
    const radray::array<luciora::MaterialChange, 1> changes{luciora::RegisterPackMaterial{77, pack, "luciora:packed_terrain"}};
    shaders.Apply(changes, scheduler->BeginFrame());
    using F = radray::gpu::VertexFormat;
    using T = radray::gpu::TextureFormat;
    const radray::array formats{T::R8_UNORM};
    const luciora::RasterPassTargets target{.Formats = formats, .World = true};
    for (uint64_t mask : {1u, 3u}) {
        for (bool sorted : {false, true}) {
            SCOPED_TRACE(mask);
            SCOPED_TRACE(sorted);
            radray::vector<uint32_t> words{
                0, 0, uint32_t(radray::gpu::CompareFunction::GreaterEqual), 0, 0, 0, 1, sorted ? 3u : 2u, 1,
                0, 40, 1, 0, 0, 0, uint32_t(F::SINT32X3)};
            if (sorted) words.insert(words.end(), {0, 1, 12, uint32_t(F::UINT32)});
            words.insert(words.end(), {0, 2, 32, uint32_t(F::SINT32X2), LC_PIXEL_RGBA32F, 15, 0, 0, 0, 0, 0, 0, 0});
            lc_pipeline_desc desc{};
            desc.struct_size = sizeof(desc);
            desc.word_count = uint32_t(words.size());
            desc.words = words.data();
            desc.material = 77;
            desc.program = "luciora:packed_terrain";
            desc.light_mode = sorted ? "luciora:vanilla_forward" : "luciora:oit_bounds";
            desc.variant = sorted ? "FOG_MODE=PLAIN,SURFACE=TRANSLUCENT" : "SURFACE=TRANSLUCENT";
            desc.keyword_mask = mask;
            auto source = luciora::ImmediatePipeline::Create(device->GetDevice(), desc, shaders);
            ASSERT_TRUE(source);
            auto* coverage = source->SelectWaterCoverage();
            ASSERT_TRUE(coverage);
            ASSERT_TRUE(coverage->IsWaterCoverage());
            ASSERT_TRUE(coverage->ResolveProgram());
            ASSERT_TRUE(coverage->Accepts(target));
            ASSERT_TRUE(coverage->Resolve(T::D32_FLOAT, target));
        }
    }
    ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
    scheduler->WaitIdle();
}

TEST_P(OutputPassTest, PreservesVignetteOutlineAndCrosshairInBothLayers) {
    auto env = radray::Environment::Create(GetParam(), true).Release();
    ASSERT_TRUE(env);
    auto device = radray::DeviceContext::Create(*env).Release();
    ASSERT_TRUE(device);
    luciora::SrpShaderLibrary shaders(*device);
    ASSERT_TRUE(shaders.LoadDefaults(LoadPack(LUCIORA_SHADER_PACK_PATH)));
    auto fixture = LoadPack(LUCIORA_SCALED_OUTPUT_PATH);
    ASSERT_TRUE(fixture);
    auto owner = radray::make_unique<OutputPipeline>(*device, shaders);
    auto& pipeline = *owner;
    auto scheduler = radray::FrameScheduler::Create(*device, std::move(owner), 1).Release();
    ASSERT_TRUE(scheduler);
    const radray::array<luciora::MaterialChange, 1> changes{luciora::RegisterPackMaterial{77, fixture, "luciora:output"}};
    shaders.Apply(changes, scheduler->BeginFrame());
    using F = radray::gpu::BlendFactor;
    const radray::array variants{"DRAW=VIGNETTE", "DRAW=OUTLINE", "DRAW=CROSSHAIR"};
    for (size_t i = 0; i < variants.size(); ++i) {
        const radray::array<uint32_t, 18> words{0, 0, 8, 0, 0, 0, 0, 0, 1, LC_PIXEL_RGBA8, 15, 1,
                                                uint32_t(F::One), uint32_t(F::OneMinusSrcAlpha), 0, uint32_t(F::One), uint32_t(F::OneMinusSrcAlpha), 0};
        pipeline.Draws[i].Live = true;
        pipeline.Draws[i].Impl = luciora::ImmediatePipeline::Create(device->GetDevice(), {.struct_size = sizeof(lc_pipeline_desc), .word_count = uint32_t(words.size()), .program = "luciora:output", .words = words.data(), .pixel_local_words = nullptr, .pixel_local_word_count = 0, .subpass_index = 0, .shader_pack = nullptr, .shader_pack_size = 0, .material = 77, .light_mode = "test:overlay", .variant = variants[i], .keyword_mask = 0, .pass_layout = nullptr}, shaders);
        ASSERT_TRUE(pipeline.Draws[i].Impl);
    }
    pipeline.Overlay = true;
    ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
    pipeline.Readbacks.MarkSubmitted(1);
    scheduler->WaitIdle();
    radray::array<radray::array<float, 4>, 3> hdr{};
    radray::array<radray::array<uint8_t, 4>, 3> sdr{};
    radray::ReadbackResultInfo info{};
    ASSERT_EQ(pipeline.Readbacks.Poll(1, 1, info, reinterpret_cast<radray::byte*>(hdr.data()), sizeof(hdr)), radray::ReadbackStatus::Ready);
    ASSERT_EQ(pipeline.Readbacks.Poll(2, 1, info, reinterpret_cast<radray::byte*>(sdr.data()), sizeof(sdr)), radray::ReadbackStatus::Ready);
    const radray::array<radray::array<float, 3>, 3> expectedHdr{{{1, .5f, .25f}, {2.30f, 1.066f, 0.5f}, {0.13287f, 0.31855f, 0.60383f}}};
    const radray::array<radray::array<int, 3>, 3> expectedSdr{{{38, 26, 13}, {179, 102, 26}, {102, 153, 204}}};
    for (size_t i = 0; i < 3; ++i)
        for (size_t c = 0; c < 3; ++c) {
            EXPECT_NEAR(hdr[i][c], expectedHdr[i][c], 0.012f) << i << "," << c;
            EXPECT_NEAR(sdr[i][c], expectedSdr[i][c], 1) << i << "," << c;
        }
}

TEST_P(OutputPassTest, TracesPostChainRewriteBackToThePresentedMirror) {
    auto env = radray::Environment::Create(GetParam(), true).Release();
    ASSERT_TRUE(env);
    auto device = radray::DeviceContext::Create(*env).Release();
    ASSERT_TRUE(device);
    luciora::SrpShaderLibrary shaders(*device);
    ASSERT_TRUE(shaders.LoadDefaults(LoadPack(LUCIORA_SHADER_PACK_PATH)));
    auto fixture = LoadPack(LUCIORA_SCALED_OUTPUT_PATH);
    ASSERT_TRUE(fixture);
    auto owner = radray::make_unique<OutputPipeline>(*device, shaders);
    auto& pipeline = *owner;
    auto scheduler = radray::FrameScheduler::Create(*device, std::move(owner), 1).Release();
    ASSERT_TRUE(scheduler);
    const radray::array<luciora::MaterialChange, 1> changes{luciora::RegisterPackMaterial{77, fixture, "luciora:output"}};
    shaders.Apply(changes, scheduler->BeginFrame());
    const radray::array<uint32_t, 18> words{0, 0, 8, 0, 0, 0, 0, 0, 1, LC_PIXEL_RGBA8, 15};
    pipeline.Filter.Live = true;
    pipeline.Filter.Impl = luciora::ImmediatePipeline::Create(device->GetDevice(), {.struct_size = sizeof(lc_pipeline_desc), .word_count = uint32_t(words.size()), .program = "luciora:output", .words = words.data(), .pixel_local_words = nullptr, .pixel_local_word_count = 0, .subpass_index = 0, .shader_pack = nullptr, .shader_pack_size = 0, .material = 77, .light_mode = "test:overlay", .variant = "DRAW=FILTER", .keyword_mask = 0, .pass_layout = nullptr}, shaders);
    ASSERT_TRUE(pipeline.Filter.Impl);
    pipeline.Renderer = luciora::UrpWorldRenderer::Create(*device, shaders, {.Tonemap = luciora::TonemapOperator::Neutral});
    ASSERT_TRUE(pipeline.Renderer);
    pipeline.Overlay = pipeline.PostChain = true;
    for (float scale : {1.f, 0.67f}) {
        pipeline.Renderer->Configure({.RenderScale = scale, .Tonemap = luciora::TonemapOperator::Neutral});
        for (bool rewrite : {false, true}) {
            pipeline.Rewrite = rewrite;
            ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
            pipeline.Readbacks.MarkSubmitted(1);
            scheduler->WaitIdle();
            radray::array<radray::array<float, 4>, 3> pixels{};
            radray::ReadbackResultInfo info{};
            ASSERT_EQ(pipeline.Readbacks.Poll(1, 1, info, reinterpret_cast<radray::byte*>(pixels.data()), sizeof(pixels)), radray::ReadbackStatus::Ready);
            for (const auto& pixel : pixels) {
                EXPECT_NEAR(pixel[0], rewrite ? 0.225f : 0.5f, 0.011f);
                EXPECT_NEAR(pixel[2], rewrite ? 0.9f : 2.f, 0.011f);
            }
        }
    }
}

TEST_P(OutputPassTest, CustomScalingRunsAtDestinationExtentBeforeHdrEncoding) {
    auto env = radray::Environment::Create(GetParam(), true).Release();
    ASSERT_TRUE(env);
    auto device = radray::DeviceContext::Create(*env).Release();
    ASSERT_TRUE(device);
    luciora::SrpShaderLibrary shaders(*device);
    ASSERT_TRUE(shaders.LoadDefaults(LoadPack(LUCIORA_SHADER_PACK_PATH)));
    auto custom = LoadPack(LUCIORA_SCALED_OUTPUT_PATH);
    ASSERT_TRUE(custom);
    auto owner = radray::make_unique<OutputPipeline>(*device, shaders);
    auto& pipeline = *owner;
    auto scheduler = radray::FrameScheduler::Create(*device, std::move(owner), 1).Release();
    ASSERT_TRUE(scheduler);
    const radray::array<luciora::MaterialChange, 1> mount{luciora::MountShaderPacks{1, {custom}}};
    shaders.Apply(mount, scheduler->BeginFrame());
    pipeline.Format = radray::gpu::TextureFormat::RGBA32_FLOAT;
    pipeline.OutputFormat = radray::gpu::SwapChainFormat::BT709_G10_16BIT;
    pipeline.Width = 19;
    pipeline.Height = 9;
    ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
    pipeline.Readbacks.MarkSubmitted(1);
    scheduler->WaitIdle();
    radray::vector<radray::array<float, 4>> pixels(pipeline.Width * pipeline.Height);
    radray::ReadbackResultInfo info{};
    ASSERT_EQ(pipeline.Readbacks.Poll(1, 1, info, reinterpret_cast<radray::byte*>(pixels.data()), pixels.size() * sizeof(pixels.front())), radray::ReadbackStatus::Ready);
    for (uint32_t y = 0; y < pipeline.Height; ++y) {
        for (uint32_t x = 0; x < pipeline.Width; ++x) {
            const auto source = pipeline.Source[(y * 4 / pipeline.Height) * 8 + x * 8 / pipeline.Width];
            const auto& color = pixels[y * pipeline.Width + x];
            EXPECT_FLOAT_EQ(color[0], float(source[0]) / 255.f);
            EXPECT_FLOAT_EQ(color[2], x + 1 == pipeline.Width ? 1.f : 0.f);
        }
    }
}

TEST_P(OutputPassTest, CoversEveryPixelForSelectedMipWithDefaultAndLegacyPacks) {
    auto env = radray::Environment::Create(GetParam(), true).Release();
    ASSERT_TRUE(env);
    auto device = radray::DeviceContext::Create(*env).Release();
    ASSERT_TRUE(device);
    for (bool setting : {false, true}) {
        SCOPED_TRACE(setting);
        const auto builtin = LoadPack(LUCIORA_SHADER_PACK_PATH);
        const auto legacy = LoadPack(LUCIORA_LEGACY_OUTPUT_PATH);
        ASSERT_TRUE(builtin && legacy);
        luciora::SrpShaderLibrary shaders(*device);
        ASSERT_TRUE(shaders.LoadDefaults(builtin));
        EXPECT_TRUE(builtin->Pack.Bytecode.empty());
        auto owner = radray::make_unique<OutputPipeline>(*device, shaders);
        auto& pipeline = *owner;
        auto scheduler = radray::FrameScheduler::Create(*device, std::move(owner), 1).Release();
        ASSERT_TRUE(scheduler);
        if (setting) {
            const radray::array<luciora::MaterialChange, 1> mount{luciora::MountShaderPacks{1, {legacy}}};
            shaders.Apply(mount, scheduler->BeginFrame());
        }
        for (auto format : {radray::gpu::TextureFormat::RGBA8_UNORM, radray::gpu::TextureFormat::BGRA8_UNORM}) {
            pipeline.Format = format;
            for (const auto size : {radray::array{5u, 3u}, radray::array{19u, 9u}, radray::array{8u, 4u}}) {
                pipeline.Width = size[0];
                pipeline.Height = size[1];
                for (bool flip : {false, true}) {
                    pipeline.Flip = flip;
                    ASSERT_EQ(scheduler->RunFrame(), radray::FrameRunResult::Submitted);
                    pipeline.Readbacks.MarkSubmitted(1);
                    scheduler->WaitIdle();
                    radray::vector<radray::array<uint8_t, 4>> pixels(size[0] * size[1]);
                    radray::ReadbackResultInfo info{};
                    ASSERT_EQ(pipeline.Readbacks.Poll(1, 1, info, reinterpret_cast<radray::byte*>(pixels.data()), pixels.size() * sizeof(pixels.front())),
                              radray::ReadbackStatus::Ready);
                    for (uint32_t y = 0; y < size[1]; ++y) {
                        const uint32_t sy = y * 4 / size[1];
                        for (uint32_t x = 0; x < size[0]; ++x) {
                            auto expected = pipeline.Source[(flip ? 3 - sy : sy) * 8 + x * 8 / size[0]];
                            if (setting) std::rotate(expected.begin(), expected.begin() + 1, expected.begin() + 3);
                            if (format == radray::gpu::TextureFormat::BGRA8_UNORM) std::swap(expected[0], expected[2]);
                            ASSERT_EQ(pixels[y * size[0] + x], expected) << size[0] << "x" << size[1] << " at " << x << "," << y << " flip=" << flip;
                        }
                    }
                }
            }
        }
    }
}

#ifdef RADRAY_ENABLE_D3D12
INSTANTIATE_TEST_SUITE_P(Windows, OutputPassTest, testing::Values(radray::gpu::GpuBackend::D3D12));
#endif
INSTANTIATE_TEST_SUITE_P(Vulkan, OutputPassTest, testing::Values(radray::gpu::GpuBackend::Vulkan));
}  // namespace
