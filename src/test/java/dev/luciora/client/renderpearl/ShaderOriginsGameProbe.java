package dev.luciora.client.renderpearl;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.bridge.TestPipelines;
import dev.luciora.bridge.TestRenderTarget;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.pipeline.WorldOitCollector;
import dev.luciora.client.pipeline.WorldRenderQueue;
import dev.luciora.client.world.WorldModelCaptureScope;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;
import java.util.Objects;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.BindGroupLayouts;
import net.minecraft.client.renderer.LevelTargetBundle;
import net.minecraft.client.renderer.PostChain;
import net.minecraft.client.renderer.SubmitNodeStorage;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import net.minecraft.client.renderer.feature.FeatureRenderDispatcher;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.client.renderer.pipeline.variant.EntityRenderPipelineVariant;
import net.minecraft.resources.Identifier;
import net.minecraft.world.phys.shapes.Shapes;
import org.joml.Matrix4f;

/** Loaded as a separate Fabric mod by tools/test_shader_origins.py. */
public final class ShaderOriginsGameProbe implements ClientModInitializer {
    private static final String BLUE_PACK = "file/luciora-origin-bgra.zip";
    private static final String GREEN_PACK = "file/luciora-origin-grba.zip";
    private static final Identifier OUTLINE = Identifier.withDefaultNamespace("entity_outline");
    private boolean started;

