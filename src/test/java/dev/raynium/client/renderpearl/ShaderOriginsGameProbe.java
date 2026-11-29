package dev.raynium.client.renderpearl;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.raynium.client.pipeline.WorldAttachment;
import dev.raynium.client.pipeline.WorldFrameGraph;
import dev.raynium.client.pipeline.WorldOitCollector;
import dev.raynium.client.pipeline.WorldRenderQueue;
import dev.raynium.client.world.WorldModelCaptureScope;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.BindGroupLayouts;
import net.minecraft.client.renderer.LevelTargetBundle;
import net.minecraft.client.renderer.PostChain;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.SubmitNodeStorage;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import net.minecraft.client.renderer.feature.FeatureRenderDispatcher;
import net.minecraft.client.renderer.oit.OitRenderPassProvider;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.resources.Identifier;
import net.minecraft.world.phys.shapes.Shapes;
import org.joml.Vector4f;

/** Loaded as a separate Fabric mod by tools/test_shader_origins.py. */
public final class ShaderOriginsGameProbe implements ClientModInitializer {
    private static final String BLUE_PACK = "file/raynium-origin-bgra.zip";
    private static final String GREEN_PACK = "file/raynium-origin-grba.zip";
    private static final Identifier OUTLINE = Identifier.withDefaultNamespace("entity_outline");
    private boolean started;

    @Override
    public void onInitializeClient() {
        ClientTickEvents.END_CLIENT_TICK.register(client -> {
            if (!client.isGameLoadFinished() || started)
                return;
            started = true;
            try {
                var registered = RenderPipelines.register(cloneEntity("registered"));
                var lazy = cloneEntity("lazy");
                verify(client, registered, lazy, false);
                verifyMarker(0, 0xff0000);
                writeOverride(client, "bgra");
                writeOverride(client, "grba");
                var repository = client.getResourcePackRepository();
                repository.reload();
                require(repository.addPack(BLUE_PACK), "select blue ZIP");
                client.reloadResourcePacks().thenComposeAsync(ignored -> {
                                                verify(client, registered, lazy, true);
                                                verifyMarker(1, 0x0000ff);
                                                require(repository.removePack(BLUE_PACK) && repository.addPack(GREEN_PACK), "select green ZIP");
                                                return client.reloadResourcePacks();
                                            }, client).thenComposeAsync(ignored -> {
                                                          verify(client, registered, lazy, true);
                                                          verifyMarker(2, 0x00ff00);
                                                          require(repository.removePack(GREEN_PACK), "deselect ZIP");
                                                          return client.reloadResourcePacks();
                                                      }, client).thenAcceptAsync(ignored -> {
                                                                    verify(client, registered, lazy, false);
                                                                    verifyMarker(3, 0xff0000);
                                                                    try {
                                                                        Files.writeString(client.gameDirectory.toPath().resolve("shader-origins.ok"), "default red, ZIP blue, ZIP green, restored red");
                                                                    } catch (IOException e) {
                                                                        throw new IllegalStateException(e);
                                                                    }
                                                                }, client).whenCompleteAsync((ignored, error) -> finish(client, error), client);
            } catch (Throwable error) {
                finish(client, error);
            }
        });
    }

    private static RenderPipeline cloneEntity(String name) {
        return RenderPipeline.builder(RenderPipelines.ENTITY_SNIPPET).withLocation(Identifier.fromNamespaceAndPath("raynium_origin_test", name)).withBindGroupLayout(BindGroupLayouts.SAMPLER1).withColorTargetState(ColorTargetState.DEFAULT).build();
    }

    private static void verify(Minecraft client, RenderPipeline registered, RenderPipeline lazy, boolean overridden) {
        var device = (RayniumGpuDevice)RenderSystem.getDevice();
        for (var clone : List.of(registered, lazy)) {
            var frontend = (FrontendRenderPipeline)RenderSystem.getCompiledPipeline(clone);
            require(((RayniumPipeline)frontend.backendRenderPipeline()).origin == ShaderOrigins.Kind.CUSTOM, "custom pipeline provenance");
            require(!device.supportsInstanced(clone, "entity"), "custom pipeline stays on immediate draws");
        }
        require(device.supportsInstanced(RenderPipelines.ENTITY_SOLID, "entity"), "default solid entity");
        require(device.supportsInstanced(RenderPipelines.OIT_ENTITY.depthBoundsPipeline(), "entity") == !overridden, "nested bounds include owner");
        require(device.supportsInstanced(RenderPipelines.OIT_ENTITY.accumulatePipeline(), "entity"), "accumulation ignores inactive include");
        verifyShadowGroup(client, overridden);
        for (String name : List.of("blur", "creeper", "entity_outline", "invert", "spider")) {
            var id = Identifier.withDefaultNamespace(name);
            var chain = Objects.requireNonNull(client.getShaderManager().getPostChain(id, LevelTargetBundle.OUTLINE_TARGETS));
            verifyChain(chain, overridden && id.equals(OUTLINE) ? ShaderOrigins.Kind.CUSTOM : ShaderOrigins.Kind.VANILLA);
        }
    }

