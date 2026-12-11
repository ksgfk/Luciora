package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNotSame;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.buffers.Std140Builder;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.renderpearl.TerrainTestPass;
import dev.luciora.harness.catalog.VanillaPipelineCatalog;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.CyclicBarrier;
import java.util.concurrent.Executor;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import net.minecraft.client.gui.GuiPipeline;
import net.minecraft.client.renderer.BindGroupLayouts;
import net.minecraft.client.renderer.RenderPassLayouts;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.client.renderer.pipeline.variant.EntityRenderPipelineVariant;
import net.minecraft.client.renderer.pipeline.variant.ItemRenderPipelineVariant;
import net.minecraft.resources.Identifier;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.joml.Vector4fc;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
import org.slf4j.LoggerFactory;
@Tag("native")
class NativeRenderPearlTest {
    @TempDir
    Path directory;

    static final class Sources extends VanillaTestShaders {
        Sources() {}
        Sources(Map<Identifier, String> overrides) {
            super(overrides);
        }
    }

    static final ShaderSource PUSH_SHADER = new ShaderSource() {
        public String getShader(Identifier id, ShaderType stage) {
            return stage == ShaderType.VERTEX ? "#version 450\nvoid main(){vec2 p=vec2((gl_VertexIndex<<1)&2,gl_VertexIndex&2);gl_Position=vec4(p*2.0-1.0,0.0,1.0);}" : "#version 450\nlayout(push_constant) uniform Push {vec4 tint;} pc;layout(location=0) out vec4 color;void main(){color=pc.tint;}";
        }
        public CachedIncludeSource getInclude(Identifier id) {
            return null;
        }
        public void close() {}
    };

    private static final ShaderSource MATRIX_SHADER = new ShaderSource() {
        public String getShader(Identifier id, ShaderType stage) {
            if (stage == ShaderType.VERTEX)
                return PUSH_SHADER.getShader(id, stage);
            return "#version 450\nlayout(push_constant, std430) uniform Push {mat2 tint;} pc;layout(location=0) out vec4 color;void main(){color=vec4(pc.tint[0],pc.tint[1]);}";
        }
        public CachedIncludeSource getInclude(Identifier id) {
            return null;
        }
        public void close() {}
    };

