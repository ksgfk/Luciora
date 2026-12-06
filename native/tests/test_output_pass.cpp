#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <span>

#include <radray/file.h>
#include <radray/types.h>
#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/readback_queue.h>
#include <radray/runtime/render_graph_pipeline.h>
#include <luciora/shader/srp_shader_library.h>
#include <luciora/tape/output_pass.h>

namespace {
constexpr radray::array<radray::array<uint8_t, 4>, 4> kColors{{{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255}}};

radray::shared_ptr<luciora::SrpPackSource> LoadPack(const std::filesystem::path& path) {
    const auto bytes = radray::ReadBinaryFile(path);
    auto pack = radray::make_shared<luciora::SrpPackSource>();
    if (!bytes || !luciora::ReadSrpShaderPack(*bytes, pack->Pack)) return {};
    return pack;
}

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

private:
    void Wait(radray::FrameSlot& slot) noexcept override { slot.GetQueue().Wait(); }
    void ExtractFrameData(radray::FrameSlot&) noexcept override {}
    void SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot&) noexcept override {
        using radray::gpu::TextureUse;
        const auto source = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 16, .Height = 8, .DepthOrArraySize = 1, .MipLevels = 2, .SampleCount = 1, .Format = radray::gpu::TextureFormat::RGBA8_UNORM, .Usage = TextureUse::Resource | TextureUse::CopyDestination});
        graph.UploadTexture(source, {1, 0, 0, 0, 8, 4}, radray::RDGTextureUploadSource::BorrowedBytes(std::as_bytes(std::span{Source})));
        const auto target = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = Width, .Height = Height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = Format, .Usage = TextureUse::RenderTarget | TextureUse::CopySource});
        luciora::OutputPassResources::AddPass(graph, Shaders, source, target, 8, 4, 1, Flip);
        EXPECT_TRUE(Readbacks.EnqueueTexture(graph, 1, target));
    }
};

class OutputPassTest : public testing::TestWithParam<radray::gpu::GpuBackend> {};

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