    @Override
    public void onInitializeClient() {
        ClientTickEvents.END_CLIENT_TICK.register(client -> {
            if (!client.isGameLoadFinished() || started)
                return;
            started = true;
            try {
                var registered = cloneEntity("registered");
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
        return TestPipelines.copy(RenderPipelines.entity(new RenderPipelines.EntityParameters(EntityRenderPipelineVariant.SOLID, null))).withLocation(Identifier.fromNamespaceAndPath("luciora_origin_test", name)).withBindGroupLayout(BindGroupLayouts.SAMPLER1).withColorTargetState(ColorTargetState.DEFAULT).build();
    }

    private static void verify(Minecraft client, RenderPipeline registered, RenderPipeline lazy, boolean overridden) {
        var device = (LucioraGpuDevice)RenderSystem.getDevice();
        for (var clone : List.of(registered, lazy)) {
            var frontend = (FrontendRenderPipeline)RenderSystem.getCompiledPipeline(clone, TestPipelines.subpass(clone));
            require(((LucioraPipeline)frontend.backendRenderPipeline()).origin == ShaderOrigins.Kind.CUSTOM, "custom pipeline provenance");
            require(!device.supportsInstanced(clone, "entity"), "custom pipeline stays on immediate draws");
        }
        require(hasCompanion(device, RenderPipelines.entity(new RenderPipelines.EntityParameters(EntityRenderPipelineVariant.SOLID, null)), "entity"), "default solid entity");
        require(hasCompanion(device, RenderPipelines.entity(new RenderPipelines.EntityParameters(EntityRenderPipelineVariant.TRANSLUCENT, OitStage.DEPTH_BOUNDS)), "entity") == !overridden, "nested bounds include owner");
        require(hasCompanion(device, RenderPipelines.entity(new RenderPipelines.EntityParameters(EntityRenderPipelineVariant.TRANSLUCENT, OitStage.ACCUMULATE)), "entity"), "accumulation ignores inactive include");
        verifyShadowGroup(client, overridden);
        for (String name : List.of("blur", "creeper", "entity_outline", "invert", "spider")) {
            var id = Identifier.withDefaultNamespace(name);
            var chain = Objects.requireNonNull(client.getShaderManager().getPostChain(id, LevelTargetBundle.OUTLINE_TARGETS));
            verifyChain(chain, overridden && id.equals(OUTLINE) ? ShaderOrigins.Kind.CUSTOM : ShaderOrigins.Kind.VANILLA);
        }
    }

    private static boolean hasCompanion(LucioraGpuDevice device, RenderPipeline pipeline, String mode) {
        // The menu does not eagerly compile all of the world's OIT subpasses.
        var frontend = (FrontendRenderPipeline)RenderSystem.getCompiledPipeline(pipeline, TestPipelines.subpass(pipeline));
        var compiled = (LucioraPipeline)frontend.backendRenderPipeline();
        require(compiled.supportsInstanced(mode) == device.supportsInstanced(pipeline, mode), "pipeline registry " + pipeline.getLocation());
        return compiled.supportsInstanced(mode);
    }

    private static void verifyShadowGroup(Minecraft client, boolean overridden) {
        var device = (LucioraGpuDevice)RenderSystem.getDevice();
        require(hasCompanion(device, RenderPipelines.entityShadow(null), "shadow"), "ordinary shadow companion");
        require(hasCompanion(device, RenderPipelines.entityShadow(OitStage.DEPTH_BOUNDS), "shadow") == !overridden, "shadow bounds source");
        require(hasCompanion(device, RenderPipelines.entityShadow(OitStage.TRANSMITTANCE), "shadow"), "shadow transmittance source");
        require(hasCompanion(device, RenderPipelines.entityShadow(OitStage.ACCUMULATE), "shadow"), "shadow accumulation source");

        var state = client.gameRenderer.gameRenderState();
        boolean improved = state.optionsRenderState.improvedTransparency;
        state.optionsRenderState.improvedTransparency = true;
        var nodes = new SubmitNodeStorage();
        nodes.setUseImprovedTransparency(true);
        nodes.submitShadow(new PoseStack(), 1, List.of(new EntityRenderState.ShadowPiece(0, 0, 0, Shapes.block(), 0.5f)));
        try (var main = target(device, GpuFormat.RGBA8_UNORM); var mainView = device.createTextureView(main);
             var depth = target(device, GpuFormat.D32_FLOAT); var depthView = device.createTextureView(depth)) {
            FeatureRenderDispatcher.PreparedFrame frame;
            WorldModelCaptureScope.enter();
            try {
                frame = client.gameRenderer.featureRenderDispatcher().prepareFrame(nodes);
            } finally {
                WorldModelCaptureScope.exit();
            }
            try (frame) {
                RenderSystem.resizeAllAutoStorageIndexBuffers();
                var target = new TestRenderTarget(() -> "Shadow group fixture").withColorAttachment(mainView).withDepthAttachment(depthView).build();
                var worlds = ((CommandTape.Storage)field(device.currentBatch(), "storage")).worlds;
                var draws = (CommandTape.Stream)field(worlds, "draws");
                var instances = (CommandTape.Stream)field(worlds, "instances");
                device.recordWorldNode(target, null, WorldOitCollector.view(new Matrix4f(), 2), WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {
                    WorldOitCollector.record(device, target,
                        RenderSystem::bindDefaultUniforms, (stage, pass) -> {
                            long drawStart = draws.position(), instanceStart = instances.position();
                            WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.mark(pass, stage);
                            frame.executeOit(stage, pass);
                            require((draws.position() - drawStart) / 72 == (overridden ? 1 : 0), stage + " shadow draw count");
                            require((instances.position() - instanceStart) / 88 == (overridden ? 0 : 1), stage + " shadow instance count");
                        });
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

    private static GpuTexture target(LucioraGpuDevice device, GpuFormat format) {
        return device.createTexture("Shadow probe " + format, GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_COPY_DST,
                                    format, 4, 4, 1, 1);
    }

    private static void verifyChain(PostChain chain, ShaderOrigins.Kind expected) {
        try {
            var passes = (List<?>)field(chain, "passes");
            require(!passes.isEmpty(), "loaded outline chain");
            for (var pass : passes) {
                var pipeline = (RenderPipeline)field(pass, "pipeline");
                var frontend = (FrontendRenderPipeline)RenderSystem.getCompiledPipeline(pipeline, TestPipelines.subpass(pipeline));
                var compiled = (LucioraPipeline)frontend.backendRenderPipeline();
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
        var device = (LucioraGpuDevice)RenderSystem.getDevice();
        long base = 800000 + 10L * round;
        var lazy = TestPipelines.copy(RenderPipelines.entityShadow(null))
                       .withLocation(Identifier.fromNamespaceAndPath("luciora_origin_test", "shadow_" + round))
                       .withColorTargetState(new ColorTargetState(BlendFunction.TRANSLUCENT))
                       .build();
        var required = RenderSystem.getCompiledPipeline(RenderPipelines.entityShadow(null), TestPipelines.subpass(RenderPipelines.entityShadow(null)));
        ShadowReloadProbe.record(device, required, base, base + 1);
        var custom = (FrontendRenderPipeline)RenderSystem.getCompiledPipeline(lazy, TestPipelines.subpass(lazy));
        require(((LucioraPipeline)custom.backendRenderPipeline()).origin == ShaderOrigins.Kind.CUSTOM, "lazy shadow uses Mod GLSL");
        ShadowReloadProbe.record(device, custom, base + 2, base + 3);
        device.createCommandEncoder().submit();
        device.nativeRenderer().flush();
        ShadowReloadProbe.check(device, base, rgb);
        ShadowReloadProbe.check(device, base + 1, rgb);
        // The cloned pipeline uses its own GLSL. Only the named output pass follows the mounted native pack.
        ShadowReloadProbe.check(device, base + 2, 0xff0000);
        ShadowReloadProbe.check(device, base + 3, rgb);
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
        try (var zip = new ZipOutputStream(Files.newOutputStream(dir.resolve("luciora-origin-" + swizzle + ".zip")))) {
            zip.putNextEntry(new ZipEntry("pack.mcmeta"));
            zip.write("{\"pack\":{\"description\":\"Luciora origin test\",\"min_format\":[97,1],\"max_format\":[97,1]}}".getBytes(StandardCharsets.UTF_8));
            zip.closeEntry();
            zip.putNextEntry(new ZipEntry("assets/luciora/luciora/shaders/default.lcsp"));
            try (var pack = Objects.requireNonNull(ShaderOriginsGameProbe.class.getResourceAsStream("/fixtures/" + swizzle + ".lcsp"))) {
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
