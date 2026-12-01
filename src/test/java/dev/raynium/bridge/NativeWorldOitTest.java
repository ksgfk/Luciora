package dev.raynium.bridge;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.DepthStencilState;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.UniformType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.raynium.client.pipeline.WorldAttachment;
import dev.raynium.client.pipeline.WorldFrameGraph;
import dev.raynium.client.pipeline.WorldOitCollector;
import dev.raynium.client.pipeline.WorldRenderQueue;
import dev.raynium.client.renderpearl.CommandTape;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.OptionalDouble;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.oit.OitPipelineSet;
import net.minecraft.client.renderer.oit.OitRenderPassProvider;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.resources.Identifier;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;

@Tag("native")
class NativeWorldOitTest {
    @TempDir
    Path directory;
    private static final int STRIDE = 512;
    private static final int USAGE = GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_TEXTURE_BINDING |
                                     GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST;
    private static final String VERTEX = """
        #version 450
        layout(location=0) in vec3 Position;
        void main(){gl_Position=vec4(Position,1);}
        """;
    private static final String FRAGMENT = """
        #version 450
        uniform sampler2D Sampler2;
        layout(location=0) out vec4 color;
        #if defined(OIT_DEPTH_BOUNDS)
        void main(){color=vec4(0.125,0.25,0.375,1);}
        #elif defined(OIT_TRANSMITTANCE)
        uniform sampler2D DepthBoundsSampler;
        layout(location=1) out vec4 second;
        void main(){color=texelFetch(DepthBoundsSampler,ivec2(gl_FragCoord.xy),0);second=vec4(0.5,0,0,0);}
        #else
        uniform sampler2D DepthBoundsSampler;
        uniform sampler2D Coeff0;
        uniform sampler2D Coeff1;
        layout(std140) uniform Extra { vec4 Tint; };
        void main(){ivec2 p=ivec2(gl_FragCoord.xy);
          color=vec4(texelFetch(Sampler2,ivec2(0),0).r,texelFetch(Coeff0,p,0).r,texelFetch(Coeff1,p,0).r,texelFetch(DepthBoundsSampler,p,0).r)+Tint;}
        #endif
        """;

    private static RenderPass reference(RayniumGpuDevice device, OitStage stage, OitRenderPassProvider.Parameters params, GpuSampler sampler) {
        var builder = RenderPassDescriptor.builder(stage::name).withDepthAttachment(params.depthTextureView);
        switch (stage) {
            case DEPTH_BOUNDS -> builder.withColorAttachment(params.depthBoundsTargetView);
            case TRANSMITTANCE -> {
                for (var coeff : params.transmittanceTargetViews)
                    builder.withColorAttachment(coeff);
            }
            case ACCUMULATE -> builder.withColorAttachment(params.accumulateTargetView);
        }
        var pass = device.createCommandEncoder().createRenderPass(builder.build());
        if (stage != OitStage.DEPTH_BOUNDS)
            pass.setUniform("DepthBoundsSampler", params.depthBoundsTargetView, sampler);
        if (stage == OitStage.ACCUMULATE)
            for (int i = 0; i < 2; ++i)
                pass.setUniform("Coeff" + i, params.transmittanceTargetViews[i], sampler);
        return pass;
    }

    private static CommandTape.TerrainView retainedQuad(CommandTape tape) {
        var frame = NativeTestSupport.solidFrame(1);
        frame.flags = NativeRenderer.IMPROVED_TRANSPARENCY;
        frame.meshes = List.of(new TerrainFixture.Mesh(1, NativeRenderPearlTest.terrainQuad(255), 8, 2));
        frame.indices = List.of(new TerrainFixture.Index(1, new int[] {0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4}));
        frame.instances = List.of(new TerrainFixture.Instance(0, 0, 0, 0));
        frame.visible = List.of(new TerrainFixture.Visible(1, -1, 0, 0, 1));
        var storage = tape.acquireViewStorage();
        return tape.addView(storage, frame.marshal(storage));
    }

