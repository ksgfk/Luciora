#include <luciora/pipeline/kernel_pass.h>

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

private:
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
    } catch (...) {
        ADD_FAILURE();
    }
};

class KernelPassTest : public testing::TestWithParam<radray::gpu::GpuBackend> {};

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
    radray::array<radray::array<float, 4>, 8> pixels{};
    radray::ReadbackResultInfo info{};
    ASSERT_EQ(pipeline.Readbacks.Poll(1, 1, info, reinterpret_cast<radray::byte*>(pixels.data()), sizeof(pixels)), radray::ReadbackStatus::Ready);
    for (const auto& pixel : pixels) {
        EXPECT_NEAR(pixel[0], 1.21586f, 0.002f);
        EXPECT_FLOAT_EQ(pixel[1], 2.625f);
        EXPECT_FLOAT_EQ(pixel[2], 3.375f);
        EXPECT_FLOAT_EQ(pixel[3], 5.f);
    }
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
