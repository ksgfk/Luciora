package dev.raynium.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.vertex.UberGpuBuffer;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.raynium.client.pipeline.WorldFrameGraph;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.terrain.NoopTerrainStagingBuffer;
import dev.raynium.client.terrain.TerrainVertexAddresses;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.OptionalDouble;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.resources.Identifier;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.EnumSource;
import org.slf4j.LoggerFactory;

@Tag("native")
class NativeTerrainOverrideTest {
    @TempDir
    Path directory;

    private static void compareMinecraftAllocations(RayniumGpuDevice device) {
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

    private static final String VERTEX = """
        #version 450
        #include <minecraft:projection.glsl>
        #include <minecraft:terrainglobals.glsl>
        #include <minecraft:globals.glsl>
        layout(location = 0) in vec3 Position;
        layout(location = 4) in ivec3 ChunkPosition;
        layout(location = 5) in float ChunkVisibility;
        layout(location = 0) out vec3 probe;
        void main() {
            vec3 pos = vec3(-Position.x, Position.yz) + vec3(ChunkPosition);
            gl_Position = ProjMat * ModelViewMat * vec4(pos, 1);
            probe = vec3(GameTime, ChunkVisibility, float(TextureSize.x) / 16.0);
            int corner = Position.y > 0 ? (Position.x > 0 ? 1 : 0) : (Position.x > 0 ? 2 : 3);
            if (gl_VertexIndex != 80 + corner || gl_InstanceIndex != 9) probe = vec3(1, 0, 1);
        }
        """;
    private static final String FRAGMENT = """
        #version 450
        layout(location = 0) in vec3 probe;
        layout(location = 0) out vec4 color;
        void main() { color = vec4(probe, 1); }
        """;

    @ParameterizedTest
    @EnumSource(NativeEnvironment.Backend.class)
    void residentDrawUsesLiveGlobalsTransformAndFade(NativeEnvironment.Backend backend) throws Exception {
        var terrain = Identifier.parse("minecraft:core/terrain");
        for (var policy : List.of(NativeRenderer.SubmissionMode.DIRECT, NativeRenderer.SubmissionMode.INDIRECT)) {
            try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), LoggerFactory.getLogger("terrain-override"));
                 var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), policy);
                 var device = new RayniumGpuDevice(runtime, renderer, false, directory);
                 var sources = new NativeRenderPearlTest.Sources(Map.of(ShaderType.VERTEX.idConverter().idToFile(terrain), VERTEX,
                                                                        ShaderType.FRAGMENT.idConverter().idToFile(terrain), FRAGMENT));
                 var pipeline = device.compilePipeline(RenderPipelines.SOLID_TERRAIN_MULTIDRAW, sources, Runnable::run).join().finishCompile();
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
                assertTrue(RayniumGpuDevice.hasResidentTerrain(pipeline), backend + " " + policy);
                compareMinecraftAllocations(device);
                var frame = NativeTestSupport.solidFrame(NativeRenderer.nextFrameId());
                frame.terrainAlbedoTexture = frame.terrainLightTexture = atlas.handle();
                frame.fadeNowMs = 1500;
                frame.fadeDurationMs = 1000;
                // The -Z quad is first in Minecraft order and second in the packed mesh. The override reflects it across X.
                frame.cameraBlock[2] = 64;
                var faces = NativeRenderPearlTest.terrainQuad(255);
                var reversed = new byte[faces.length];
                System.arraycopy(faces, 4 * 28, reversed, 0, 4 * 28);
                System.arraycopy(faces, 0, reversed, 4 * 28, 4 * 28);
                frame.meshes = List.of(new TerrainFixture.Mesh(1, Arrays.copyOf(faces, 4 * 28), 4, 0), new TerrainFixture.Mesh(2, reversed, 8, 0));
                frame.instances = List.of(new TerrainFixture.Instance(64, 0, 0, 0), new TerrainFixture.Instance(24, 0, 0, 1000));
                frame.visible = List.of(new TerrainFixture.Visible(2, -1, 0, 1, 1));
                frame.logicalDrawIds = new int[] {80, 9};
                var batch = device.currentBatch();
                var storage = batch.acquireViewStorage();
                var view = batch.addView(storage, frame.marshal(storage), atlas, atlas);
                var enc = device.createCommandEncoder();
                var node = RenderPassDescriptor.builder(() -> "resident override")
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
                        RayniumGpuDevice.recordTerrainStage(pass, view, 0, material, material, null, null, null, true);
                    }
                });
                enc.copyTextureToBuffer(color, read, 0, () -> {}, 0);
                var originalVertices = ByteBuffer.allocateDirect(88 * 28).order(ByteOrder.nativeOrder());
                originalVertices.position(80 * 28).put(reversed).flip();
                var originalInstances = ByteBuffer.allocateDirect(10 * 16).order(ByteOrder.nativeOrder());
                originalInstances.position(9 * 16).putInt(24).putInt(0).putInt(0).putFloat(0.5f).flip();
                var originalIndices = ByteBuffer.allocateDirect(24).order(ByteOrder.nativeOrder());
                for (short index : new short[] {0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4})
                    originalIndices.putShort(index);
                try (var vertices = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, originalVertices);
                     var instances = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, originalInstances);
                     var indices = device.createBuffer(null, GpuBuffer.USAGE_INDEX, originalIndices.flip());
                     var pass = enc.createRenderPass(RenderPassDescriptor.builder(() -> "original multidraw IDs")
                                                         .withColorAttachment(colorView, Optional.of(new Vector4f()))
                                                         .withDepthAttachment(depthView, OptionalDouble.of(0))
                                                         .build())) {
                    pass.setPipeline(pipeline);
                    pass.setUniform("Projection", projection);
                    pass.setUniform("TerrainUniform", transform);
                    pass.setUniform("Globals", globals);
                    pass.setVertexBuffer(0, vertices.slice());
                    pass.setVertexBuffer(1, instances.slice());
                    pass.setIndexBuffer(indices, IndexType.SHORT);
                    pass.drawIndexed(12, 1, 0, 80, 9);
                }
                enc.copyTextureToBuffer(color, read, 64, () -> {}, 0);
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
    @EnumSource(NativeEnvironment.Backend.class)
    void classicTranslucentOverrideBlendsDisjointSectionsInDrawOrder(NativeEnvironment.Backend backend) throws Exception {
        var terrain = Identifier.parse("minecraft:core/terrain");
        String vertex = """
            #version 450
            layout(location=0) in vec3 Position;
            layout(location=4) in ivec3 ChunkPosition;
            layout(location=0) out vec3 tint;
            void main() {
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
                 var device = new RayniumGpuDevice(runtime, renderer, false, directory);
                 var sources = new NativeRenderPearlTest.Sources(Map.of(ShaderType.VERTEX.idConverter().idToFile(terrain), vertex,
                                                                        ShaderType.FRAGMENT.idConverter().idToFile(terrain), fragment));
                 var pipeline = device.compilePipeline(RenderPipelines.TRANSLUCENT_TERRAIN_MULTIDRAW, sources, Runnable::run).join().finishCompile();
                 var atlas = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8);
                 var tex = device.createTextureView(atlas);
                 var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
                 var color = device.createTexture("overlap", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 4, 4, 1, 1);
                 var colorView = device.createTextureView(color);
                 var depth = device.createTexture("depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 4, 4, 1, 1);
                 var depthView = device.createTextureView(depth);
                 var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 64)) {
                assertTrue(RayniumGpuDevice.hasResidentTerrain(pipeline));
                var material = new TextureViewAndSampler(tex, sampler);
                var quad = Arrays.copyOf(NativeRenderPearlTest.terrainQuad(255), 4 * 28);
                var frame = NativeTestSupport.solidFrame(NativeRenderer.nextFrameId());
                frame.terrainAlbedoTexture = frame.terrainLightTexture = atlas.handle();
                frame.meshes = List.of(new TerrainFixture.Mesh(1, quad, 4, 2), new TerrainFixture.Mesh(2, quad, 4, 2));
                int[] indices = {0, 1, 2, 2, 3, 0};
                frame.indices = List.of(new TerrainFixture.Index(1, indices), new TerrainFixture.Index(2, indices));
                frame.instances = List.of(new TerrainFixture.Instance(0, 0, 0, 0), new TerrainFixture.Instance(10, 0, 0, 0), new TerrainFixture.Instance(20, 0, 0, 0));
                for (int order : List.of(1, -1)) {
                    frame.visible = List.of(new TerrainFixture.Visible(1, -1, 2 - order, 0, 1), new TerrainFixture.Visible(2, -1, 2, 1, 1),
                                            new TerrainFixture.Visible(1, -1, 2 + order, 2, 1));
                    var batch = device.currentBatch();
                    var storage = batch.acquireViewStorage();
                    var view = batch.addView(storage, frame.marshal(storage), atlas, atlas);
                    var enc = device.createCommandEncoder();
                    var node = RenderPassDescriptor.builder(() -> "overlapping sections")
                                   .withColorAttachment(colorView, Optional.of(new Vector4f(0)))
                                   .withDepthAttachment(depthView, OptionalDouble.of(0))
                                   .build();
                    device.recordWorldNode(node, Map.of(), null, WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                        try (var pass = device.openWorldStage(node)) {
                            pass.setPipeline(pipeline);
                            RayniumGpuDevice.recordTerrainStage(pass, view, 2, material, material, null, null, null, true);
                        }
                    });
                    enc.copyTextureToBuffer(color, read, 0, () -> {}, 0);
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