    private static void depthPatch(RenderPass pass, CompiledRenderPipeline copyDepth, CompiledRenderPipeline mask, GpuTextureView depth, GpuTextureView boat, GpuSampler sampler) {
        try (pass) {
            pass.setPipeline(copyDepth);
            pass.setUniform("InSampler", depth, sampler);
            pass.draw(3, 1, 0, 0);
            WorldRenderQueue.WATER_MASK.mark(pass);
            pass.setPipeline(mask);
            pass.enableScissor(1, 0, 1, 1);
            pass.setUniform("InSampler", boat, sampler);
            pass.draw(3, 1, 0, 0);
        }
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void cloudAndBoatPatchesUseCulledBoundsBeforeCompositingOriginalDepth(NativeEnvironment.Backend api) throws Exception {
        var fragment = Identifier.parse("fixture:oit_geometry");
        var set = OitPipelineSet.builder("fixture_water", RenderPipeline.builder().withVertexShader("core/screenquad").withFragmentShader(fragment).withCull(false).withPrimitiveTopology(PrimitiveTopology.TRIANGLES)).build();
        String geometry = """
            #version 450
            layout(location=0) out vec4 a;
            #if defined(OIT_DEPTH_BOUNDS)
            void main() {gl_FragDepth=.75; a=vec4(0,.375,.875,0);}
            #elif defined(OIT_TRANSMITTANCE)
            uniform sampler2D DepthBoundsSampler;
            layout(location=1) out vec4 b;
            void main() {gl_FragDepth=.75; a=vec4(0); b=vec4(texelFetch(DepthBoundsSampler,ivec2(gl_FragCoord.xy),0).g,0,0,0);}
            #else
            uniform sampler2D Coeff1;
            uniform sampler2D DepthBoundsSampler;
            void main() {gl_FragDepth=.75; ivec2 p=ivec2(gl_FragCoord.xy); a=vec4(texelFetch(Coeff1,p,0).r,texelFetch(DepthBoundsSampler,p,0).g,0,0);}
            #endif
            """;
        String patch = "#version 450\nuniform sampler2D InSampler; void main(){gl_FragDepth=texelFetch(InSampler,ivec2(gl_FragCoord.xy),0).r+.125;}";
        var maskShader = Identifier.parse("fixture:mask");
        var maskPipeline = RenderPipeline.builder().withLocation(Identifier.parse("fixture:water_mask")).withVertexShader("core/screenquad").withFragmentShader(maskShader).withBindGroupLayout(BindGroupLayout.builder().withUniform("InSampler", UniformType.COMBINED_IMAGE_SAMPLER).build()).withDepthStencilState(DepthStencilState.DEFAULT).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).build();
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory);
             var sources = new NativeRenderPearlTest.Sources(Map.of(Identifier.parse("fixture:shaders/oit_geometry.fsh"), geometry,
                                                                    Identifier.parse("minecraft:shaders/core/terrain.vsh"), VERTEX,
                                                                    Identifier.parse("minecraft:shaders/core/terrain.fsh"), geometry,
                                                                    Identifier.parse("minecraft:shaders/core/blit_depth.fsh"), patch, Identifier.parse("fixture:shaders/mask.fsh"), patch));
             var mask = device.compilePipeline(maskPipeline, sources, Runnable::run).join().finishCompile();
             var copyDepth = device.compilePipeline(RenderPipelines.BLIT_DEPTH, sources, Runnable::run).join().finishCompile();
             var cloudDepth = device.compilePipeline(RenderPipelines.BLIT_DEPTH_DURING_DEPTH_BOUNDS, sources, Runnable::run).join().finishCompile();
             var copyBounds = device.compilePipeline(RenderPipelines.BLIT_DEPTH_BOUNDS, sources, Runnable::run).join().finishCompile();
             var cull = device.compilePipeline(RenderPipelines.OIT_DEPTH_BOUNDS_CULL, sources, Runnable::run).join().finishCompile();
             var composite = device.compilePipeline(RenderPipelines.OIT_COMPOSITE, sources, Runnable::run).join().finishCompile();
             var terrainTransmit = device.compilePipeline(RenderPipelines.OIT_TERRAIN_MULTIDRAW.transmittancePipeline(), sources, Runnable::run).join().finishCompile();
             var terrainAccumulate = device.compilePipeline(RenderPipelines.OIT_TERRAIN_MULTIDRAW.accumulatePipeline(), sources, Runnable::run).join().finishCompile();
             var atlas = renderer.createTexture(1, 1, 1, NativeTexture.Format.RGBA8);
             var atlasView = device.createTextureView(atlas);
             var cloud = device.compilePipeline(set.depthBoundsPipeline(), sources, Runnable::run).join().finishCompile();
             var transmit = device.compilePipeline(set.transmittancePipeline(), sources, Runnable::run).join().finishCompile();
             var accumulate = device.compilePipeline(set.accumulatePipeline(), sources, Runnable::run).join().finishCompile();
             var main = device.createTexture("scene", USAGE, GpuFormat.RGBA8_UNORM, 2, 1, 1, 1); var mv = device.createTextureView(main);
             var depth = device.createTexture("main depth", USAGE, GpuFormat.D32_FLOAT, 2, 1, 1, 1); var dv = device.createTextureView(depth);
             var terrain = device.createTexture("water depth", USAGE, GpuFormat.D32_FLOAT, 2, 1, 1, 1); var tv = device.createTextureView(terrain);
             var cloudZ = device.createTexture("cloud depth", USAGE, GpuFormat.D32_FLOAT, 2, 1, 1, 1); var cv = device.createTextureView(cloudZ);
             var boat = device.createTexture("boat mask depth", USAGE, GpuFormat.D32_FLOAT, 2, 1, 1, 1); var bv = device.createTextureView(boat);
             var raw = device.createTexture("original bounds", USAGE, GpuFormat.RGBA32_FLOAT, 2, 1, 1, 1); var rv = device.createTextureView(raw);
             var culled = device.createTexture("culled bounds", USAGE, GpuFormat.RGBA32_FLOAT, 2, 1, 1, 1); var culledView = device.createTextureView(culled);
             var coeff0 = device.createTexture("coeff0", USAGE, GpuFormat.RGBA16_FLOAT, 2, 1, 1, 1); var c0 = device.createTextureView(coeff0);
             var coeff1 = device.createTexture("coeff1", USAGE, GpuFormat.RGBA16_FLOAT, 2, 1, 1, 1); var c1 = device.createTextureView(coeff1);
             var sums = device.createTexture("accumulation", USAGE, GpuFormat.RGBA16_FLOAT, 2, 1, 1, 1); var sv = device.createTextureView(sums);
             var projection = NativeWorldFeaturesTest.makeUbo(device, 64, b -> b.putMat4f(new Matrix4f().translation(0, 0, .5f)));
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 14 * STRIDE)) {
            CommandEncoder encoder = device.createCommandEncoder();
            var scene = RenderPassDescriptor.builder(() -> "main").withColorAttachment(mv).withDepthAttachment(dv).build();
            var water = RenderPassDescriptor.builder(() -> "water").withDepthAttachment(tv).build();
            for (int lane = 0; lane < 2; ++lane) {
                int offset = lane * 7 * STRIDE;
                boolean grouped = lane == 1;
                encoder.clearColorAndDepthTextures(main, new Vector4f(0, 0, 1, 1), depth, .125);
                encoder.clearDepthTexture(boat, .75);
                encoder.clearColorTexture(raw, new Vector4f(-.125f, 2, .625f, .5f));
                for (var image : List.of(coeff0, coeff1, sums))
                    encoder.clearColorTexture(image, new Vector4f(0));
                var tape = device.currentBatch();
                var material = new TextureViewAndSampler(atlasView, sampler);
                var view = grouped ? retainedQuad(tape) : null;
                Runnable stages = () -> {
                    depthPatch(grouped ? device.openWorldStage(water) : encoder.createRenderPass(water), copyDepth, mask, dv, bv, sampler);
                    if (!grouped)
                        encoder.copyTextureToBuffer(terrain, read, offset, () -> {}, 0);
                    try (var p = encoder.createRenderPass(RenderPassDescriptor.builder(() -> "cull bounds").withColorAttachment(culledView).withDepthAttachment(dv).build())) {
                        p.setPipeline(copyBounds);
                        p.setUniform("InSampler", rv, sampler);
                        p.draw(3, 1, 0, 0);
                        p.setPipeline(cull);
                        p.setUniform("DepthBoundsSampler", rv, sampler);
                        p.setUniform("Projection", projection);
                        p.draw(3, 1, 0, 0);
                    }
                    if (!grouped)
                        encoder.copyTextureToBuffer(culled, read, offset + STRIDE, () -> {}, 0);
                    var params = new OitRenderPassProvider.Parameters(culledView, new GpuTextureView[] {c0, c1}, sv, cv);
                    var bounds = OitStage.DEPTH_BOUNDS;
                    try (var p = grouped ? WorldOitCollector.open(device, bounds, params, ignored -> {}, sampler) : reference(device, bounds, params, sampler)) {
                        WorldRenderQueue.CLOUDS.mark(p, bounds);
                        p.setPipeline(cloudDepth);
                        p.setUniform("InSampler", dv, sampler);
                        p.draw(3, 1, 0, 0);
                        p.setPipeline(cloud);
                        p.enableScissor(0, 0, 1, 1);
                        p.draw(3, 1, 0, 0);
                    }
                    if (!grouped) {
                        encoder.copyTextureToBuffer(cloudZ, read, offset + 2 * STRIDE, () -> {}, 0);
                        depthPatch(encoder.createRenderPass(water), copyDepth, mask, dv, bv, sampler);
                        encoder.copyTextureToBuffer(terrain, read, offset + 3 * STRIDE, () -> {}, 0);
                    }
                    var terrainParams = new OitRenderPassProvider.Parameters(culledView, new GpuTextureView[] {c0, c1}, sv, tv);
                    for (var stage : List.of(OitStage.TRANSMITTANCE, OitStage.ACCUMULATE)) {
                        try (var p = grouped ? WorldOitCollector.open(device, stage, terrainParams, ignored -> {}, sampler) : reference(device, stage, terrainParams, sampler)) {
                            if (grouped) {
                                p.setPipeline(stage == OitStage.TRANSMITTANCE ? terrainTransmit : terrainAccumulate);
                                RayniumGpuDevice.recordTerrainStage(p, view, 3 + stage.ordinal(), material, material, true);
                            } else {
                                p.setPipeline(stage == OitStage.TRANSMITTANCE ? transmit : accumulate);
                                p.draw(3, 1, 0, 0);
                            }
                        }
                    }
                    if (!grouped)
                        encoder.copyTextureToBuffer(culled, read, offset + 4 * STRIDE, () -> {}, 0);
                    try (var p = encoder.createRenderPass(scene)) {
                        p.setPipeline(composite);
                        p.setUniform("Sampler0", sv, sampler);
                        p.setUniform("Coeff0", c0, sampler);
                        p.setUniform("Coeff1", c1, sampler);
                        p.setUniform("DepthBoundsSampler", rv, sampler);
                        p.draw(3, 1, 0, 0);
                    }
                };
                if (grouped) {
                    device.recordWorldNode(scene, Map.of(WorldAttachment.DEPTH_BOUNDS, raw, WorldAttachment.CULLED_BOUNDS, culled, WorldAttachment.TRANSMITTANCE_0, coeff0, WorldAttachment.TRANSMITTANCE_1, coeff1, WorldAttachment.ACCUMULATION, sums, WorldAttachment.CLOUD_DEPTH, cloudZ, WorldAttachment.WATER_DEPTH, terrain),
                                           null, WorldFrameGraph.MAIN, stages);
                    for (var result : List.of(cloudZ, terrain, culled))
                        encoder.copyTextureToBuffer(result, read, offset + (result == cloudZ ? 2 : result == terrain ? 3
                                                                                                                     : 4) *
                                                                               STRIDE,
                                                    () -> {}, 0);
                } else
                    stages.run();
                encoder.copyTextureToBuffer(main, read, offset + 5 * STRIDE, () -> {}, 0);
                encoder.copyTextureToBuffer(depth, read, offset + 6 * STRIDE, () -> {}, 0);
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            try (var mapped = read.slice().map(true, false)) {
                var samples = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                for (int lane = 0; lane < 2; ++lane)
                    for (int x = 0; x < 2; ++x) {
                        int base = lane * 7 * STRIDE;
                        if (lane == 0) {
                            assertEquals(x == 0 ? .25f : .875f, samples.getFloat(base + x * 4), "first water patch");
                            assertEquals(1f / 3, samples.getFloat(base + STRIDE + x * 16 + 4), .00001f, "cull");
                        }
                        assertEquals(.625f, samples.getFloat(base + 2 * STRIDE + x * 4), "cloud depth");
                        assertEquals(x == 0 ? .625f : .875f, samples.getFloat(base + 3 * STRIDE + x * 4), "second water patch");
                        assertEquals(x == 0 ? .875f : .625f, samples.getFloat(base + 4 * STRIDE + x * 16 + 8), "cloud bounds");
                        assertEquals(x == 0 ? 0xffff6060 : 0xffff0000, samples.getInt(base + 5 * STRIDE + x * 4), "composite color");
                        assertEquals(x == 0 ? .625f : .5f, samples.getFloat(base + 6 * STRIDE + x * 4), "composite depth");
                    }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void stageSpecificModDrawsAndBindingsMatchImmediatePasses(NativeEnvironment.Backend api) throws Exception {
        var id = Identifier.parse("fixture:oit");
        var set = RenderPipelines.register(OitPipelineSet.builder("entity",
                                                                  RenderPipeline.builder().withVertexShader(id).withFragmentShader(id).withCull(false).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withVertexBinding(0, DefaultVertexFormat.POSITION).withBindGroupLayout(BindGroupLayout.builder().withUniform("Sampler2", UniformType.COMBINED_IMAGE_SAMPLER).withUniform("Extra", UniformType.UNIFORM_BUFFER).build()))
                                               .withoutDepthTest()
                                               .build());
        int usage = GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST;
        var geometry = ByteBuffer.allocateDirect(36).order(ByteOrder.nativeOrder());
        geometry.asFloatBuffer().put(new float[] {-1, -1, 0.5f, 3, -1, 0.5f, -1, 3, 0.5f});
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory);
             var sources = new NativeRenderPearlTest.Sources(Map.of(Identifier.parse("fixture:shaders/oit.vsh"), VERTEX, Identifier.parse("fixture:shaders/oit.fsh"), FRAGMENT));
             var helpers = new NativeRenderPearlTest.Sources(Map.of(
                 Identifier.parse("minecraft:shaders/core/blit_screen.fsh"), "#version 450\nlayout(location=0) out vec4 color; void main(){color=vec4(.75,0,0,0);}",
                 Identifier.parse("minecraft:shaders/core/oit_depth_bounds_cull.fsh"), "#version 450\nlayout(location=0) out vec4 color; void main(){ discard; }",
                 Identifier.parse("minecraft:shaders/core/oit_composite.fsh"), "#version 450\nlayout(location=0) out vec4 color; void main(){ discard; }"));
             var copyBounds = device.compilePipeline(RenderPipelines.BLIT_DEPTH_BOUNDS, helpers, Runnable::run).join().finishCompile();
             var cull = device.compilePipeline(RenderPipelines.OIT_DEPTH_BOUNDS_CULL, helpers, Runnable::run).join().finishCompile();
             var composite = device.compilePipeline(RenderPipelines.OIT_COMPOSITE, helpers, Runnable::run).join().finishCompile();
             var boundsProgram = device.compilePipeline(set.depthBoundsPipeline(), sources, Runnable::run).join().finishCompile();
             var coeffProgram = device.compilePipeline(set.transmittancePipeline(), sources, Runnable::run).join().finishCompile();
             var accumProgram = device.compilePipeline(set.accumulatePipeline(), sources, Runnable::run).join().finishCompile();
             var main = device.createTexture("main", usage, GpuFormat.RGBA32_FLOAT, 3, 1, 1, 1); var mainView = device.createTextureView(main);
             var depth = device.createTexture("depth", usage, GpuFormat.D32_FLOAT, 3, 1, 1, 1); var depthView = device.createTextureView(depth);
             var bounds = device.createTexture("bounds", usage, GpuFormat.RGBA32_FLOAT, 3, 1, 1, 1); var boundsView = device.createTextureView(bounds);
             var culled = device.createTexture("culled", usage, GpuFormat.RGBA32_FLOAT, 3, 1, 1, 1); var culledView = device.createTextureView(culled);
             var a = device.createTexture("coeff0", usage, GpuFormat.RGBA16_FLOAT, 3, 1, 1, 1); var av = device.createTextureView(a);
             var b = device.createTexture("coeff1", usage, GpuFormat.RGBA16_FLOAT, 3, 1, 1, 1); var bv = device.createTextureView(b);
             var accum = device.createTexture("accum", usage, GpuFormat.RGBA16_FLOAT, 3, 1, 1, 1); var accumView = device.createTextureView(accum);
             var vb = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, geometry);
             var extra = NativeWorldFeaturesTest.makeUbo(device, 16, uniform -> uniform.putVec4(0.125f, 0, 0, 0));
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty());
             var read = device.createBuffer(null, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 8 * STRIDE)) {
            var programs = List.of(boundsProgram, coeffProgram, accumProgram);
            var encoder = device.createCommandEncoder();
            var target = RenderPassDescriptor.builder(() -> "main").withColorAttachment(mainView).withDepthAttachment(depthView).build();
            for (int lane = 0; lane < 2; ++lane) {
                boolean collect = lane != 0;
                var params = new OitRenderPassProvider.Parameters(boundsView, new GpuTextureView[] {av, bv}, accumView, depthView);
                for (var value : List.of(bounds, a, b, accum))
                    encoder.clearColorTexture(value, new Vector4f(0));
                encoder.clearColorTexture(culled, new Vector4f(0.75f, 0, 0, 0));
                encoder.clearColorTexture(main, new Vector4f(0.25f, 0, 0, 1));
                Runnable stages = () -> {
                    if (collect) {
                        var copyTarget = RenderPassDescriptor.builder(() -> "copy bounds").withColorAttachment(culledView).build();
                        var cullTarget = RenderPassDescriptor.builder(() -> "cull bounds").withColorAttachment(culledView).withDepthAttachment(depthView).build();
                        fullscreen(device, copyTarget, copyBounds);
                        fullscreen(device, cullTarget, cull);
                        fullscreen(device, target, composite);
                    }
                    for (var stage : OitStage.values()) {
                        try (var pass = collect ? WorldOitCollector.open(device, stage, params, ignored -> {}, sampler) : reference(device, stage, params, sampler)) {
                            WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.mark(pass, stage);
                            pass.setPipeline(programs.get(stage.ordinal()));
                            pass.setVertexBuffer(0, vb.slice());
                            pass.enableScissor(0, 0, 3 - stage.ordinal(), 1);
                            if (stage == OitStage.ACCUMULATE) {
                                pass.setUniform("Sampler2", mainView, sampler);
                                pass.setUniform("Extra", extra);
                            }
                            pass.draw(3, 1, 0, 0);
                        }
                        if (stage == OitStage.DEPTH_BOUNDS)
                            params.setDepthBoundsTargetView(culledView);
                    }
                };
                if (collect)
                    device.recordWorldNode(target, Map.of(WorldAttachment.DEPTH_BOUNDS, bounds, WorldAttachment.CULLED_BOUNDS, culled, WorldAttachment.TRANSMITTANCE_0, a, WorldAttachment.TRANSMITTANCE_1, b, WorldAttachment.ACCUMULATION, accum), null, WorldFrameGraph.MAIN, stages);
                else
                    stages.run();
                var images = List.of(bounds, a, b, accum);
                for (int i = 0; i < 4; ++i)
                    encoder.copyTextureToBuffer(images.get(i), read, (lane * 4 + i) * STRIDE, () -> {}, 0);
            }
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            float[][] expected = {{0.125f, 0.25f, 0.375f, 1}, {0.75f, 0, 0, 0}, {0.5f, 0, 0, 0}, {0.375f, 0.75f, 0.5f, 0.75f}};
            try (var mapped = read.slice().map(true, false)) {
                var bytes = mapped.data().order(ByteOrder.LITTLE_ENDIAN);
                for (int lane = 0; lane < 2; ++lane)
                    for (int i = 0; i < 4; ++i)
                        for (int x = 0; x < 3; ++x)
                            for (int c = 0; c < 4; ++c) {
                                int step = i == 0 ? 4 : 2;
                                int offset = (lane * 4 + i) * STRIDE + (4 * x + c) * step;
                                float value = i == 0 ? bytes.getFloat(offset) : Float.float16ToFloat(bytes.getShort(offset));
                                assertEquals(x < (i == 0 ? 3 : i == 3 ? 1
                                                                      : 2)
                                                 ? expected[i][c]
                                                 : 0,
                                             value,
                                             "lane " + lane + " target " + i + " pixel " + x + " channel " + c);
                            }
            }
        } finally {
            RenderPipelines.register(RenderPipelines.OIT_ENTITY);
        }
    }
    private static void fullscreen(RayniumGpuDevice device, RenderPassDescriptor desc, CompiledRenderPipeline pipeline) {
        try (var pass = device.openWorldStage(desc)) {
            pass.setPipeline(pipeline);
            pass.draw(3, 1, 0, 0);
        }
    }
}
