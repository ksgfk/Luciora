package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.vertex.UberGpuBuffer;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.terrain.NoopTerrainStagingBuffer;
import dev.luciora.client.terrain.TerrainVertexAddresses;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.OptionalDouble;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.resources.Identifier;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
import org.slf4j.LoggerFactory;

@Tag("native")
class NativeTerrainOverrideTest {
    @TempDir
    Path directory;

    private static void compareMinecraftAllocations(LucioraGpuDevice device) {
        var logical = new TerrainVertexAddresses<Integer>(512, 28);
        try (var staging = new NoopTerrainStagingBuffer();
             var vanilla = new UberGpuBuffer<Integer>("reference vertex heap", GpuBuffer.USAGE_VERTEX, 512, 28, staging);
             var uploader = staging.startUploading(device.createCommandEncoder())) {
            for (int key : List.of(1, 2, 3, 2, 4)) {
                if (key == 4) {
                    vanilla.removeAllocation(1);
                    logical.remove(1);
                }
                int bytes = key == 3 ? 336 : 112;
                assertTrue(vanilla.addAllocation(key, null, ByteBuffer.allocate(bytes)));
                boolean resized = vanilla.uploadStagedAllocations(device, uploader);
                logical.remove(key);
                int base = logical.allocate(key, bytes);
                assertEquals(vanilla.getAllocation(key).getOffsetFromHeap() / 28, base);
                assertEquals(resized, logical.finishDrain());
            }
        }
    }

    private static String terrainVertex(String body) {
        try (var source = new VanillaTestShaders()) {
            var vertex = source.getShader(Identifier.parse("minecraft:core/terrain"), ShaderType.VERTEX);
            return vertex.substring(0, vertex.indexOf("layout(location = 0) out")) +
                vertex.substring(vertex.indexOf("vec3 unpackPosition"), vertex.indexOf("void main()"))
                    .replace("return VertexData(position,", "return VertexData(position + vec3(17, 0, 0),") + body;
        }
    }

    private static TerrainFixture.Mesh packedPositions(int id, byte[] vertices, int layer) {
        int count = vertices.length / 28;
        var packed = ByteBuffer.allocate(count * 40).order(ByteOrder.nativeOrder());
        var original = ByteBuffer.wrap(vertices).order(ByteOrder.nativeOrder());
        for (int i = 0; i < count; ++i) {
            int face = i / 4;
            packed.putInt(face * 32, 0x070707);
            packed.putInt(face * 32 + 20, face);
            for (int axis = 0; axis < 3; ++axis)
                packed.putFloat(count * 8 + i * 32 + axis * 4, original.getFloat(i * 28 + axis * 4));
        }
        return new TerrainFixture.Mesh(id, packed.array(), count, layer, true);
    }

