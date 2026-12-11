package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.pipeline.WorldRenderQueue;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.world.RetainedModelManager;
import dev.luciora.harness.catalog.VanillaPipelineCatalog;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.Set;
import java.util.function.Consumer;
import net.minecraft.client.renderer.ShaderDefines;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.resources.Identifier;
import net.minecraft.util.ARGB;
import org.joml.Matrix3f;
import org.joml.Matrix4f;
import org.joml.Vector3f;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
import org.slf4j.LoggerFactory;

@Tag("native")
class NativeGeometryVariantsTest {
    private static final int WIDTH = 8, HEIGHT = 4, READ_STRIDE = WIDTH * HEIGHT * 16;
    private static final int COLOR = 0xc0806040;
    @TempDir
    Path directory;

    // Two quads with opposite winding exercise per-face lighting. Both span the entire atlas.
    private static final int[][] CORNERS = {{0, 0}, {1, 0}, {1, 1}, {0, 1}, {0, 0}, {0, 1}, {1, 1}, {1, 0}};

    private static ByteBuffer vertices(RenderPipeline pipeline) {
        var format = pipeline.getVertexFormatBindings().getFirst();
        boolean line = pipeline.getPrimitiveTopology() == PrimitiveTopology.LINES;
        boolean point = pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS;
        int stride = format.getVertexSize();
        var data = ByteBuffer.allocateDirect(CORNERS.length * stride).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = 0; i < CORNERS.length; ++i) {
            int u = CORNERS[i][0], v = CORNERS[i][1];
            for (var element : format.getElements()) {
                data.position(i * stride + element.offset());
                switch (element.name()) {
                    case "Position" -> {
                        float x = line ? (i < 2 ? -0.75f : 0.75f) : point ? -0.75f + i * 0.5f
                                                                          : u - (i < 4 ? 1 : 0);
                        data.putFloat(x).putFloat(line || point ? 0 : 2 * v - 1).putFloat(0.25f);
                    }
                    case "Color" -> data.putInt(ARGB.toABGR(COLOR));
                    case "UV0" -> data.putFloat(u).putFloat(v);
                    case "UV1" -> data.putInt(1);
                    case "UV2" -> data.putInt(0x00800080);
                    case "UV3" -> data.putFloat(1 - u).putFloat(v);
                    case "Normal" -> data.putInt(line ? 0x0000007f : 0x007f0000);
                    case "LineWidth" -> data.putFloat(2);
                    default -> throw new AssertionError(element);
                }
            }
        }
        return data.clear();
    }

    private static ByteBuffer terrainData(boolean packed) {
        var data = ByteBuffer.allocateDirect(packed ? 20 * 16 : 8 * 28).order(ByteOrder.nativeOrder());
        for (int face = 0; face < 2; ++face) {
            if (packed)
                data.position(32 * face).putInt(0x070707).putInt(-1).putInt(-1).putInt(0x80808080).putInt(0x80808080).putInt(face);
            for (int corner = 0; corner < 4; ++corner) {
                int index = face * 4 + corner;
                int u = CORNERS[index][0], v = CORNERS[index][1];
                data.position(packed ? (4 + 2 * index) * 16 : index * 28);
                data.putFloat(u - (face == 0 ? 1 : 0)).putFloat(2 * v - 1).putFloat(.25f);
                if (!packed)
                    data.putInt(-1);
                data.putFloat(u).putFloat(v);
                if (!packed)
                    data.putInt(0x00800080);
            }
        }
        return data.clear();
    }

    private static ByteBuffer rigidVertices() {
        var data = ByteBuffer.allocateDirect(CORNERS.length * RetainedModelManager.LOCAL_VERTEX_BYTES).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = 0; i < CORNERS.length; ++i) {
            int u = CORNERS[i][0], v = CORNERS[i][1];
            data.putFloat(u - (i < 4 ? 1 : 0)).putFloat(2 * v - 1).putFloat(0);
            data.putFloat(u).putFloat(v).putInt(0x0000007f);
        }
        return data.flip();
    }

    private static NativeRenderPearlTest.Sources reference(NativeRenderPearlTest.Sources vanilla, Set<Identifier> shaders) {
        var overrides = new HashMap<Identifier, String>();
        for (var id : shaders) {
            var stage = id.getPath().equals("core/debug_point") ? ShaderType.VERTEX : ShaderType.FRAGMENT;
            overrides.put(id.withPrefix("shaders/").withSuffix(stage.getExtension()), vanilla.getShader(id, stage) + "\n// reference\n");
        }
        return new NativeRenderPearlTest.Sources(overrides);
    }

    private static ByteBuffer indices() {
        var data = ByteBuffer.allocateDirect(24).order(ByteOrder.LITTLE_ENDIAN);
        for (int first : List.of(0, 4))
            for (int index : List.of(0, 1, 2, 2, 3, 0))
                data.putShort((short)(first + index));
        return data.flip();
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void comparesGeometryMaterialsWithGlsl(NativeEnvironment.Backend api) throws Exception {
        var entity = Identifier.parse("minecraft:core/entity");
        var variants = new HashMap<Identifier, Integer>();
        Map.of("entity", 29, "text", 10, "item", 12, "block", 6, "position_color", 4,
               "rendertype_lightning", 4, "rendertype_crumbling", 4, "rendertype_beacon_beam", 4,
               "world_border", 4, "rendertype_end_portal", 2)
            .forEach((name, count) -> variants.put(Identifier.parse("minecraft:core/" + name), count));
        variants.put(Identifier.parse("minecraft:core/clouds"), 1);
        variants.put(Identifier.parse("minecraft:core/terrain"), 48);
        variants.put(Identifier.parse("minecraft:core/debug_point"), 4);
        variants.put(Identifier.parse("minecraft:core/rendertype_lines"), 4);
        for (var name : List.of("position_tex", "rendertype_outline", "rendertype_water_mask", "rendertype_leash", "glint", "sky", "panorama"))
            variants.put(Identifier.parse("minecraft:core/" + name), 1);
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), LoggerFactory.getLogger("geometry-variants"));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory); var vanilla = new NativeRenderPearlTest.Sources();
             var glsl = reference(vanilla, variants.keySet()); var indices = device.createBuffer(null, GpuBuffer.USAGE_INDEX, indices());
             var lineIndices = device.createBuffer(null, GpuBuffer.USAGE_INDEX, ByteBuffer.allocateDirect(12).order(ByteOrder.LITTLE_ENDIAN).putShort((short)0).putShort((short)1).putShort((short)2).putShort((short)3).putShort((short)2).putShort((short)1).flip());
             var projection = NativeWorldFeaturesTest.makeUbo(device, 64, b -> b.putMat4f(new Matrix4f().translation(0, 0, 0.25f)));
             var tilted = NativeWorldFeaturesTest.makeUbo(device, 64, b -> {
                 float axis = (float)Math.sqrt(0.5);
                 var hurt = new Matrix4f().translation(0, 0, 0.25f).rotateY(-0.3f).rotateZ(-0.19f).rotateY(0.3f);
                 b.putMat4f(hurt.rotate(.48f, 0, axis, axis).scale(1.2f, 1, 1).rotate(-.48f, 0, axis, axis));
             }); var beaconProjection = NativeWorldFeaturesTest.makeUbo(device, 64, b -> b.putMat4f(new Matrix4f().translation(0, 0, 0.25f).m33(1.625f))); var cloudInfo = NativeWorldFeaturesTest.makeUbo(device, 48, b -> b.putVec4(0.7f, 0.5f, 0.4f, 0.75f).putVec4(0, -1, 0.25f, 0).putVec4(1, 2, 0.25f, 0)); var cloudFaces = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER, ByteBuffer.allocateDirect(9).put(new byte[] {50, 50, 0, -1, 0, (byte)130, 0, 0, 50}).flip()); var terrainUniform = NativeWorldFeaturesTest.makeUbo(device, 80, b -> b.putMat4f(new Matrix4f().translation(-24, 0, 0)).putInt(4).putInt(1)); var chunk = NativeWorldFeaturesTest.makeUbo(device, 32, b -> b.putInt(24).putInt(0).putInt(0).putFloat(0.65f).putInt(0).putInt(4)); var sections = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, ByteBuffer.allocateDirect(24).order(ByteOrder.LITTLE_ENDIAN).putInt(24).putInt(0).putInt(0).putFloat(0.65f).putInt(0).putInt(4).flip()); var packed = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER, terrainData(true)); var rgss = NativeWorldFeaturesTest.makeUbo(device, 48, b -> b.putVec4(0, 0, 0, 0).putVec4(0, 0, 0, 0).putVec2(WIDTH, HEIGHT).putInt(0).putInt(1)); var transforms = NativeWorldFeaturesTest.makeUbo(device, 192, b -> b.putMat4f(new Matrix4f()).putMat4f(new Matrix4f().scaling(-1, 1, 1).m30(1)).putVec4(0.75f, 1, 0.8f, 0.8f).putVec3(0.25f, 0, 0)); var fog = NativeWorldFeaturesTest.makeUbo(device, 48, b -> b.putVec4(0.1f, 0.3f, 0.5f, 0.25f).putVec4(0, 2, 0, 4).putVec2(10, 12)); var globals = NativeWorldFeaturesTest.makeUbo(device, 48, b -> b.putVec4(0, 0, 0, 0.65f).putVec4(0, 0, 0, 0.375f).putVec4(WIDTH, HEIGHT, 0, 0)); var lighting = NativeWorldFeaturesTest.makeUbo(device, 32, b -> b.putVec4(0, 0, 0.8f, 0).putVec4(0.4f, 0, 0.2f, 0)); var atlas = renderer.createTexture(4, 1, 1, NativeTexture.Format.RGBA8); var image = device.createTextureView(atlas); var cube = renderer.createTexture(1, 1, 1, 6, NativeTexture.Format.RGBA8, NativeTexture.CUBE); var cubeView = device.createTextureView(cube); var auxiliary = renderer.createTexture(2, 1, 1, NativeTexture.Format.RGBA8); var aux = device.createTextureView(auxiliary); var oit = renderer.createTexture(WIDTH, HEIGHT, 1, NativeTexture.Format.RGBA8); var oitView = device.createTextureView(oit); var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty())) {
            var local = rigidVertices();
            var mesh = new byte[local.remaining()];
            local.get(mesh);
            renderer.upsertModelMesh(16, mesh, 8, 12);
            for (int face = 0; face < 6; ++face) {
                var rgba = MemorySegment.ofArray(new byte[] {(byte)(30 + 32 * face), (byte)(160 - 16 * face), 48, -1});
                cube.uploadLayer(0, face, 0, 0, 1, 1, 4, rgba);
            }
            atlas.upload(0, 0, 0, 4, 1, new byte[] {32, 64, 120, 8, 96, -96, 72, -64, -64, 96, 32, -1, 72, -64, 112, -96});
            auxiliary.upload(0, 0, 0, 2, 1, new byte[] {32, 100, 50, 72, 110, 64, -96, -32});
            var coefficients = ByteBuffer.allocate(WIDTH * HEIGHT * 4).order(ByteOrder.LITTLE_ENDIAN);
            while (coefficients.hasRemaining())
                coefficients.putInt(0x1020b040);
            oit.upload(0, 0, 0, WIDTH, HEIGHT, coefficients.array());
            var buffers = new HashMap<>(Map.of("Projection", projection, "DynamicTransforms", transforms, "Lighting", lighting, "Fog", fog, "Globals", globals,
                                               "CloudInfo", cloudInfo, "CloudFaces", cloudFaces, "TerrainUniform", terrainUniform, "ChunkSection", chunk));
            buffers.put("TerrainVertexBuffer", packed);
            var mismatches = new ArrayList<String>();
            var seen = new HashMap<Identifier, Set<ShaderDefines>>();
            for (var entry : VanillaPipelineCatalog.create().entries()) {
                var pipeline = entry.pipeline();
                var id = pipeline.getShaders().get(ShaderType.VERTEX);
                if (!variants.containsKey(id))
                    continue;
                var fragment = pipeline.getShaders().get(ShaderType.FRAGMENT);
                if (!(id.getPath().equals("core/debug_point") ? fragment.getPath().equals("core/position_color") : id.equals(fragment)))
                    continue;
                if (!seen.computeIfAbsent(id, ignored -> new HashSet<>()).add(pipeline.getShaderDefines()))
                    continue;
                buffers.put("Projection", id.getPath().equals("core/rendertype_beacon_beam") ? beaconProjection : projection);
                boolean multidraw = pipeline.getShaderDefines().flags().contains("MULTIDRAW_TERRAIN");
                buffers.put("Globals", multidraw ? rgss : globals);
                boolean cloud = id.getPath().equals("core/clouds");
                try (var positions = cloud || id.getPath().equals("core/terrain") ? null : device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices(pipeline))) {
                    if (id.getPath().equals("core/rendertype_lines") || id.getPath().equals("core/rendertype_outline"))
                        buffers.put("Projection", tilted);
                    compare(device, pipeline, vanilla, glsl, positions, pipeline.getPrimitiveTopology() == PrimitiveTopology.LINES ? lineIndices : indices,
                            multidraw ? sections : null, buffers, id.getPath().equals("core/panorama") ? cubeView : image,
                            aux, oitView, sampler, id.equals(entity));
                } catch (AssertionError | IllegalArgumentException | IllegalStateException failure) {
                    mismatches.add(pipeline.getLocation() + " " + failure.getMessage());
                }
            }
            var clouds = RenderPipelines.clouds(new RenderPipelines.CloudParameters(false));
            var wideClouds = RenderPipeline.builder()
                                 .withLocation(Identifier.parse("luciora:test/clouds_r32"))
                                 .withVertexShader("core/clouds")
                                 .withFragmentShader("core/clouds")
                                 .withPrimitiveTopology(PrimitiveTopology.QUADS)
                                 .withCull(false)
                                 .withColorTargetState(clouds.getColorTargetStates().getFirst())
                                 .withDepthStencilState(clouds.getDepthStencilState())
                                 .withBindGroupLayout(BindGroupLayout.builder().withUniform("Projection", UniformType.UNIFORM_BUFFER).withUniform("DynamicTransforms", UniformType.UNIFORM_BUFFER).withUniform("Fog", UniformType.UNIFORM_BUFFER).withUniform("CloudInfo", UniformType.UNIFORM_BUFFER).withUniform("CloudFaces", UniformType.TEXEL_BUFFER, GpuFormat.R32_SINT).build())
                                 .build();
            var faceWords = ByteBuffer.allocateDirect(9 * Integer.BYTES).order(ByteOrder.LITTLE_ENDIAN);
            for (int value : new int[] {50, 50, 0, -1, 0, -126, 0, 0, 50})
                faceWords.putInt(value);
            try (var wideFaces = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER, faceWords.flip())) {
                buffers.put("CloudFaces", wideFaces);
                compare(device, wideClouds, vanilla, glsl, null, indices, null, buffers, image, aux, oitView, sampler, false);
            }
            assertTrue(mismatches.isEmpty(), String.join("\n", mismatches));
            variants.forEach((id, count) -> assertEquals(count.intValue(), seen.getOrDefault(id, Set.of()).size(), id.toString()));

        }
    }

    private static void compare(LucioraGpuDevice device, RenderPipeline pipeline, NativeRenderPearlTest.Sources vanilla, NativeRenderPearlTest.Sources glsl,
                                GpuBuffer vertices, GpuBuffer indices, GpuBuffer sections, Map<String, GpuBuffer> buffers, GpuTextureView image, GpuTextureView aux,
                                GpuTextureView oit, GpuSampler sampler, boolean rigid) {
        int attachments = pipeline.getColorTargetStates().size();
        var format = attachments == 0 ? GpuFormat.RGBA8_UNORM : TestPipelines.subpass(pipeline).renderPassLayout().attachmentFormats().get(TestPipelines.subpass(pipeline).colorAttachments().getByte(0));
        var depthState = TestPipelines.subpass(pipeline).depthStencilAttachment() < 0 ? null : pipeline.getDepthStencilState();
        float clearDepth = depthState != null && depthState.depthTest().name().equals("EQUAL") ? 0.5f : 0;
        boolean resident = sections != null;
        int lanes = 2;
        int laneStride = (attachments + (depthState != null ? 1 : 0)) * READ_STRIDE;
        var label = pipeline.getLocation().toString();
        int usage = GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST | GpuTexture.USAGE_TEXTURE_BINDING;
        try (var reference = TestPipelines.compile(device, pipeline, glsl, Runnable::run).join().finishCompile();
             var baked = TestPipelines.compile(device, pipeline, vanilla, Runnable::run).join().finishCompile();
             var first = device.createTexture(label, usage, format, WIDTH, HEIGHT, 1, 1); var firstView = device.createTextureView(first);
             var second = device.createTexture(label, usage, format, WIDTH, HEIGHT, 1, 1); var secondView = device.createTextureView(second);
             var depth = device.createTexture(label, usage, GpuFormat.D32_FLOAT, WIDTH, HEIGHT, 1, 1); var depthView = device.createTextureView(depth);
             var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 4L * laneStride)) {
            assertNotNull(reference, label + " GLSL");
            assertNotNull(baked, label);
            boolean instanced = rigid && pipeline.getPrimitiveTopology() == PrimitiveTopology.QUADS;
            assertEquals(instanced, LucioraGpuDevice.supportsInstanced(baked, "entity"), label);
            if (resident || instanced)
                lanes = resident ? 4 : 3;
            if (resident)
                assertTrue(LucioraGpuDevice.hasResidentTerrain(reference), label);
            var encoder = device.createCommandEncoder();
            var flags = pipeline.getShaderDefines().flags();
            var bounds = flags.contains("OIT_DEPTH_BOUNDS");
            int phase = bounds ? 0 : flags.contains("OIT_TRANSMITTANCE") ? 1
                                 : flags.contains("OIT_ACCUMULATE")      ? 2
                                                                         : -1;
            for (int lane = 0; lane < lanes; ++lane) {
                var desc = new TestRenderTarget(() -> label);
                if (attachments > 0)
                    desc.withColorAttachment(firstView, Optional.of(bounds ? new Vector4f(-100, 0, 0, 0) : new Vector4f(0)));
                if (attachments == 2)
                    desc.withColorAttachment(secondView, Optional.of(new Vector4f(0)));
                if (depthState != null)
                    desc.withDepthAttachment(depthView, OptionalDouble.of(clearDepth));
                var target = desc.build();
                final int index = lane;
                Consumer<RenderPass> draws = pass -> {
                    pass.setPipeline(index == 0 || (resident && index == 2) ? reference : baked);
                    buffers.forEach(pass::setUniform);
                    pass.setUniform("Sampler0", image, sampler);
                    for (String name : List.of("Sampler1", "Sampler2", "GlintSampler", "DissolveMaskSampler"))
                        pass.setUniform(name, aux, sampler);
                    for (String name : List.of("WaterMaskSampler", "SkySampler", "CloudsSampler", "CloudsDepthSampler"))
                        pass.setUniform(name, oit, sampler);
                    if (index >= 2 && resident) {
                        int stage = phase >= 0 ? 3 + phase : label.contains("cutout") ? 1
                                                         : label.contains("translucent") ? 2
                                                                                                                     : 0;
                        int layer = Math.min(stage, 2);
                        var frame = NativeTestSupport.solidFrame(NativeRenderer.nextFrameId());
                        frame.epoch = frame.outputSequence;
                        frame.flags = stage >= 3 ? NativeRenderer.IMPROVED_TRANSPARENCY : 0;
                        var mesh = new byte[320];
                        terrainData(true).get(mesh);
                        frame.meshes = List.of(new TerrainFixture.Mesh(1, mesh, 8, layer, true));
                        if (layer == 2)
                            frame.indices = List.of(new TerrainFixture.Index(1, new int[] {0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4}));
                        frame.instances = List.of(new TerrainFixture.Instance(24, 0, 0, 1000));
                        frame.visible = List.of(new TerrainFixture.Visible(1, -1, 0, 0, 1));
                        frame.logicalDrawIds = new int[] {0, 0};
                        frame.fadeNowMs = 1650;
                        frame.fadeDurationMs = 1000;
                        var tape = LucioraGpuDevice.activeTape(pass);
                        var storage = tape.acquireViewStorage();
                        var view = tape.addView(storage, frame.marshal(storage));
                        LucioraGpuDevice.recordTerrainStage(pass, view, stage, new TextureViewAndSampler(image, sampler), new TextureViewAndSampler(aux, sampler), true);
                    } else if (index == 2) {
                        if (phase >= 0)
                            WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.mark(pass, OitStage.values()[phase]);
                        var tape = LucioraGpuDevice.activeTape(pass);
                        var words = new int[RetainedModelManager.INSTANCE_INTS];
                        RetainedModelManager.packInstanceDirect(new Matrix4f().translation(0, 0, 0.25f), new Matrix3f().rotationY((float)-Math.PI / 2),
                                                                true, COLOR, 1, 0x00800080, words, 0, new Vector3f());
                        long offset = tape.reserveInstanceUpload(RetainedModelManager.INSTANCE_BYTES, 8);
                        MemorySegment.copy(words, 0, tape.instanceUploadSlice(offset, RetainedModelManager.INSTANCE_BYTES), ValueLayout.JAVA_INT, 0, words.length);
                        assertTrue(LucioraGpuDevice.recordInstancedGeometry(pass, "entity", offset, 1, RetainedModelManager.INSTANCE_BYTES, new int[] {16}, new int[] {0}, new int[] {1}, 1));
                    } else {
                        if (vertices != null)
                            pass.setVertexBuffer(0, vertices.slice());
                        if (sections != null)
                            pass.setVertexBuffer(0, sections.slice());
                        if (pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS) {
                            pass.draw(2, 1, 1, 0);
                        } else {
                            pass.setIndexBuffer(indices, IndexType.SHORT);
                            pass.drawIndexed(pipeline.getPrimitiveTopology() == PrimitiveTopology.LINES ? 6 : 12, 1, 0, vertices == null && !label.contains("terrain") ? 4 : 0, 0);
                        }
                    }
                };
                if (phase < 0 && lane < 2) {
                    try (var pass = encoder.createRenderPass(target)) {
                        draws.accept(pass);
                    }
                } else {
                    var clear = bounds ? new Vector4f(-100, 0, 0, 0) : new Vector4f(0);
                    encoder.clearColorTexture(first, clear);
                    if (attachments == 2)
                        encoder.clearColorTexture(second, new Vector4f(0));
                    encoder.clearDepthTexture(depth, clearDepth);
                    if (phase < 0) {
                        var main = new TestRenderTarget(() -> label).withColorAttachment(firstView).withDepthAttachment(depthView).build();
                        device.recordWorldNode(main, Map.of(), null, WorldFrameGraph.MAIN, () -> {
                            try (var pass = device.openWorldStage(main)) {
                                draws.accept(pass);
                            }
                        });
                    } else {
                        try (var helpers = new OffscreenOitWorld(device, true);
                             var mainColor = device.createTexture("variant world", usage, GpuFormat.RGBA8_UNORM, WIDTH, HEIGHT, 1, 1);
                             var mainView = device.createTextureView(mainColor);
                             var rawExtra = device.createTexture("variant raw", usage, GpuFormat.RGBA32_FLOAT, WIDTH, HEIGHT, 1, 1);
                             var rawView = device.createTextureView(rawExtra);
                             var clipped = device.createTexture("variant culled", usage, GpuFormat.RGBA32_FLOAT, WIDTH, HEIGHT, 1, 1);
                             var clippedView = device.createTextureView(clipped);
                             var coeff0 = device.createTexture("variant transmittance 0", usage, GpuFormat.RGBA16_FLOAT, WIDTH, HEIGHT, 1, 1);
                             var coeff1 = device.createTexture("variant transmittance 1", usage, GpuFormat.RGBA16_FLOAT, WIDTH, HEIGHT, 1, 1);
                             var accum = device.createTexture("variant accumulation", usage, GpuFormat.RGBA16_FLOAT, WIDTH, HEIGHT, 1, 1)) {
                            var main = new TestRenderTarget(() -> label).withColorAttachment(mainView).withDepthAttachment(depthView).build();
                            encoder.clearColorTexture(clipped, new Vector4f(-0.125f, .5f, .5f, 0));
                            encoder.clearColorTexture(coeff0, new Vector4f(.25f));
                            encoder.clearColorTexture(coeff1, new Vector4f(.25f));
                            helpers.record(main, phase == 0 ? firstView : rawView, clippedView, phase == 1 ? first : coeff0,
                                           phase == 1 ? second : coeff1, phase == 2 ? first : accum, sampler, (stage, pass) -> {
                                               if (stage.ordinal() == phase) {
                                                   WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.mark(pass, stage);
                                                   draws.accept(pass);
                                               }
                                           });
                        }
                    }
                }
                if (attachments > 0)
                    encoder.copyTextureToBuffer(first, read, lane * laneStride, 0);
                if (attachments == 2)
                    encoder.copyTextureToBuffer(second, read, lane * laneStride + READ_STRIDE, 0);
                if (depthState != null)
                    encoder.copyTextureToBuffer(depth, read, lane * laneStride + attachments * READ_STRIDE, 0);
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var data = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                boolean wrote = false;
                for (int attachment = 0; attachment < attachments; ++attachment) {
                    for (int channel = 0; channel < WIDTH * HEIGHT * format.componentCount(); ++channel) {
                        int offset = attachment * READ_STRIDE + channel * format.blockSize() / format.componentCount();
                        float expected = channel(data, format, offset);
                        wrote |= expected != (bounds && channel % 4 == 0 ? -100 : 0);
                        for (int lane = 1; lane < lanes; ++lane) {
                            float actual = channel(data, format, offset + lane * laneStride);
                            assertEquals(expected, actual, format == GpuFormat.RGBA8_UNORM ? 2f / 255 : 0.002f,
                                         label + " lane " + lane + " attachment " + attachment + " channel " + channel);
                        }
                    }
                }
                if (depthState != null) {
                    for (int pixel = 0; pixel < WIDTH * HEIGHT; ++pixel) {
                        int offset = attachments * READ_STRIDE + 4 * pixel;
                        float expected = data.getFloat(offset);
                        wrote |= expected != clearDepth;
                        for (int lane = 1; lane < lanes; ++lane)
                            assertEquals(expected, data.getFloat(offset + lane * laneStride), 0.00001f, label + " depth " + pixel);
                    }
                }
                assertEquals(!(flags.contains("OIT_TRANSMITTANCE") && flags.contains("OIT_ADDITIVE")), wrote, label);
            }
        }
    }

    private static float channel(ByteBuffer data, GpuFormat format, int offset) {
        return switch (format) {
            case RGBA8_UNORM -> Byte.toUnsignedInt(data.get(offset)) / 255f;
            case RGBA16_FLOAT -> Float.float16ToFloat(data.getShort(offset));
            case R32_FLOAT, RGBA32_FLOAT -> data.getFloat(offset);
            default -> throw new AssertionError(format);
        };
    }
}
