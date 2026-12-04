#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <span>

#include <radray/file.h>
#include <radray/types.h>
#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/readback_queue.h>
#include <radray/runtime/render_graph_pipeline.h>
#include <raynium/shader/srp_shader_library.h>
#include <raynium/tape/output_pass.h>

namespace {
constexpr radray::array<radray::array<uint8_t, 4>, 4> Colors{{{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}}};

radray::shared_ptr<const raynium::SrpPackSource> LoadPack(const std::filesystem::path& path) {
    const auto bytes = radray::ReadBinaryFile(path);
    auto pack = radray::make_shared<raynium::SrpPackSource>();
    if (!bytes || !raynium::ReadSrpShaderPack(*bytes, pack->Pack)) return {};
    return pack;
}

class OutputPipeline final : public radray::RenderGraphFramePipeline {
public:
    OutputPipeline(radray::DeviceContext& device, raynium::SrpShaderLibrary& shaders)
        : RenderGraphFramePipeline(device, 1), Shaders(shaders), Readbacks(device.GetDevice()) {
        for (uint32_t y = 0; y < 4; ++y)
            for (uint32_t x = 0; x < 8; ++x) Source[y * 8 + x] = Colors[(y >= 2) * 2 + (x >= 4)];
    }
    raynium::SrpShaderLibrary& Shaders;
    radray::AsyncReadbackQueue Readbacks;
    radray::array<radray::array<uint8_t, 4>, 32> Source{};
    radray::gpu::TextureFormat Format{};
    uint32_t Width{}, Height{};
    bool Flip{};

private:
    void Wait(radray::FrameSlot& slot) noexcept override { slot.GetQueue().Wait(); }
    void ExtractFrameData(radray::FrameSlot&) noexcept override {}
    void SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot&) noexcept override {
        using radray::gpu::TextureUse;
        const auto source = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 16, .Height = 8, .DepthOrArraySize = 1, .MipLevels = 2, .SampleCount = 1, .Format = radray::gpu::TextureFormat::RGBA8_UNORM, .Usage = TextureUse::Resource | TextureUse::CopyDestination});
        graph.UploadTexture(source, {1, 0, 0, 0, 8, 4}, radray::RDGTextureUploadSource::BorrowedBytes(std::as_bytes(std::span{Source})));
        const auto target = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = Width, .Height = Height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = Format, .Usage = TextureUse::RenderTarget | TextureUse::CopySource});
        raynium::OutputPassResources::AddPass(graph, Shaders, source, target, 8, 4, 1, Flip);
        EXPECT_TRUE(Readbacks.EnqueueTexture(graph, 1, target));
    }
};

class OutputPassTest : public testing::TestWithParam<radray::gpu::GpuBackend> {};

TEST_P(OutputPassTest, CoversEveryPixelForSelectedMipWithDefaultAndLegacyPacks) {
    auto env = radray::Environment::Create(GetParam(), true).Release();
    ASSERT_TRUE(env);
    auto device = radray::DeviceContext::Create(*env).Release();
    ASSERT_TRUE(device);
    const auto builtin = LoadPack(RAYNIUM_OUTPUT_PATH);
    const auto legacy = LoadPack(RAYNIUM_LEGACY_OUTPUT_PATH);
    ASSERT_TRUE(builtin && legacy);
    for (int setting = 0; setting < 3; ++setting) {
        SCOPED_TRACE(setting);
        raynium::SrpShaderLibrary shaders(*device);
        ASSERT_TRUE(shaders.LoadDefaults(setting == 1 ? legacy : builtin));
        auto owner = radray::make_unique<OutputPipeline>(*device, shaders);
        auto& pipeline = *owner;
        auto scheduler = radray::FrameScheduler::Create(*device, std::move(owner), 1).Release();
        ASSERT_TRUE(scheduler);
        if (setting == 2) {
            const radray::array<raynium::MaterialChange, 1> mount{raynium::MountShaderPacks{1, {legacy}}};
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