    private static final String VERTEX = """
        layout(location = 0) out vec3 probe;
        void main() {
            vec3 Position = decodeVertex(TerrainVertexBuffer, BufferStartOffsets, gl_VertexIndex).position - vec3(17, 0, 0);
            vec3 pos = vec3(-Position.x, Position.yz) + vec3(ChunkPosition);
            gl_Position = ProjMat * ModelViewMat * vec4(pos, 1);
            probe = vec3(GameTime, ChunkVisibility, float(TextureSize.x) / 16.0);
            int corner = Position.y > 0 ? (Position.x > 0 ? 1 : 0) : (Position.x > 0 ? 2 : 3);
            if (gl_VertexIndex != corner || gl_InstanceIndex != 9) probe = vec3(1, 0, 1);
        }
        """;
    private static final String FRAGMENT = """
        #version 450
        layout(location = 0) in vec3 probe;
        layout(location = 0) out vec4 color;
        void main() { color = vec4(probe, 1); }
        """;

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void residentDrawUsesLiveGlobalsTransformAndFade(NativeEnvironment.Backend backend) throws Exception {
        var terrain = Identifier.parse("minecraft:core/terrain");
        for (var policy : List.of(NativeRenderer.SubmissionMode.DIRECT, NativeRenderer.SubmissionMode.INDIRECT)) {
            try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), LoggerFactory.getLogger("terrain-override"));
                 var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), policy);
                 var device = new LucioraGpuDevice(runtime, renderer, false, directory);
                 var sources = new NativeRenderPearlTest.Sources(Map.of(terrain.withPrefix("shaders/").withSuffix(ShaderType.VERTEX.getExtension()), terrainVertex(VERTEX),
                                                                        terrain.withPrefix("shaders/").withSuffix(ShaderType.FRAGMENT.getExtension()), FRAGMENT));
                 var pipeline = TestPipelines.compile(device, ChunkSectionLayer.SOLID.pipeline(true, false, false, false, null, false), sources, Runnable::run).join().finishCompile();
                 var atlas = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8);
                 var tex = device.createTextureView(atlas);
                 var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
                 var projection = NativeWorldFeaturesTest.makeUbo(device, 64, b -> b.putMat4f(new Matrix4f()));
                 var transform = NativeWorldFeaturesTest.makeUbo(device, 80, b -> b.putMat4f(new Matrix4f().translation(-24, 0, 0)).putInt(12).putInt(1));
                 var globals = NativeWorldFeaturesTest.makeUbo(device, 48, b -> b.putVec4(0, 0, 0, 0).putVec4(0, 0, 0, 0.25f).putVec4(4, 4, 0, 0));
                 var color = device.createTexture("override", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 4, 4, 1, 1);
                 var colorView = device.createTextureView(color);
                 var depth = device.createTexture("depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 4, 4, 1, 1);
                 var depthView = device.createTextureView(depth);
                 var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 128)) {
                assertTrue(LucioraGpuDevice.hasResidentTerrain(pipeline), backend + " " + policy);
                compareMinecraftAllocations(device);
                var frame = NativeTestSupport.solidFrame(NativeRenderer.nextFrameId());
                frame.compactPositions = policy == NativeRenderer.SubmissionMode.INDIRECT;
                frame.fadeNowMs = 1500;
                frame.fadeDurationMs = 1000;
                // The -Z quad is first in Minecraft order and second in the packed mesh. The override reflects it across X.
                frame.cameraBlock[2] = 64;
                var faces = NativeRenderPearlTest.terrainQuad(255);
                var reversed = new byte[faces.length];
                System.arraycopy(faces, 4 * 28, reversed, 0, 4 * 28);
                System.arraycopy(faces, 0, reversed, 4 * 28, 4 * 28);
                frame.meshes = List.of(packedPositions(1, Arrays.copyOf(faces, 4 * 28), 0), packedPositions(2, reversed, 0));
                frame.instances = List.of(new TerrainFixture.Instance(64, 0, 0, 0), new TerrainFixture.Instance(24, 0, 0, 1000));
                frame.visible = List.of(new TerrainFixture.Visible(2, -1, 0, 1, 1));
                frame.logicalDrawIds = new int[] {0, 9};
                var batch = device.currentBatch();
                var storage = batch.acquireViewStorage();
                var view = batch.addView(storage, frame.marshal(storage));
                var enc = device.createCommandEncoder();
                var node = new TestRenderTarget(() -> "resident override")
                               .withColorAttachment(colorView, Optional.of(new Vector4f()))
                               .withDepthAttachment(depthView, OptionalDouble.of(0))
                               .build();
                device.recordWorldNode(node, Map.of(), null, WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                    try (var pass = device.openWorldStage(node)) {
                        pass.setPipeline(pipeline);
                        pass.setUniform("Projection", projection);
                        pass.setUniform("TerrainUniform", transform);
                        pass.setUniform("Globals", globals);
                        var material = new TextureViewAndSampler(tex, sampler);
                        LucioraGpuDevice.recordTerrainStage(pass, view, 0, material, material, true);
                    }
                });
                enc.copyTextureToBuffer(color, read, 0, 0);
                var packed = ByteBuffer.allocateDirect(60 * 16).order(ByteOrder.nativeOrder());
                var original = ByteBuffer.wrap(reversed).order(ByteOrder.nativeOrder());
                for (int face = 0; face < 2; ++face) {
                    packed.putInt((40 + face * 2) * 16, 0x070707);
                    packed.putInt((41 + face * 2) * 16 + 4, face);
                    for (int corner = 0; corner < 4; ++corner)
                        for (int axis = 0; axis < 3; ++axis)
                            packed.putFloat((44 + face * 8 + corner * 2) * 16 + axis * 4, original.getFloat((face * 4 + corner) * 28 + axis * 4));
                }
                var originalInstances = ByteBuffer.allocateDirect(10 * 24).order(ByteOrder.nativeOrder());
                originalInstances.position(9 * 24).putInt(24).putInt(0).putInt(0).putFloat(0.5f).putInt(40).putInt(44).flip();
                var originalIndices = ByteBuffer.allocateDirect(24).order(ByteOrder.nativeOrder());
                for (short index : new short[] {0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4})
                    originalIndices.putShort(index);
                try (var vertices = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER, packed);
                     var instances = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, originalInstances);
                     var indices = device.createBuffer(null, GpuBuffer.USAGE_INDEX, originalIndices.flip());
                     var pass = enc.createRenderPass(new TestRenderTarget(() -> "original multidraw IDs")
                                                         .withColorAttachment(colorView, Optional.of(new Vector4f()))
                                                         .withDepthAttachment(depthView, OptionalDouble.of(0))
                                                         .build())) {
                    pass.setPipeline(pipeline);
                    pass.setUniform("Projection", projection);
                    pass.setUniform("TerrainUniform", transform);
                    pass.setUniform("Globals", globals);
                    pass.setUniform("TerrainVertexBuffer", vertices);
                    pass.setVertexBuffer(0, instances.slice());
                    pass.setIndexBuffer(indices, IndexType.SHORT);
                    pass.drawIndexed(12, 1, 0, 0, 9);
                }
                enc.copyTextureToBuffer(color, read, 64, 0);
                try (var fence = enc.createFence()) {
                    enc.submit();
                    assertTrue(fence.awaitCompletion(5_000_000_000L));
                }
                try (var mapped = read.slice().map(true, false)) {
                    var pixels = mapped.data();
                    for (int i = 0; i < 64; i += 4) {
                        assertEquals(64, pixels.get(i) & 255, 1, "Globals.GameTime");
                        assertEquals(128, pixels.get(i + 1) & 255, 1, "ChunkVisibility");
                        assertEquals(191, pixels.get(i + 2) & 255, 1, "TerrainUniform.TextureSize");
                        assertEquals(255, pixels.get(i + 3) & 255, "coverage");
                        assertEquals(pixels.getInt(i + 64), pixels.getInt(i), "Minecraft indexed draw");
                    }
                }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void classicTranslucentOverrideBlendsDisjointSectionsInDrawOrder(NativeEnvironment.Backend backend) throws Exception {
        var terrain = Identifier.parse("minecraft:core/terrain");
        String vertex = """
            layout(location=0) out vec3 tint;
            void main() {
                vec3 Position = decodeVertex(TerrainVertexBuffer, BufferStartOffsets, gl_VertexIndex).position - vec3(17, 0, 0);
                gl_Position = vec4(Position, 1);
                tint = ChunkPosition.x == 0 ? vec3(1,0,0) : ChunkPosition.x == 10 ? vec3(0,1,0) : vec3(0,0,1);
            }
            """;
        String fragment = """
            #version 450
            layout(location=0) in vec3 tint;
            layout(location=0) out vec4 color;
            void main() { color = vec4(tint, 0.5); }
            """;
        for (var policy : List.of(NativeRenderer.SubmissionMode.DIRECT, NativeRenderer.SubmissionMode.INDIRECT)) {
            try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), LoggerFactory.getLogger("terrain-order"));
                 var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), policy);
                 var device = new LucioraGpuDevice(runtime, renderer, false, directory);
                 var sources = new NativeRenderPearlTest.Sources(Map.of(terrain.withPrefix("shaders/").withSuffix(ShaderType.VERTEX.getExtension()), terrainVertex(vertex),
                                                                        terrain.withPrefix("shaders/").withSuffix(ShaderType.FRAGMENT.getExtension()), fragment));
                 var pipeline = TestPipelines.compile(device, ChunkSectionLayer.TRANSLUCENT.pipeline(true, false, false, false, null, false), sources, Runnable::run).join().finishCompile();
                 var atlas = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8);
                 var tex = device.createTextureView(atlas);
                 var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
                 var color = device.createTexture("overlap", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 4, 4, 1, 1);
                 var colorView = device.createTextureView(color);
                 var depth = device.createTexture("depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 4, 4, 1, 1);
                 var depthView = device.createTextureView(depth);
                 var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 64)) {
                assertTrue(LucioraGpuDevice.hasResidentTerrain(pipeline));
                var material = new TextureViewAndSampler(tex, sampler);
                var quad = Arrays.copyOf(NativeRenderPearlTest.terrainQuad(255), 4 * 28);
                var frame = NativeTestSupport.solidFrame(NativeRenderer.nextFrameId());
                frame.meshes = List.of(packedPositions(1, quad, 2), packedPositions(2, quad, 2));
                int[] indices = {0, 1, 2, 2, 3, 0};
                frame.indices = List.of(new TerrainFixture.Index(1, indices), new TerrainFixture.Index(2, indices));
                frame.instances = List.of(new TerrainFixture.Instance(0, 0, 0, 0), new TerrainFixture.Instance(10, 0, 0, 0), new TerrainFixture.Instance(20, 0, 0, 0));
                frame.logicalDrawIds = new int[] {0, 0, 0, 1, 0, 2};
                for (int order : List.of(1, -1)) {
                    frame.visible = List.of(new TerrainFixture.Visible(1, -1, 2 - order, 0, 1), new TerrainFixture.Visible(2, -1, 2, 1, 1),
                                            new TerrainFixture.Visible(1, -1, 2 + order, 2, 1));
                    var batch = device.currentBatch();
                    var storage = batch.acquireViewStorage();
                    var view = batch.addView(storage, frame.marshal(storage));
                    var enc = device.createCommandEncoder();
                    var node = new TestRenderTarget(() -> "overlapping sections")
                                   .withColorAttachment(colorView, Optional.of(new Vector4f(0)))
                                   .withDepthAttachment(depthView, OptionalDouble.of(0))
                                   .build();
                    device.recordWorldNode(node, Map.of(), null, WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                        try (var pass = device.openWorldStage(node)) {
                            pass.setPipeline(pipeline);
                            LucioraGpuDevice.recordTerrainStage(pass, view, 2, material, material, true);
                        }
                    });
                    enc.copyTextureToBuffer(color, read, 0, 0);
                    try (var fence = enc.createFence()) {
                        enc.submit();
                        assertTrue(fence.awaitCompletion(5_000_000_000L));
                    }
                    try (var mapped = read.slice().map(true, false)) {
                        var pixels = mapped.data();
                        for (int i = 0; i < 64; i += 4) {
                            assertEquals(order == 1 ? 32 : 128, pixels.get(i) & 255, 1, "red");
                            assertEquals(64, pixels.get(i + 1) & 255, 1, "green");
                            assertEquals(order == 1 ? 128 : 32, pixels.get(i + 2) & 255, 1, "blue");
                            assertEquals(223, pixels.get(i + 3) & 255, 1, "alpha");
                        }
                    }
                    frame.outputSequence = NativeRenderer.nextFrameId();
                    frame.meshes = List.of();
                    frame.indices = List.of();
                }
            }
        }
    }
}
