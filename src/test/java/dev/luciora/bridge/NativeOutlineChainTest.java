package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.blaze3d.pipeline.PipelineBuilder;
import com.mojang.blaze3d.pipeline.PipelineCache;
import com.mojang.blaze3d.pipeline.TextureTarget;
import com.mojang.blaze3d.resource.GraphicsResourceAllocator;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPass;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.net.JarURLConnection;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;
import net.minecraft.client.renderer.LevelTargetBundle;
import net.minecraft.client.renderer.PostChain;
import net.minecraft.client.renderer.Projection;
import net.minecraft.client.renderer.ProjectionMatrixBuffer;
import net.minecraft.client.renderer.ShaderManager;
import net.minecraft.network.chat.Component;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.FilePackResources;
import net.minecraft.server.packs.PackLocationInfo;
import net.minecraft.server.packs.PackResources;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.repository.Pack;
import net.minecraft.server.packs.repository.PackCompatibility;
import net.minecraft.server.packs.repository.PackSource;
import net.minecraft.server.packs.resources.MultiPackResourceManager;
import net.minecraft.server.packs.resources.ResourceManager;
import net.minecraft.world.flag.FeatureFlagSet;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
import org.slf4j.LoggerFactory;

@Tag("native")
class NativeOutlineChainTest {
    @TempDir
    Path directory;
    private static final Identifier OUTLINE = Identifier.withDefaultNamespace("entity_outline");

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void resolvesOutlineInItsNamespaceAndRunsBetweenExternalPasses(NativeEnvironment.Backend api) throws Exception {
        NativeTestSupport.runIsolated(getClass(), directory, "outline", List.of(directory.toString(), api.name()), true);
    }