    private static void verifyShadowGroup(Minecraft client, boolean overridden) {
        var device = (RayniumGpuDevice)RenderSystem.getDevice();
        var oit = RenderPipelines.OIT_ENTITY_SHADOW;
        require(device.supportsInstanced(RenderPipelines.ENTITY_SHADOW, "shadow"), "ordinary shadow companion");
        require(device.supportsInstanced(oit.depthBoundsPipeline(), "shadow") == !overridden, "shadow bounds source");
        require(device.supportsInstanced(oit.transmittancePipeline(), "shadow"), "shadow transmittance source");
        require(device.supportsInstanced(oit.accumulatePipeline(), "shadow"), "shadow accumulation source");

        var state = client.gameRenderer.gameRenderState();
        boolean improved = state.optionsRenderState.improvedTransparency;
        state.optionsRenderState.improvedTransparency = true;
        var nodes = new SubmitNodeStorage();
        nodes.setUseImprovedTransparency(true);
        nodes.submitShadow(new PoseStack(), 1, List.of(new EntityRenderState.ShadowPiece(0, 0, 0, Shapes.block(), 0.5f)));
        try (var main = target(device, GpuFormat.RGBA8_UNORM); var mainView = device.createTextureView(main);
             var culled = target(device, GpuFormat.RGBA32_FLOAT); var culledView = device.createTextureView(culled);
             var bounds = target(device, GpuFormat.RGBA32_FLOAT); var boundsView = device.createTextureView(bounds);
             var coefficients0 = target(device, GpuFormat.RGBA16_FLOAT); var view0 = device.createTextureView(coefficients0);
             var coefficients1 = target(device, GpuFormat.RGBA16_FLOAT); var view1 = device.createTextureView(coefficients1);
             var accumulation = target(device, GpuFormat.RGBA16_FLOAT); var accumulationView = device.createTextureView(accumulation);
             var depth = target(device, GpuFormat.D32_FLOAT); var depthView = device.createTextureView(depth)) {
            var parameters = new OitRenderPassProvider.Parameters(boundsView, new GpuTextureView[] {view0, view1}, accumulationView, depthView);
            FeatureRenderDispatcher.PreparedFrame frame;
            WorldModelCaptureScope.enter();
            try {
                frame = client.gameRenderer.featureRenderDispatcher().prepareFrame(nodes);
            } finally {
                WorldModelCaptureScope.exit();
            }
            try (frame) {
                RenderSystem.resizeAllAutoStorageIndexBuffers();
                var encoder = device.createCommandEncoder();
                encoder.clearColorTexture(bounds, new Vector4f(-Float.MAX_VALUE, 0, 0, 0));
                var target = RenderPassDescriptor.builder(() -> "Shadow group fixture").withColorAttachment(mainView).withDepthAttachment(depthView).build();
                var nearest = RenderSystem.getSamplerCache().getClampToEdge(FilterMode.NEAREST);
                var worlds = ((CommandTape.Storage)field(device.currentBatch(), "storage")).worlds;
                var draws = (CommandTape.Stream)field(worlds, "draws");
                var instances = (CommandTape.Stream)field(worlds, "instances");
                var attachments = Map.of(WorldAttachment.DEPTH_BOUNDS, bounds, WorldAttachment.CULLED_BOUNDS, culled,
                                         WorldAttachment.TRANSMITTANCE_0, coefficients0, WorldAttachment.TRANSMITTANCE_1, coefficients1,
                                         WorldAttachment.ACCUMULATION, accumulation);
                device.recordWorldNode(target, attachments, null, WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                    try (var pass = device.openWorldStage()) {
                        RenderSystem.bindDefaultUniforms(pass);
                        pass.setPipeline(RenderSystem.getCompiledPipeline(RenderPipelines.BLIT_DEPTH_BOUNDS));
                        pass.setUniform("InSampler", boundsView, nearest);
                        pass.draw(3, 1, 0, 0);
                        pass.setPipeline(RenderSystem.getCompiledPipeline(RenderPipelines.OIT_DEPTH_BOUNDS_CULL));
                        pass.setUniform("DepthBoundsSampler", boundsView, nearest);
                        pass.draw(3, 1, 0, 0);
                        pass.setPipeline(RenderSystem.getCompiledPipeline(RenderPipelines.OIT_COMPOSITE));
                        pass.setUniform("Sampler0", accumulationView, nearest);
                        pass.setUniform("Coeff0", view0, nearest);
                        pass.setUniform("Coeff1", view1, nearest);
                        pass.draw(3, 1, 0, 0);
                    }
                    for (var stage : OitStage.values()) {
                        long drawStart = draws.position(), instanceStart = instances.position();
                        try (var pass = WorldOitCollector.open(device, stage, stage::name, parameters, RenderSystem::bindDefaultUniforms, nearest)) {
                            WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.mark(pass, stage);
                            frame.executeOit(stage, pass);
                        }
                        require((draws.position() - drawStart) / 72 == (overridden ? 1 : 0), stage + " shadow draw count");
                        require((instances.position() - instanceStart) / 88 == (overridden ? 0 : 1), stage + " shadow instance count");
                        if (stage == OitStage.DEPTH_BOUNDS)
                            parameters.setDepthBoundsTargetView(culledView);
                    }
                });
            }
            var encoder = device.createCommandEncoder();
            try (var fence = encoder.createFence()) {
                encoder.submit();
                require(fence.awaitCompletion(-1), "shadow feature frame completed");
            }
        } catch (ReflectiveOperationException error) {
            throw new IllegalStateException(error);
        } finally {
            state.optionsRenderState.improvedTransparency = improved;
        }
    }

    private static GpuTexture target(RayniumGpuDevice device, GpuFormat format) {
        return device.createTexture("Shadow probe " + format, GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_COPY_DST,
                                    format, 4, 4, 1, 1);
    }

    private static void verifyChain(PostChain chain, ShaderOrigins.Kind expected) {
        try {
            var passes = (List<?>)field(chain, "passes");
            require(!passes.isEmpty(), "loaded outline chain");
            for (var pass : passes) {
                var pipeline = (RenderPipeline)field(pass, "pipeline");
                var frontend = (FrontendRenderPipeline)RenderSystem.getCompiledPipeline(pipeline);
                var compiled = (RayniumPipeline)frontend.backendRenderPipeline();
                require(compiled.origin == expected, "post stage provenance " + pipeline.getLocation());
            }
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
    }

    private static Object field(Object owner, String name) throws ReflectiveOperationException {
        var field = owner.getClass().getDeclaredField(name);
        field.setAccessible(true);
        return field.get(owner);
    }

    private static void verifyMarker(int round, int rgb) {
        var device = (RayniumGpuDevice)RenderSystem.getDevice();
        long base = 800000 + 10L * round;
        var lazy = RenderPipeline.builder(RenderPipelines.ENTITY_SHADOW_SNIPPET)
                       .withLocation(Identifier.fromNamespaceAndPath("raynium_origin_test", "shadow_" + round))
                       .withColorTargetState(new ColorTargetState(BlendFunction.TRANSLUCENT))
                       .build();
        var required = RenderSystem.getCompiledPipeline(RenderPipelines.ENTITY_SHADOW);
        ShadowReloadProbe.record(device, required, base, base + 1);
        ShadowReloadProbe.record(device, RenderSystem.getCompiledPipeline(lazy), base + 2, base + 3);
        device.createCommandEncoder().submit();
        device.nativeRenderer().flush();
        for (int i = 0; i < 4; ++i)
            ShadowReloadProbe.check(device, base + i, rgb);
        if (round > 0) {
            int previous = switch (round) { case 1 -> 0xff0000; case 2 -> 0x0000ff; default -> 0x00ff00; };
            ShadowReloadProbe.check(device, base - 6, previous);
            ShadowReloadProbe.check(device, base - 5, previous);
        }
        if (round < 3)
            ShadowReloadProbe.record(device, required, base + 4, base + 5);
    }

    private static void writeOverride(Minecraft client, String swizzle) throws IOException {
        var dir = client.gameDirectory.toPath().resolve("resourcepacks");
        Files.createDirectories(dir);
        try (var zip = new ZipOutputStream(Files.newOutputStream(dir.resolve("raynium-origin-" + swizzle + ".zip")))) {
            zip.putNextEntry(new ZipEntry("pack.mcmeta"));
            zip.write("{\"pack\":{\"description\":\"Raynium origin test\",\"min_format\":[97,1],\"max_format\":[97,1]}}".getBytes(StandardCharsets.UTF_8));
            zip.closeEntry();
            zip.putNextEntry(new ZipEntry("assets/raynium/raynium/shaders/default.rnsp"));
            try (var pack = Objects.requireNonNull(ShaderOriginsGameProbe.class.getResourceAsStream("/fixtures/" + swizzle + ".rnsp"))) {
                pack.transferTo(zip);
            }
            zip.closeEntry();
            for (String name : List.of("assets/minecraft/shaders/include/oit_depth_bounds.glsl", "assets/minecraft/post_effect/entity_outline.json")) {
                zip.putNextEntry(new ZipEntry(name));
                try (var original = Objects.requireNonNull(ShaderOriginsGameProbe.class.getResourceAsStream("/" + name))) {
                    original.transferTo(zip);
                }
                zip.closeEntry();
            }
        }
    }

    private static void require(boolean condition, String message) {
        if (!condition)
            throw new AssertionError(message);
    }

    private static void finish(Minecraft client, Throwable error) {
        if (error != null)
            error.printStackTrace(System.err);
        client.stop();
    }
}