    static RenderPipeline.Builder pushPipeline() {
        var id = Identifier.parse("luciora:push");
        return RenderPipeline.builder().withLocation(Identifier.parse("luciora:test_push")).withVertexShader(id).withFragmentShader(id).withCull(false).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withColorTargetState(ColorTargetState.DEFAULT);
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void cachedOverrideAndPushConstantsReachEveryPixel(NativeEnvironment.Backend api) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var executor = Executors.newSingleThreadExecutor()) {
            var builder = pushPipeline();
            assertNull(TestPipelines.compile(device, builder.withPushConstantSize(4).build(), PUSH_SHADER, executor).join().finishCompile());
            var pipeline = builder.withPushConstantSize(16).build();
            var pending = TestPipelines.compile(device, pipeline, MATRIX_SHADER, executor).join();
            var wrongThread = executor.submit(() -> assertThrows(IllegalStateException.class, pending::finishCompile));
            wrongThread.get();
            try (var shader = Objects.requireNonNull(pending.finishCompile());
                 var texture = device.createTexture("push", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 4, 2, 1, 1);
                 var view = device.createTextureView(texture); var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 32)) {
                try (var depthShader = device.compilePipeline(pipeline, RenderPassLayouts.COLOR_DEPTH.subpass(0), MATRIX_SHADER, executor).join().finishCompile()) {
                    mixedTerrainViews(device, renderer, Objects.requireNonNull(depthShader));
                }
                var encoder = device.createCommandEncoder();
                var previousPass = encoder.createRenderPass(() -> "closed", RenderPassLayouts.COLOR_ONLY, view, Optional.empty());
                previousPass.setPipeline(shader);
                previousPass.close();
                try (var pass = encoder.createRenderPass(() -> "push", RenderPassLayouts.COLOR_ONLY, view, Optional.of(new Vector4f(0, 0, 0, 1)))) {
                    assertThrows(IllegalStateException.class, () -> previousPass.draw(3, 1, 0, 0));
                    assertThrows(IllegalStateException.class, () -> LucioraGpuDevice.activeTape(previousPass));
                    assertThrows(IllegalStateException.class, () -> LucioraGpuDevice.recordTerrainStage(previousPass, null, 0, null, null, false));
                    pass.setPipeline(shader);
                    var push = ByteBuffer.allocateDirect(16).order(ByteOrder.nativeOrder());
                    push.putFloat(4, 1f).putFloat(12, 1f);
                    pass.pushConstants(push);
                    pass.draw(3, 1, 0, 0);
                    pass.enableScissor(2, 0, 2, 2);
                    push.putFloat(4, 0f).putFloat(8, 1f);
                    pass.pushConstants(push);
                    pass.draw(3, 1, 0, 0);
                }
                encoder.copyTextureToBuffer(texture, read, 0, 0);
                try (var done = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(done.awaitCompletion(-1));
                }
                try (var mapped = read.slice().map(true, false)) {
                    for (int i = 0; i < 8; ++i)
                        assertEquals(i % 4 < 2 ? 0xff00ff00 : 0xffff0000, mapped.data().getInt(i * 4));
                }
            }
            var terrain = ChunkSectionLayer.SOLID.pipeline(true, false, false, false, null, false);
            try (var compiled = TestPipelines.compile(device, terrain, PUSH_SHADER, executor).join().finishCompile()) {
                assertNotNull(compiled);
            }
        }
    }

    static byte[] terrainQuad(int red) {
        var bytes = ByteBuffer.allocate(8 * 28).order(ByteOrder.nativeOrder());
        int[][] corners = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        for (int index : new int[] {0, 1, 2, 3, 3, 2, 1, 0}) {
            bytes.putFloat(corners[index][0]).putFloat(corners[index][1]).putFloat(.5f);
            bytes.putInt(0xff000000 | red).putFloat(.5f).putFloat(.5f).putInt(0x00f000f0);
        }
        return bytes.array();
    }

    private static void mixedTerrainViews(LucioraGpuDevice device, NativeRenderer renderer, CompiledRenderPipeline shader) {
        int width = 24, height = 6;
        try (var texture = device.createTexture("mixed", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, width, height, 1, 1);
             var depth = device.createTexture("z", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, width, height, 1, 1);
             var atlas = renderer.createTexture(1, 1, 1, NativeTexture.Format.RGBA8);
             var light = renderer.createTexture(1, 1, 1, NativeTexture.Format.RGBA8);
             var color = device.createTextureView(texture); var z = device.createTextureView(depth);
             var blocks = device.createTextureView(atlas); var lighting = device.createTextureView(light);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, width * height * 4)) {
            byte[] white = {-1, -1, -1, -1};
            atlas.upload(0, 0, 0, 1, 1, white);
            light.upload(0, 0, 0, 1, 1, white);
            var encoder = device.createCommandEncoder();
            var batch = TerrainTestPass.batch(device);
            var views = new CommandTape.TerrainView[height];
            var storageByView = new NativeFrameBuffer[height];
            for (int i = 0; i < height; ++i) {
                var f = NativeTestSupport.solidFrame(i + 1);
                f.meshes = List.of(new TerrainFixture.Mesh(i + 1, terrainQuad((i + 1) * 32), 8, 0));
                f.instances = List.of(new TerrainFixture.Instance(0, 0, 0, 0));
                f.visible = List.of(new TerrainFixture.Visible(i + 1, -1, 0, 0, 1));
                var storage = storageByView[i] = batch.acquireViewStorage();
                views[i] = batch.addView(storage, f.marshal(storage));
            }
            var desc = new TestRenderTarget(() -> "immediate and retained")
                           .withColorAttachment(color, Optional.of(new Vector4f(0, 0, 0, 1)))
                           .withDepthAttachment(z, OptionalDouble.of(0))
                           .build();
            var push = ByteBuffer.allocateDirect(16).order(ByteOrder.nativeOrder());
            push.putFloat(4, 1f).putFloat(12, 1f);
            try (var pass = encoder.createRenderPass(desc)) {
                pass.setPipeline(shader);
                pass.pushConstants(push);
                pass.enableScissor(0, 0, 8, height);
                pass.draw(3, 1, 0, 0);
            }
            var drawn = new TestRenderTarget(() -> "retained terrain views").withColorAttachment(color).withDepthAttachment(z).build();
            for (int y = 0; y < height; ++y) {
                int row = y;
                device.recordWorldNode(drawn, null, null, WorldFrameGraph.MAIN, () -> {
                    try (var pass = device.openWorldStage(drawn)) {
                        pass.enableScissor(8, row, 8, 1);
                        LucioraGpuDevice.recordTerrainStage(pass, views[height - 1 - row], 0,
                                                            new TextureViewAndSampler(blocks, sampler), new TextureViewAndSampler(lighting, sampler), false);
                    }
                });
            }
            try (var pass = encoder.createRenderPass(drawn)) {
                pass.setPipeline(shader);
                pass.pushConstants(push);
                pass.enableScissor(16, 0, 8, height);
                pass.draw(3, 1, 0, 0);
            }
            encoder.copyTextureToBuffer(texture, read, 0, 0);
            try (var done = encoder.createFence()) {
                encoder.submit();
                var next = TerrainTestPass.batch(device);
                var reused = next.acquireViewStorage();
                assertSame(storageByView[0], reused);
                var empty = NativeTestSupport.solidFrame(100);
                next.addView(reused, empty.marshal(reused));
                encoder.submit();
                assertTrue(done.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var data = mapped.data();
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x) {
                        int expected = x >= 8 && x < 16 ? 0xff000000 | ((height - y) * 32) : 0xff00ff00;
                        assertEquals(expected, data.getInt(4 * (y * width + x)), "pixel (" + x + "," + y + ")");
                    }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void preservesFragmentCoordinatesFacingAndSignedTexels(NativeEnvironment.Backend api) throws Exception {
        var layout = BindGroupLayout.builder().withUniform("Rows", UniformType.COMBINED_IMAGE_SAMPLER).withUniform("Faces", UniformType.TEXEL_BUFFER, GpuFormat.R8_SINT).build();
        var id = Identifier.parse("luciora:coordinates");
        var builder = RenderPipeline.builder().withLocation(id).withVertexShader(id).withFragmentShader(id).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withColorTargetState(ColorTargetState.DEFAULT);
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var sources = new Sources(); var executor = Executors.newSingleThreadExecutor()) {
            assertNull(TestPipelines.compile(device, builder.build(), sources, executor).join().finishCompile());
            var wrongLayout = BindGroupLayout.builder().withUniform("Rows", UniformType.COMBINED_IMAGE_SAMPLER).withUniform("Faces", UniformType.TEXEL_BUFFER, GpuFormat.R8_UINT).build();
            var wrong = RenderPipeline.builder().withLocation(id).withVertexShader(id).withFragmentShader(id).withBindGroupLayout(wrongLayout).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withColorTargetState(ColorTargetState.DEFAULT).build();
            assertNull(TestPipelines.compile(device, wrong, sources, executor).join().finishCompile());
            builder.withBindGroupLayout(layout);
            var backing = ByteBuffer.allocateDirect(3);
            backing.put(1, (byte)-7).position(1).limit(2);
            var draws = ByteBuffer.allocateDirect(32).order(ByteOrder.nativeOrder());
            var indexed = ByteBuffer.allocateDirect(40).order(ByteOrder.nativeOrder());
            for (int firstInstance = 0; firstInstance < 2; ++firstInstance) {
                draws.putInt(3).putInt(1).putInt(3).putInt(firstInstance);
                indexed.putInt(3).putInt(1).putInt(0).putInt(3).putInt(firstInstance);
            }
            draws.flip();
            indexed.flip();
            var indexData = ByteBuffer.allocateDirect(6).order(ByteOrder.nativeOrder()).putShort((short)0).putShort((short)1).putShort((short)2).flip();
            try (var both = TestPipelines.compile(device, builder.withCull(false).build(), sources, executor).join().finishCompile();
                 var front = TestPipelines.compile(device, builder.withCull(true).build(), sources, executor).join().finishCompile();
                 var commands = device.createBuffer(null, GpuBuffer.USAGE_INDIRECT_PARAMETERS, draws);
                 var indexedCommands = device.createBuffer(null, GpuBuffer.USAGE_INDIRECT_PARAMETERS, indexed);
                 var indices = device.createBuffer(null, GpuBuffer.USAGE_INDEX, indexData);
                 var image = renderer.createTexture(12, 2, 1, NativeTexture.Format.RGBA8);
                 var rows = device.createTextureView(image);
                 var faces = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER, backing);
                 var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
                 var target = device.createTexture("orientation", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 12, 2, 1, 1);
                 var view = device.createTextureView(target); var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 96)) {
                backing.put(1, (byte)0);
                var pixels = new byte[96];
                Arrays.fill(pixels, 48, 96, (byte)-1);
                image.upload(0, 0, 0, 12, 2, pixels);
                var encoder = device.createCommandEncoder();
                try (var pass = encoder.createRenderPass(() -> "fragment coordinates", RenderPassLayouts.COLOR_ONLY, view, Optional.of(new Vector4f(0, 0, 0, 1)))) {
                    for (int x = 0; x < 12; ++x) {
                        pass.setPipeline(x % 4 < 2 ? both : front);
                        pass.setUniform("Rows", rows, sampler);
                        pass.setUniform("Faces", faces);
                        pass.enableScissor(x, 0, 1, 2);
                        if (x < 4)
                            pass.draw(3, 1, 3, x % 2);
                        else if (x < 8)
                            pass.drawIndirect(commands.slice((x % 2) * 16, 16), 1);
                        else {
                            pass.setIndexBuffer(indices, IndexType.SHORT);
                            pass.drawIndexedIndirect(indexedCommands.slice((x % 2) * 20, 20), 1);
                        }
                    }
                }
                encoder.copyTextureToBuffer(target, read, 0, 0);
                try (var done = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(done.awaitCompletion(-1));
                }
                try (var mapped = read.slice().map(true, false)) {
                    for (int y = 0; y < 2; ++y)
                        for (int x = 0; x < 12; ++x) {
                            int expected = x % 4 == 3 ? 0xff000000 : 0xff00ff00 | (y * 255) | (x % 2 == 0 ? 0xff0000 : 0);
                            assertEquals(Integer.toHexString(expected), Integer.toHexString(mapped.data().getInt((12 * y + x) * 4)), "pixel (" + x + "," + y + ")");
                        }
                }
            }
        }
    }

    private static ByteBuffer spriteConstants(int mip) {
        var data = ByteBuffer.allocateDirect(176).order(ByteOrder.nativeOrder());
        data.position(16).limit(160);
        Std140Builder.intoBuffer(data.slice().order(ByteOrder.nativeOrder()))
            .putMat4f(new Matrix4f().ortho2D(0, 2, 0, 2))
            .putMat4f(new Matrix4f().scale(2, 2, 1))
            .putFloat(0)
            .putFloat(0)
            .putInt(mip);
        return data;
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void roundTripsUnalignedGpuTextureTransfer(NativeEnvironment.Backend api) throws IOException {
        var pixels = ByteBuffer.allocateDirect(5 * 4 * Integer.BYTES).order(ByteOrder.nativeOrder());
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 5; ++x)
                pixels.putInt(0xff000000 | (y << 4) | x);
        int bytes = 3 * 2 * Integer.BYTES;
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var source = device.createBuffer(null, GpuBuffer.USAGE_COPY_SRC, pixels.flip());
             var texture = device.createTexture("unaligned transfer", GpuTexture.USAGE_COPY_DST | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 3, 2, 1, 1);
             var intermediate = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_COPY_SRC, bytes + Integer.BYTES);
             var readback = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, bytes)) {
            var encoder = device.createCommandEncoder();
            encoder.copyBufferToTexture(source.slice(), 1, 1, 5, 4, texture, 0, 0, 3, 2, 0, 0);
            encoder.copyTextureToBuffer(texture, intermediate, Integer.BYTES, 0);
            encoder.copyToBuffer(intermediate.slice(Integer.BYTES, bytes), readback.slice());
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = readback.slice().map(true, false)) {
                for (int y = 0; y < 2; ++y)
                    for (int x = 0; x < 3; ++x)
                        assertEquals(0xff000000 | ((y + 1) << 4) | (x + 1), mapped.data().getInt((3 * y + x) * Integer.BYTES));
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void samplesTheRequestedSpriteMipFromInitialUniformData(NativeEnvironment.Backend api) throws IOException {
        var mipOne = spriteConstants(1);
        var mipZero = spriteConstants(0);
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var sources = new Sources(); var executor = Executors.newSingleThreadExecutor();
             var shader = TestPipelines.compile(device, RenderPipelines.ANIMATE_SPRITE_BLIT, sources, executor).join().finishCompile();
             var image = renderer.createTexture(4, 4, 2, NativeTexture.Format.RGBA8);
             var full = device.createTextureView(image); var sub = device.createTextureView(image, 1, 1);
             var target = device.createTexture("atlas", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 4, 4, 1, 2);
             var output = device.createTextureView(target, 1, 1);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var original = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM, mipOne);
             var relative = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM, mipZero);
             var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 16)) {
            while (mipOne.hasRemaining())
                mipOne.put((byte)0);
            while (mipZero.hasRemaining())
                mipZero.put((byte)0);
            var red = ByteBuffer.allocate(64).order(ByteOrder.nativeOrder());
            var green = ByteBuffer.allocate(16).order(ByteOrder.nativeOrder());
            while (red.hasRemaining())
                red.putInt(0xff0000ff);
            while (green.hasRemaining())
                green.putInt(0xff00ff00);
            image.upload(0, 0, 0, 4, 4, red.array());
            image.upload(1, 0, 0, 2, 2, green.array());
            var encoder = device.createCommandEncoder();
            for (int batch = 0; batch < 3; ++batch) {
                for (int column = 0; column < 2; ++column) {
                    if (batch == 2 && column == 1) {
                        var blue = ByteBuffer.allocateDirect(16).order(ByteOrder.nativeOrder());
                        while (blue.hasRemaining())
                            blue.putInt(0xffff0000);
                        encoder.writeToTexture(image, blue.flip(), 1, 0, 0, 0, 2, 2);
                    }
                    Optional<Vector4fc> clear = column == 0 ? Optional.of(new Vector4f(0)) : Optional.empty();
                    try (var pass = encoder.createRenderPass(() -> "sprite mips", RenderPassLayouts.COLOR_ONLY, output, clear)) {
                        pass.setPipeline(shader);
                        pass.setUniform("Sprite", column == 0 ? full : sub, sampler);
                        pass.setUniform("SpriteAnimationInfo", column == 0 ? original : relative);
                        pass.enableScissor(column, 0, 1, 2);
                        pass.draw(6, 1, 0, 0);
                    }
                }
                encoder.copyTextureToBuffer(target, read, 0, 1);
                try (var fence = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(fence.awaitCompletion(-1));
                }
                try (var mapped = read.slice().map(true, false)) {
                    for (int i = 0; i < 4; ++i) {
                        int expected = batch == 2 && i % 2 == 1 ? 0xffff0000 : 0xff00ff00;
                        assertEquals(expected, mapped.data().getInt(4 * i), "sprite batch " + batch + " pixel " + i);
                    }
                }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void interpolatesAtlasFramesFromNonzeroFirstVertexAfterShaderOverride(NativeEnvironment.Backend api) throws IOException {
        var pipeline = RenderPipelines.ANIMATE_SPRITE_INTERPOLATE;
        var vertex = pipeline.getShaders().get(ShaderType.VERTEX);
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var sources = new Sources();
             var override = new Sources(Map.of(vertex.withPrefix("shaders/").withSuffix(ShaderType.VERTEX.getExtension()), sources.getShader(vertex, ShaderType.VERTEX) + "\n// GLSL atlas override\n"));
             var baked = TestPipelines.compile(device, pipeline, sources, Runnable::run).join().finishCompile();
             var translated = TestPipelines.compile(device, pipeline, override, Runnable::run).join().finishCompile();
             var current = renderer.createTexture(1, 1, 1, NativeTexture.Format.RGBA8); var currentView = device.createTextureView(current);
             var next = renderer.createTexture(1, 1, 1, NativeTexture.Format.RGBA8); var nextView = device.createTextureView(next);
             var target = device.createTexture("sprite animation", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 4, 1, 1, 1);
             var output = device.createTextureView(target);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var info = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM, spriteConstants(0));
             var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 16)) {
            current.upload(0, 0, 0, 1, 1, new byte[] {(byte)200, 0, 0, -1});
            next.upload(0, 0, 0, 1, 1, new byte[] {0, (byte)200, 0, -1});
            var encoder = device.createCommandEncoder();
            try (var pass = encoder.createRenderPass(() -> "atlas interpolation", RenderPassLayouts.COLOR_ONLY, output, Optional.of(new Vector4f(0)))) {
                for (int x = 0; x < 4; ++x) {
                    pass.setPipeline(x < 2 ? baked : translated);
                    pass.setUniform("SpriteAnimationInfo", info);
                    pass.setUniform("CurrentSprite", currentView, sampler);
                    pass.setUniform("NextSprite", nextView, sampler);
                    pass.enableScissor(x, 0, 1, 1);
                    int progress = x % 2 == 0 ? 250 : 750;
                    pass.draw(6, 1, progress << 3, 0);
                }
            }
            encoder.copyTextureToBuffer(target, read, 0, 0);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                for (int x = 0; x < 4; ++x)
                    assertEquals(x % 2 == 0 ? 0xff003296 : 0xff009632, mapped.data().getInt(4 * x), "sprite pixel " + x);
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void hdrUiUsesTheMirrorOnceForVignetteAndCrosshair(NativeEnvironment.Backend api) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), LoggerFactory.getLogger("hdr-ui"));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var sources = new Sources();
             var vignette = device.compilePipeline(GuiPipeline.VIGNETTE.pipeline(), RenderPassLayouts.COLOR_DEPTH.subpass(0), sources, Runnable::run).join().finishCompile();
             var crosshair = device.compilePipeline(GuiPipeline.CROSSHAIR.pipeline(), RenderPassLayouts.COLOR_DEPTH.subpass(0), sources, Runnable::run).join().finishCompile();
             var projection = NativeWorldFeaturesTest.makeUbo(device, 64, b -> b.putMat4f(new Matrix4f()));
             var transforms = NativeWorldFeaturesTest.makeUbo(device, 192, b -> b.putMat4f(new Matrix4f()).putMat4f(new Matrix4f()).putVec4(1, 1, 1, 1).putVec3(0, 0, 0));
             var white = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, guiTriangle(true, 0xffffffff));
             var gray = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, guiTriangle(true, 0xff808080));
             var image = renderer.createTexture(1, 1, 1, NativeTexture.Format.RGBA8); var imageView = device.createTextureView(image);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var color = device.createTexture("SDR mirror", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST,
                                              GpuFormat.RGBA8_UNORM, 3, 1, 1, 1);
             var depth = device.createTexture("GUI depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 3, 1, 1, 1);
             var depthView = device.createTextureView(depth);
             var mirror = device.createTextureView(color);
             var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 2048)) {
            assertNotNull(vignette);
            assertNotNull(crosshair);
            image.upload(0, 0, 0, 1, 1, new byte[] {-1, -1, -1, -1});
            var encoder = device.createCommandEncoder();
            var descriptor = new TestRenderTarget(() -> "HDR UI").withColorAttachment(mirror).withDepthAttachment(depthView, OptionalDouble.of(0)).build();
            for (int frame = 0; frame < 3; ++frame) {
                encoder.clearColorTexture(color, new Vector4f(.6f, .4f, .2f, 1));
                boolean draw = frame != 1;
                boolean blur = frame == 2;
                device.renderHdrUi(mirror, () -> {
                    if (!draw)
                        return;
                    try (var pass = encoder.createRenderPass(descriptor)) {
                        for (int i = 0; i < 2; ++i) {
                            pass.setPipeline(i == 0 ? vignette : crosshair);
                            pass.setUniform("Projection", projection);
                            pass.setUniform("DynamicTransforms", transforms);
                            pass.setUniform("Sampler0", imageView, sampler);
                            pass.enableScissor(i, 0, 1, 1);
                            pass.setVertexBuffer(0, i == 0 ? gray.slice() : white.slice());
                            pass.draw(3, 1, 0, 0);
                        }
                    }
                    if (blur) {
                        device.processUiEffect(() -> {
                            encoder.copyTextureToBuffer(color, read, 1536, 0);
                            try (var pass = encoder.createRenderPass(() -> "post", RenderPassLayouts.COLOR_ONLY, mirror, Optional.of(new Vector4f(0, 1, 0, 1)))) {
                                // The clear simulates a post chain replacing the main image.
                            }
                        });
                    }
                });
                encoder.copyTextureToBuffer(color, read, frame * 512, 0);
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                int[] expected = {
                    0xff19334c, 0xffcc9966, 0xff336699, // HUD
                    0xff336699, 0xff336699, 0xff336699, // next frame without UI
                    0xff00ff00, 0xff00ff00, 0xff00ff00, // effect output without a second copy of the HUD
                    0xff19334c, 0xffcc9966, 0xff336699  // effect input
                };
                for (int i = 0; i < expected.length; ++i) {
                    int pixel = pixels.getInt(i / 3 * 512 + i % 3 * 4);
                    for (int shift = 0; shift < 32; shift += 8)
                        assertEquals(expected[i] >>> shift & 255, pixel >>> shift & 255, 1, "pixel " + i + " channel " + shift);
                }
            }
        }
    }

    private static ByteBuffer guiTriangle(boolean textured, int color) {
        var data = ByteBuffer.allocateDirect(3 * (textured ? 24 : 16)).order(ByteOrder.nativeOrder());
        for (float[] xy : new float[][] {{-1, -1}, {3, -1}, {-1, 3}}) {
            data.putFloat(xy[0]).putFloat(xy[1]).putFloat(0);
            if (textured)
                data.putFloat(xy[0]).putFloat(0.5f);
            data.putInt(color);
        }
        return data.flip();
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void guiReplacementUsesItsActiveUniformGroup(NativeEnvironment.Backend api) throws Exception {
        String descriptor = """
            {"id":"luciora:gui","passes":[{"lightMode":"luciora:immediate","source":"gui.hlsl"}]}
            """;
        String hlsl = """
            #include <core/platform.hlsli>
            #pragma radray_keyword_group TEXTURE "SOLID" "SAMPLED"
            #include <common/lc_target.hlsli>
            VK_BINDING(6,2) cbuffer DynamicTransforms : register(b6,space2) { float4 Tint; };
            [shader("vertex")] float4 VSMain(float3 pos:TEXCOORD0):SV_Position { return lcTargetClip(float4(pos,1)); }
            [shader("pixel")] float4 PSMain():SV_Target0 { return Tint; }
            """;
        var pipeline = GuiPipeline.DEFAULT.pipeline();
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), LoggerFactory.getLogger("gui-layout"));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var vanilla = new Sources()) {
            var pack = env.compileShaderPack(descriptor, Map.of("gui.hlsl", hlsl.getBytes(StandardCharsets.UTF_8)), List.of(), directory.resolve("gui.lcsp"));
            device.replaceShaderPacks(List.of(pack));
            try (var shader = TestPipelines.compile(device, pipeline, vanilla, Runnable::run).join().finishCompile();
                 var tint = NativeWorldFeaturesTest.makeUbo(device, 16, b -> b.putVec4(0, 1, 0, 1));
                 var vertices = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, guiTriangle(false, 0xff0000ff));
                 var target = device.createTexture("GUI override", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1);
                 var view = device.createTextureView(target); var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 4)) {
                assertNotNull(shader);
                var encoder = device.createCommandEncoder();
                try (var pass = encoder.createRenderPass(() -> "GUI override", RenderPassLayouts.COLOR_ONLY, view, Optional.of(new Vector4f(1, 0, 0, 1)))) {
                    pass.setPipeline(shader);
                    pass.setUniform("DynamicTransforms", tint);
                    pass.setVertexBuffer(0, vertices.slice());
                    pass.draw(3, 1, 0, 0);
                }
                encoder.copyTextureToBuffer(target, read, 0, 0);
                try (var fence = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(fence.awaitCompletion(-1));
                }
                try (var mapped = read.slice().map(true, false)) {
                    assertEquals(0xff00ff00, mapped.data().order(ByteOrder.LITTLE_ENDIAN).getInt(0));
                }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void glslIncludesAndSharedUniformsSurviveDiskReload(NativeEnvironment.Backend api) throws Exception {
        var id = Identifier.parse("fixture:gui");
        var pipeline = TestPipelines.copy(GuiPipeline.DEFAULT.pipeline()).withLocation(id).withVertexShader(id).withFragmentShader(id).withShaderDefine("TINT").withColorTargetState(ColorTargetState.DEFAULT).withCull(false).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).build();
        String header = "layout(std140) uniform DynamicTransforms { mat4 transform; vec4 tint; };\n";
        var leaf = Identifier.parse("fixture:shaders/include/leaf.glsl");
        var files = new HashMap<>(Map.of(
            Identifier.parse("fixture:shaders/gui.vsh"), """
                #version 450
                #include <fixture:block.glsl>
                layout(location=3) in vec3 Position;
                layout(location=7) in vec4 Color;
                layout(location=5) out vec4 varyingColor;
                void main(){ gl_Position=transform*vec4(Position,1); varyingColor=Color; }
                """,
            Identifier.parse("fixture:shaders/gui.fsh"), """
                #version 450
                #include <fixture:block.glsl>
                #ifdef TINT
                #include <fixture:tint.glsl>
                #else
                #include <fixture:missing.glsl>
                #endif
                layout(location=5) in vec4 interpolated;
                layout(location=0) out vec4 FragColor;
                void main(){ FragColor=interpolated*tint*CHANNEL; }
                """,
            Identifier.parse("fixture:shaders/include/block.glsl"), header,
            Identifier.parse("fixture:shaders/include/tint.glsl"), "#include <fixture:leaf.glsl>\n",
            leaf, "#define CHANNEL vec4(1,0,0,1)\n"));
        Path cache = directory.resolve(".luciora/shader-cache/v6");
        var payload = NativeTestSupport.locate(directory);
        for (int run = 0; run < 4; ++run) {
            if (run == 2) {
                try (var archives = Files.list(cache)) {
                    Files.write(archives.findFirst().orElseThrow(), new byte[] {1, 2, 3});
                }
            }
            if (run == 3)
                files.put(leaf, "#define CHANNEL vec4(0,1,0,1)\n");
            try (var env = new NativeEnvironment(payload, api, NativeTestSupport.validation(), LoggerFactory.getLogger("glsl-include-test"));
                 var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
                 var device = new LucioraGpuDevice(runtime, renderer, true, directory); var sources = new Sources(files);
                 var shader = TestPipelines.compile(device, pipeline, sources, Runnable::run).join().finishCompile();
                 var ubo = NativeWorldFeaturesTest.makeUbo(device, 80, b -> b.putMat4f(new Matrix4f()).putVec4(1f / 3, 2f / 3, 1, 1));
                 var vertices = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, guiTriangle(false, 0xffffffff));
                 var target = device.createTexture("GLSL", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 2, 1, 1, 1);
                 var view = device.createTextureView(target); var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 8)) {
                assertNotNull(shader);
                var encoder = device.createCommandEncoder();
                try (var pass = encoder.createRenderPass(() -> "shared uniform", RenderPassLayouts.COLOR_ONLY, view, Optional.of(new Vector4f(0, 0, 1, 1)))) {
                    pass.setPipeline(shader);
                    pass.setUniform("DynamicTransforms", ubo);
                    pass.setVertexBuffer(0, vertices.slice());
                    pass.draw(3, 1, 0, 0);
                }
                encoder.copyTextureToBuffer(target, read, 0, 0);
                try (var fence = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(fence.awaitCompletion(-1));
                }
                try (var mapped = read.slice().map(true, false)) {
                    int expected = run == 3 ? 0xff00aa00 : 0xff000055;
                    for (int offset : List.of(0, 4))
                        assertEquals(expected, mapped.data().order(ByteOrder.LITTLE_ENDIAN).getInt(offset));
                }
                try (var archives = Files.list(cache)) {
                    assertEquals(run == 3 ? 2 : 1, archives.filter(p -> p.toString().endsWith(".zip")).count());
                }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void guiFamilySamplesModulatesAndDiscards(NativeEnvironment.Backend api) throws Exception {
        // Copies of vanilla pipelines are custom GLSL and would bypass the SRP catalog under test.
        var solid = GuiPipeline.DEFAULT.pipeline();
        var textured = GuiPipeline.TEXTURED.pipeline();
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), LoggerFactory.getLogger("gui-test"));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var sources = new Sources(); var executor = Executors.newSingleThreadExecutor();
             var solidPipeline = TestPipelines.compile(device, solid, sources, executor).join().finishCompile();
             var texturePipeline = TestPipelines.compile(device, textured, sources, executor).join().finishCompile();
             var projection = NativeWorldFeaturesTest.makeUbo(device, 64, b -> b.putMat4f(new Matrix4f()));
             var transforms = NativeWorldFeaturesTest.makeUbo(device, 192, b -> b.putMat4f(new Matrix4f()).putMat4f(new Matrix4f()).putVec4(0.5f, 1, 0.5f, 1).putVec3(0, 0, 0));
             var opaque = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, guiTriangle(false, 0xff8040c0));
             var transparent = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, guiTriangle(false, 0x008040c0));
             var sampled = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, guiTriangle(true, 0xff8040c0));
             var image = renderer.createTexture(2, 1, 1, NativeTexture.Format.RGBA8); var imageView = device.createTextureView(image);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var target = device.createTexture("GUI", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 4, 1, 1, 1);
             var view = device.createTextureView(target); var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 16)) {
            assertNotNull(solidPipeline);
            assertNotNull(texturePipeline);
            device.replaceShaderPacks(List.of());
            assertNull(TestPipelines.compile(device, solid, sources, executor).join().finishCompile());
            assertNull(TestPipelines.compile(device, textured, sources, executor).join().finishCompile());
            image.upload(0, 0, 0, 2, 1, new byte[] {(byte)128, -1, 0, -1, -1, -1, -1, 0});
            var encoder = device.createCommandEncoder();
            try (var pass = encoder.createRenderPass(() -> "GUI variants", RenderPassLayouts.COLOR_ONLY, view, Optional.of(new Vector4f(1, 0, 1, 1)))) {
                pass.setPipeline(solidPipeline);
                pass.setUniform("Projection", projection);
                pass.setUniform("DynamicTransforms", transforms);
                pass.enableScissor(0, 0, 1, 1);
                pass.setVertexBuffer(0, opaque.slice());
                pass.draw(3, 1, 0, 0);
                pass.enableScissor(1, 0, 1, 1);
                pass.setVertexBuffer(0, transparent.slice());
                pass.draw(3, 1, 0, 0);
                pass.setPipeline(texturePipeline);
                pass.setUniform("Projection", projection);
                pass.setUniform("DynamicTransforms", transforms);
                pass.setUniform("Sampler0", imageView, sampler);
                pass.enableScissor(2, 0, 2, 1);
                pass.setVertexBuffer(0, sampled.slice());
                pass.draw(3, 1, 0, 0);
            }
            encoder.copyTextureToBuffer(target, read, 0, 0);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var pixels = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                assertEquals(0xff404060, pixels.getInt(0), () -> String.format("GUI readback %08x %08x %08x %08x", pixels.getInt(0), pixels.getInt(4), pixels.getInt(8), pixels.getInt(12)));
                assertEquals(0xffff00ff, pixels.getInt(4));
                assertEquals(0xff004030, pixels.getInt(8));
                assertEquals(0xffff00ff, pixels.getInt(12));
            }
        }
    }

    static ByteBuffer constants(boolean green) {
        var bytes = ByteBuffer.allocateDirect(256).order(ByteOrder.nativeOrder());
        for (int i = 0; i < 4; ++i) {
            bytes.putFloat(20 * i, 1);
            bytes.putFloat(64 + 20 * i, 1);
        }
        for (int i = 0; i < 4; ++i)
            bytes.putFloat(128 + 4 * i, green && i != 1 && i != 3 ? 0 : 1);
        return bytes;
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void fastTrackRequiresOriginalPipelineAndActiveResourceOwners(NativeEnvironment.Backend api) throws Exception {
        var original = RenderPipelines.entity(new RenderPipelines.EntityParameters(EntityRenderPipelineVariant.SOLID, null));
        var clone = TestPipelines.copy(RenderPipelines.entity(new RenderPipelines.EntityParameters(EntityRenderPipelineVariant.SOLID, null))).withLocation(original.getLocation()).withBindGroupLayout(BindGroupLayouts.SAMPLER1).withColorTargetState(ColorTargetState.DEFAULT).build();
        var nestedBounds = Identifier.withDefaultNamespace("shaders/include/oit_depth_bounds.glsl");
        var bounds = RenderPipelines.entity(new RenderPipelines.EntityParameters(EntityRenderPipelineVariant.TRANSLUCENT, OitStage.DEPTH_BOUNDS));
        var accumulation = RenderPipelines.entity(new RenderPipelines.EntityParameters(EntityRenderPipelineVariant.TRANSLUCENT, OitStage.ACCUMULATE));
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, true, NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var vanilla = new Sources();
             var identical = new Sources(Map.of(nestedBounds, vanilla.load(nestedBounds, "include/oit_depth_bounds.glsl")));
             var inactive = new Sources(Map.of(nestedBounds, "#error inactive header must not be read"));
             var executor = Executors.newSingleThreadExecutor()) {
            try (var a = TestPipelines.compile(device, original, vanilla, executor).join().finishCompile();
                 var b = TestPipelines.compile(device, clone, vanilla, executor).join().finishCompile()) {
                assertNotNull(a);
                assertNotNull(b);
                assertTrue(device.supportsInstanced(original, "entity"));
                assertFalse(device.supportsInstanced(clone, "entity"));
            }
            try (var a = TestPipelines.compile(device, bounds, identical, executor).join().finishCompile();
                 var b = TestPipelines.compile(device, accumulation, inactive, executor).join().finishCompile()) {
                assertNotNull(a);
                assertNotNull(b);
                assertFalse(device.supportsInstanced(bounds, "entity"));
                assertTrue(device.supportsInstanced(accumulation, "entity"));
            }
            try (var restored = TestPipelines.compile(device, bounds, vanilla, executor).join().finishCompile()) {
                assertNotNull(restored);
                assertTrue(device.supportsInstanced(bounds, "entity"));
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void registersVanillaPipelinesAndReplaysDrawsThroughTheFrontend(NativeEnvironment.Backend api) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var sources = new Sources(); var executor = Executors.newSingleThreadExecutor()) {
            var limits = device.getDeviceInfo().limits();
            assertTrue(limits.maxMemoryAllocationSize() > 0);
            assertTrue(limits.maxTextureSizeForFormat(GpuFormat.RGBA8_UNORM) >= 1024);
            var gate = new CountDownLatch(1);
            var owner = Thread.currentThread();
            var witnessed = new AtomicBoolean();
            ShaderSource checked = new ShaderSource() {
                public String getShader(Identifier id, ShaderType stage) {
                    assertNotSame(owner, Thread.currentThread());
                    witnessed.set(true);
                    return sources.getShader(id, stage);
                }
                public CachedIncludeSource getInclude(Identifier id) {
                    return sources.getInclude(id);
                }
                public void close() {}
            };
            var future = TestPipelines.compile(device, GuiPipeline.DEFAULT.pipeline(), checked, task -> executor.execute(() -> {
                try {
                    if (!gate.await(5, TimeUnit.SECONDS))
                        throw new AssertionError("Owner blocked in compilePipeline");
                } catch (InterruptedException e) {
                    throw new AssertionError(e);
                }
                task.run();
            }));
            try {
                assertFalse(future.isDone());
            } finally {
                gate.countDown();
            }
            try (var compiled = future.join().finishCompile()) {
                assertNotNull(compiled);
                assertTrue(witnessed.get());
            }
            var variants = List.of(GuiPipeline.TEXTURED.pipeline(), GuiPipeline.TEXTURED_PREMULTIPLIED_ALPHA.pipeline(),
                                   RenderPipelines.item(new RenderPipelines.ItemParameters(ItemRenderPipelineVariant.TRANSLUCENT_GLINT, OitStage.DEPTH_BOUNDS)), RenderPipelines.item(new RenderPipelines.ItemParameters(ItemRenderPipelineVariant.TRANSLUCENT_GLINT_SPECIAL, OitStage.DEPTH_BOUNDS)), RenderPipelines.clouds(new RenderPipelines.CloudParameters(true)));
            try (var parallel = Executors.newFixedThreadPool(variants.size())) {
                var ready = new CyclicBarrier(variants.size());
                Executor startTogether = task -> parallel.execute(() -> {
                    try {
                        ready.await(10, TimeUnit.SECONDS);
                    } catch (Exception failure) {
                        throw new AssertionError(failure);
                    }
                    task.run();
                });
                var futures = variants.stream().map(p -> TestPipelines.compile(device, p, sources, startTogether)).toList();
                for (int i = variants.size() - 1; i >= 0; --i) {
                    try (var compiled = (FrontendRenderPipeline)
                                            futures.get(i)
                                                .get(15, TimeUnit.SECONDS)
                                                .finishCompile()) {
                        assertNotNull(compiled);
                        assertEquals(variants.get(i).getColorTargetStates(), compiled.colorTargetStates());
                        var bindings = variants.get(i).getVertexFormatBindings();
                        for (int slot = 0; slot < bindings.size(); ++slot)
                            assertEquals(bindings.get(slot) != null, compiled.usedVertexBufferSlots().contains(slot));
                        if (i == 2 || i == 3)
                            assertEquals(i == 2 ? 36 : 44, bindings.getFirst().getVertexSize());
                        if (i == 4) {
                            assertTrue(compiled.uniformIndices().containsKey("CloudInfo"));
                            assertTrue(compiled.uniformIndices().containsKey("CloudFaces"));
                            assertNotEquals(compiled.uniformIndices().getInt("CloudInfo"), compiled.uniformIndices().getInt("CloudFaces"));
                        }
                    }
                }
            }
            for (var entry : VanillaPipelineCatalog.create().entries()) {
                var pipe = entry.pipeline();
                if (pipe.getPolygonMode() == PolygonMode.WIREFRAME && !device.getDeviceInfo().features().wireframeFillMode())
                    continue;
                var pending = TestPipelines.compile(device, pipe, sources, executor).join();
                try (var compiled = pending.finishCompile()) {
                    assertNotNull(compiled, entry.names().toString());
                } catch (RuntimeException error) {
                    throw new AssertionError(entry.names().toString(), error);
                }
            }
            var pipeline = TestPipelines.copy(GuiPipeline.DEFAULT.pipeline()).withLocation(Identifier.parse("luciora:test_gui")).withCull(false).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).build();
            var vertices = ByteBuffer.allocateDirect(64).order(ByteOrder.nativeOrder());
            vertices.position(8);
            for (float[] xy : new float[][] {{-1, -1}, {3, -1}, {-1, 3}})
                vertices.putFloat(xy[0]).putFloat(xy[1]).putFloat(0).putInt(-1);
            vertices.limit(vertices.position()).position(8);
            try (var shader = TestPipelines.compile(device, pipeline, sources, executor).join().finishCompile();
                 var texture = device.createTexture("draw", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 8, 4, 1, 1);
                 var target = device.createTextureView(texture);
                 var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 128);
                 var vb = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices);
                 var cb = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM, constants(true));
                 var pool = device.createTimestampQueryPool(1)) {
                var encoder = device.createCommandEncoder();
                while (vertices.hasRemaining())
                    vertices.put((byte)0);
                assertSame(encoder, device.createCommandEncoder());
                try (var p = encoder.createRenderPass(() -> "partial", RenderPassLayouts.COLOR_ONLY, target, Optional.of(new Vector4f(1, 0, 0, 1)))) {
                    assertThrows(IllegalStateException.class, encoder::submit);
                    p.setPipeline(shader);
                    p.setVertexBuffer(0, vb.slice());
                    p.setUniform("DynamicTransforms", cb);
                    p.setUniform("Projection", cb);
                    p.enableScissor(1, 1, 2, 2);
                    p.draw(3, 1, 0, 0);
                    p.writeTimestamp(pool, 0);
                }

                encoder.copyTextureToBuffer(texture, read, 0, 0);
                try (var fence = encoder.createFence()) {
                    encoder.submit();
                    assertTrue(fence.awaitCompletion(-1));
                }
                assertTrue(pool.getValue(0).isPresent());
                try (var mapped = read.slice().map(true, false)) {
                    for (int y = 0; y < 4; ++y)
                        for (int x = 0; x < 8; ++x)
                            assertEquals(x >= 1 && x <= 2 && y >= 1 && y <= 2 ? 0xff00ff00 : 0xff0000ff, mapped.data().getInt((8 * y + x) * 4));
                }
                var half = ByteBuffer.allocateDirect(6 * 16).order(ByteOrder.nativeOrder());
                for (float[] xy : new float[][] {{-1, -1}, {0, -1}, {0, 1}, {0, 1}, {-1, 1}, {-1, -1}})
                    half.putFloat(xy[0]).putFloat(xy[1]).putFloat(0).putInt(-1);
                try (var left = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, half.flip())) {
                    try (var clear = encoder.createRenderPass(() -> "reset", RenderPassLayouts.COLOR_ONLY, target, Optional.of(new Vector4f(0, 0, 1, 1)))) {
                    }
                    var partial = new TestRenderTarget(() -> "adjacent logical passes")
                                      .withColorAttachment(target, Optional.empty())
                                      .build(new RenderPass.RenderArea(1, 1, 4, 2));
                    for (int i = 0; i < 2; ++i)
                        try (var p = encoder.createRenderPass(partial)) {
                            p.setPipeline(shader);
                            p.setVertexBuffer(0, left.slice());
                            p.setUniform("DynamicTransforms", cb);
                            p.setUniform("Projection", cb);
                            if (i == 0)
                                p.enableScissor(1, 1, 1, 1);
                            p.draw(6, 1, 0, 0);
                        }
                    encoder.copyTextureToBuffer(texture, read, 0, 0);
                    try (var fence = encoder.createFence()) {
                        encoder.submit();
                        assertTrue(fence.awaitCompletion(-1));
                    }
                    try (var mapped = read.slice().map(true, false)) {
                        for (int y = 0; y < 4; ++y)
                            for (int x = 0; x < 8; ++x)
                                assertEquals(x >= 1 && x < 4 && y >= 1 && y < 3 ? 0xff00ff00 : 0xffff0000, mapped.data().getInt(4 * (8 * y + x)));
                    }
                }
                try (var oversized = device.createFenceRotatedBuffer(GpuBuffer.USAGE_VERTEX | GpuBuffer.USAGE_MAP_WRITE,
                                                                     (16L << 20) + 48, NativeBuffer.WriteSource.TRANSIENT);
                     var fence = encoder.createFence()) {
                    try (var mapped = oversized.map(0, 48, false, true)) {
                        var bytes = mapped.data();
                        for (float[] xy : new float[][] {{-1, -1}, {3, -1}, {-1, 3}})
                            bytes.putFloat(xy[0]).putFloat(xy[1]).putFloat(0).putInt(-1);
                    }
                    try (var p = encoder.createRenderPass(() -> "restore default scissor", RenderPassLayouts.COLOR_ONLY, target, Optional.empty())) {
                        p.setPipeline(shader);
                        p.setVertexBuffer(0, oversized.slice(0, 48));
                        p.setUniform("DynamicTransforms", cb);
                        p.setUniform("Projection", cb);
                        p.draw(3, 1, 0, 0);
                    }
                    encoder.copyTextureToBuffer(texture, read, 0, 0);
                    shader.close();
                    vb.close();
                    cb.close();
                    target.close();
                    texture.close();
                    encoder.submit();
                    oversized.close();
                    assertTrue(fence.awaitCompletion(-1));
                }
                try (var mapped = read.slice().map(true, false)) {
                    for (int i = 0; i < 32; ++i)
                        assertEquals(0xff00ff00, mapped.data().getInt(i * 4));
                }
            }
        }
    }
}