    private static ShaderManager.Configs load(Path archive, boolean replace) throws Exception {
        String chain = """
            {"passes":[{"vertex_shader":"minecraft:core/screentriangle","fragment_shader":"fixture:marker",
             "inputs":[{"sampler_name":"In","target":"minecraft:entity_outline"}],"output":"minecraft:main"}]}
            """;
        String shader = """
            #version 450
            uniform sampler2D InSampler;
            layout(location=0) out vec4 color;
            void main(){ if(texelFetch(InSampler,ivec2(gl_FragCoord.xy),0).a==0) discard; color=vec4(0,1,0,1); }
            """;
        try (var zip = new ZipOutputStream(Files.newOutputStream(archive))) {
            for (var file : Map.of("assets/fixture/post_effect/entity_outline.json", chain, "assets/fixture/shaders/marker.fsh", shader).entrySet()) {
                zip.putNextEntry(new ZipEntry(file.getKey()));
                zip.write(file.getValue().getBytes(StandardCharsets.UTF_8));
                zip.closeEntry();
            }
            if (replace) {
                zip.putNextEntry(new ZipEntry("assets/minecraft/post_effect/entity_outline.json"));
                zip.write(chain.getBytes(StandardCharsets.UTF_8));
                zip.closeEntry();
            }
        }
        var builtins = (JarURLConnection)NativeOutlineChainTest.class.getResource("/assets/minecraft/post_effect/entity_outline.json").openConnection();
        var metadata = new Pack.Metadata(Component.literal("fixture"), PackCompatibility.COMPATIBLE, FeatureFlagSet.of(), List.of());
        var packs = new ArrayList<PackResources>();
        for (var path : List.of(Path.of(builtins.getJarFileURL().toURI()), archive)) {
            var location = new PackLocationInfo(path.getFileName().toString(), Component.literal("fixture"), PackSource.BUILT_IN, Optional.empty());
            packs.addAll(new FilePackResources.FileResourcesSupplier(path).openResources(location, metadata).toList());
        }
        try (var manager = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, packs)) {
            var prepare = ShaderManager.class.getDeclaredMethod("loadConfigs", ResourceManager.class);
            prepare.setAccessible(true);
            return (ShaderManager.Configs)prepare.invoke(null, manager);
        }
    }

    public static void main(String[] args) throws Exception {
        Path directory = Path.of(args[0]), pack = directory.resolve("outline.zip");
        try (var original = load(pack, false)) {
            assertEquals(Identifier.parse("minecraft:post/entity_sobel"), original.postChains().get(OUTLINE).passes().getFirst().fragmentShaderId());
            assertEquals(Identifier.parse("fixture:marker"), original.postChains().get(Identifier.parse("fixture:entity_outline")).passes().getFirst().fragmentShaderId());
        }
        var api = NativeEnvironment.Backend.valueOf(args[1]);
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), LoggerFactory.getLogger("outline"));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode())) {
            var device = new LucioraGpuDevice(runtime, renderer, true, directory);
            RenderSystem.initRenderThread();
            RenderSystem.initRenderer(device);
            try {
                var configs = load(pack, true);
                RenderSystem.setCurrentPipelineCache(new PipelineCache(new PipelineBuilder(device) {
                    @Override
                    public CompiledRenderPipeline.Pending compilePipeline(
                        RenderPipeline pipeline, RenderPassLayout.Subpass subpass,
                        ShaderSource source) {
                        return device.compilePipeline(pipeline, subpass, source, Runnable::run).join();
                    }
                }, configs));
                var projection = new Projection();
                projection.setupOrtho(0.1f, 1000, 2, 1, false);
                try (var buffer = new ProjectionMatrixBuffer("outline");
                     var chain = PostChain.load(configs.postChains().get(OUTLINE), null, LevelTargetBundle.OUTLINE_TARGETS, OUTLINE, projection, buffer)) {
                    render(device, chain);
                }
            } finally {
                RenderSystem.shutdownRenderer();
            }
        }
    }

    private static void render(LucioraGpuDevice device, PostChain chain) {
        var main = new TextureTarget("scene", 2, 1, GpuFormat.RGBA8_UNORM, GpuFormat.D32_FLOAT);
        var mask = new TextureTarget("outline", 2, 1, GpuFormat.RGBA8_UNORM, GpuFormat.D32_FLOAT);
        try (var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 1536)) {
            var encoder = device.createCommandEncoder();
            var graph = new FrameGraphBuilder();
            var targets = new LevelTargetBundle();
            targets.main = graph.importExternal("main", main);
            targets.entityOutline = graph.importExternal("outline", mask);
            var pre = graph.addPass("before world");
            targets.main = pre.readsAndWrites(targets.main);
            pre.executes(() -> encoder.clearColorTexture(main.getColorTexture(), new Vector4f(1, 0, 0, 1)));
            var world = graph.addPass("world");
            targets.main = world.readsAndWrites(targets.main);
            targets.entityOutline = world.readsAndWrites(targets.entityOutline);
            world.executes(() -> device.recordWorldNode(new TestRenderTarget(() -> "world").withColorAttachment(main.getColorTextureView()).withDepthAttachment(main.getDepthTextureView()).build(), Map.of(), null, WorldFrameGraph.MAIN, () -> {
                encoder.copyTextureToBuffer(main.getColorTexture(), read, 0, 0);
                encoder.clearColorTexture(main.getColorTexture(), new Vector4f(0, 0, 1, 1));
                encoder.clearColorTexture(mask.getColorTexture(), new Vector4f(0));
                var patch = new TestRenderTarget(() -> "outline pixel")
                    .withColorAttachment(mask.getColorTextureView(), Optional.of(new Vector4f(1)))
                    .withDepthAttachment(mask.getDepthTextureView(), OptionalDouble.of(0))
                    .build(new RenderPass.RenderArea(1, 0, 1, 1));
                try (var ignored = encoder.createRenderPass(patch)) {}
            }));
            var beforeChain = graph.addPass("before outline");
            beforeChain.reads(targets.main);
            beforeChain.disableCulling();
            beforeChain.executes(() -> encoder.copyTextureToBuffer(main.getColorTexture(), read, 512, 0));
            chain.addToFrame(graph, 2, 1, targets);
            var after = graph.addPass("after outline");
            after.reads(targets.main);
            after.disableCulling();
            after.executes(() -> encoder.copyTextureToBuffer(main.getColorTexture(), read, 1024, 0));
            var order = new ArrayList<String>();
            graph.execute(GraphicsResourceAllocator.UNPOOLED, new FrameGraphBuilder.Inspector() {
                @Override
                public void beforeExecutePass(String name) {
                    order.add(name);
                }
            });
            assertEquals(List.of("before world", "world", "before outline", "minecraft:entity_outline/0", "after outline"), order);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                int red = 0xff0000ff, blue = 0xffff0000, green = 0xff00ff00;
                int[] expected = {red, red, blue, blue, blue, green};
                for (int i = 0; i < expected.length; ++i)
                    assertEquals(expected[i], pixels.getInt(i / 2 * 512 + i % 2 * 4), "sample " + i);
            }
        } finally {
            mask.destroyBuffers();
            main.destroyBuffers();
        }
    }
}
