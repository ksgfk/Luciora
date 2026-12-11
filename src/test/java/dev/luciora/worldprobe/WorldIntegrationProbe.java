package dev.luciora.worldprobe;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.pipeline.TextureTarget;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import dev.luciora.bridge.NativeModuleProbe;
import dev.luciora.bridge.NativePlatform;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.pipeline.WorldRenderQueue;
import dev.luciora.client.pipeline.WorldViewState;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayDeque;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.atomic.AtomicIntegerArray;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.minecraft.client.CloudStatus;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.LoadingOverlay;
import net.minecraft.client.model.geom.ModelLayers;
import net.minecraft.client.model.monster.slime.SlimeModel;
import net.minecraft.client.renderer.LevelTargetBundle;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.client.renderer.pipeline.variant.EntityRenderPipelineVariant;
import net.minecraft.client.renderer.rendertype.RenderSetup;
import net.minecraft.client.renderer.rendertype.RenderType;
import net.minecraft.client.renderer.texture.OverlayTexture;
import net.minecraft.client.renderer.texture.UvMapping;
import net.minecraft.resources.Identifier;
import net.minecraft.world.entity.EntitySpawnReason;
import net.minecraft.world.entity.EntityTypes;
import net.minecraft.world.phys.shapes.Shapes;
import org.joml.Vector4f;

public final class WorldIntegrationProbe implements ClientModInitializer {
    private enum Scenario { WAIT,
                            CLASSIC,
                            LOCAL_OIT,
                            REPLACED_MAIN,
                            SWITCH_URP,
                            URP,
                            SWITCH_VANILLA,
                            RELOAD,
                            OVERRIDES,
                            DONE }
    private enum ClassicDraw { ENTITY_INSTANCE,
                               IMMEDIATE,
                               SHADOW_INSTANCE }

    private static final OitStage[] OIT_STAGES = OitStage.values();
    private static final AtomicIntegerArray compilerCalls = new AtomicIntegerArray(3);
    private static final List<ClassicDraw> CLASSIC_ORDER = List.of(ClassicDraw.ENTITY_INSTANCE, ClassicDraw.IMMEDIATE,
                                                                   ClassicDraw.SHADOW_INSTANCE, ClassicDraw.ENTITY_INSTANCE);
    private static final ArrayDeque<ClassicDraw> classicDraws = new ArrayDeque<>(CLASSIC_ORDER.size());
    private static final UvMapping IDENTITY_UV = new UvMapping() {
        @Override
        public float getU(float offset) {
            return offset;
        }
        @Override
        public float getV(float offset) {
            return offset;
        }
    };
    private static Scenario scenario = Scenario.WAIT;
    private static int urpStep;
    private static final String[] URP_CONFIGS = {
        "{}",
        "{\"translucencyMode\":\"tiled_oit\"}",
        "{\"renderScale\":0.67,\"translucencyMode\":\"sorted_forward\",\"tonemapOperator\":\"aces\"}",
        "{\"renderScale\":0.67,\"translucencyMode\":\"tiled_oit\",\"tonemapOperator\":\"neutral\"}"
    };
    private static int worldNodes, oitCalls, externalBefore, externalWrites, externalReads;
    private static int logicalTerrainStages;
    private static int cloudStages;
    private static boolean waterMask, waterInView, classicOrder;
    private static SlimeModel classicModel;
    private static RenderType classicMaterial;
    private static RenderTarget replacement;
    private static CustomOverlayProbe overlay;
    private static CompletableFuture<Void> reload;

    @Override
    public void onInitializeClient() {
        ClientTickEvents.END_CLIENT_TICK.register(client -> {
            try {
                tick(client);
            } catch (Throwable failure) {
                failure.printStackTrace(System.err);
                client.stop();
            }
        });
    }

    private static void tick(Minecraft client) throws Throwable {
        if (!client.isGameLoadFinished() || client.level == null || client.player == null ||
            !client.player.connection.hasClientLoaded() || client.gui.overlay() != null || scenario == Scenario.DONE)
            return;
        var device = (LucioraGpuDevice)RenderSystem.getDevice();
        switch (scenario) {
            case WAIT -> {
                assertColdCompilerState();
                client.options.cloudStatus().set(CloudStatus.FANCY);
                client.options.improvedTransparency().set(false);
                classicModel = new SlimeModel(client.getEntityModels().bakeLayer(ModelLayers.SLIME_OUTER));
                classicMaterial = RenderType.create("probe_translucent_model", RenderSetup.nonOitBuilder(RenderPipelines.entity(new RenderPipelines.EntityParameters(EntityRenderPipelineVariant.TRANSLUCENT_EMISSIVE, null)))
                                                                                   .withTexture("Sampler0", Identifier.withDefaultNamespace("textures/entity/slime/slime.png"))
                                                                                   .useOverlay()
                                                                                   .createRenderSetup());
                resetCounts();
                scenario = Scenario.CLASSIC;
                client.gui.setScreen(null);
            }
            case CLASSIC -> {
                if (worldNodes >= 900) {
                    require(cloudStages != 0, "classic world captured clouds");
                    require(classicOrder, "classic world preserved instance, immediate, shadow, instance order: " + classicDraws);
                }
                if (worldNodes < 4 || cloudStages == 0 || !classicOrder)
                    return;
                require(oitCalls == 0, "classic world drew without executing OIT");
                classicModel = null;
                classicMaterial = null;
                placeWaterMaskBoat(client);
                client.options.improvedTransparency().set(true);
                resetCounts();
                scenario = Scenario.LOCAL_OIT;
            }
            case LOCAL_OIT -> {
                if (worldNodes >= 900) {
                    require(waterMask, "OIT captured the boat water mask");
                    require(waterInView, "OIT supplied the water mask flag");
                    require(cloudStages == (1 << OIT_STAGES.length) - 1, "OIT captured all cloud stages");
                }
                if (worldNodes < 4 || !waterMask || !waterInView || cloudStages != (1 << OIT_STAGES.length) - 1)
                    return;
                require(oitCalls >= 4, "Vanilla executed OIT");
                assertColdCompilerState();
                overlay = new CustomOverlayProbe(device);
                scenario = Scenario.REPLACED_MAIN;
                resetCounts();
            }
            case REPLACED_MAIN -> {
                if (worldNodes < 4)
                    return;
                require(externalBefore == worldNodes && externalWrites == worldNodes && externalReads == worldNodes, "external passes ran once per main node");
                scenario = Scenario.SWITCH_URP;
                reload = device.saveRenderPipeline("luciora:urp");
                require(client.gui.overlay() instanceof LoadingOverlay, "pipeline switch opens the vanilla loading overlay");
            }
            case SWITCH_URP -> {
                if (!reload.isDone())
                    return;
                reload.join();
                require(device.supportsHdrPipeline(), "URP published during resource reload");
                require(device.preferredRenderPipeline().equals("luciora:urp"), "video settings retain URP");
                client.options.improvedTransparency().set(false);
                scenario = Scenario.URP;
                resetCounts();
            }
            case URP -> {
                if (worldNodes < 4)
                    return;
                require((urpStep & 1) == 0 ? oitCalls == 0 : oitCalls == worldNodes, "URP collected the configured transparency path");
                require(externalReads == worldNodes, "URP main read back after each world node");
                if (++urpStep < URP_CONFIGS.length) {
                    client.options.improvedTransparency().set(urpStep == 2);
                    device.nativeRenderer().configureWorldRenderer("luciora:urp", URP_CONFIGS[urpStep]);
                    resetCounts();
                    return;
                }
                overlay.close();
                replacement.destroyBuffers();
                scenario = Scenario.SWITCH_VANILLA;
                reload = device.saveRenderPipeline("luciora:vanilla");
                require(client.gui.overlay() instanceof LoadingOverlay, "return to vanilla opens the loading overlay");
            }
            case SWITCH_VANILLA -> {
                if (!reload.isDone())
                    return;
                reload.join();
                require(!device.supportsHdrPipeline(), "vanilla restored during resource reload");
                require(device.preferredRenderPipeline().equals("luciora:vanilla"), "video settings retain vanilla");
                client.options.improvedTransparency().set(true);
                scenario = Scenario.RELOAD;
                reload = WorldResourceOverrides.enable(client);
            }
            case RELOAD -> {
                if (!reload.isDone())
                    return;
                reload.join();
                scenario = Scenario.OVERRIDES;
                resetCounts();
            }
            case OVERRIDES -> {
                if (worldNodes < 4)
                    return;
                require(logicalTerrainStages >= worldNodes, "terrain override used logical draw IDs in each world node");
                require(externalReads == worldNodes, "read back the world after a terrain override");
                Files.writeString(client.gameDirectory.toPath().resolve("world-integration.ok"),
                                  "real LevelRenderer world nodes, classic instance/immediate/shadow/instance order and clouds, OIT boat water mask and all three cloud stages, replacement main and external reader, URP classic and tiled OIT at 1.0 and 0.67, GLSL filtering, live pipeline reload in both directions, GLSL terrain override");
                scenario = Scenario.DONE;
                client.stop();
            }
            default -> {
            }
        }
    }

    private static void placeWaterMaskBoat(Minecraft client) {
        var boat = EntityTypes.OAK_BOAT.create(client.level, EntitySpawnReason.COMMAND);
        require(boat != null, "created the local water mask fixture");
        var position = client.player.getEyePosition().add(client.player.getLookAngle().scale(4)).add(0, -0.7, 0);
        boat.setId(-712);
        boat.setPos(position.x, position.y, position.z);
        boat.setOldPosAndRot();
        boat.setNoGravity(true);
        client.level.addEntity(boat);
    }

    private static void resetCounts() {
        worldNodes = oitCalls = externalBefore = externalWrites = externalReads = 0;
        cloudStages = 0;
        waterMask = false;
        waterInView = false;
    }

    private static void assertColdCompilerState() throws Throwable {
        for (int compiler = 0; compiler < compilerCalls.length(); ++compiler)
            require(compilerCalls.get(compiler) == 0, new String[] {"shaderc", "SPIRV-Cross", "DXC"}[compiler] + " compiled a default shader");
        require(!NativeModuleProbe.isNativeModuleLoaded(Path.of(NativePlatform.current().compilerLibrary())), "DXC cold start");
    }

    public static void shadercCall() {
        compilerCalls.incrementAndGet(0);
    }

    public static void spirvCrossCall() {
        compilerCalls.incrementAndGet(1);
    }

    public static void dxcCall() {
        compilerCalls.incrementAndGet(2);
    }

    public static void beforeClear(FrameGraphBuilder graph, LevelTargetBundle targets) {
        if (scenario != Scenario.REPLACED_MAIN)
            return;
        var pass = graph.addPass("probe: before world clear");
        var target = targets.main = pass.readsAndWrites(targets.main);
        pass.executes(() -> {
            var main = target.get();
            var encoder = RenderSystem.getDevice().createCommandEncoder();
            encoder.clearColorAndDepthTextures(main.getColorTexture(), new Vector4f(0, 1, 0, 1), main.getDepthTexture(), 1.0);
            ++externalBefore;
        });
    }

    public static void beforeMain(FrameGraphBuilder graph, LevelTargetBundle targets) {
        if (scenario != Scenario.REPLACED_MAIN && scenario != Scenario.URP)
            return;
        var original = targets.main;
        var base = Minecraft.getInstance().gameRenderer.mainRenderTarget();
        if (replacement == null)
            replacement = new TextureTarget("world probe replacement", base.width, base.height,
                                            base.getColorTexture().getFormat(), base.getDepthTexture().getFormat());
        var before = graph.addPass("probe: replace main");
        before.reads(original);
        targets.main = before.readsAndWrites(graph.importExternal("probe replacement", replacement));
        var current = targets.main;
        before.executes(() -> {
            var source = original.get();
            var destination = current.get();
            var encoder = RenderSystem.getDevice().createCommandEncoder();
            if (scenario == Scenario.REPLACED_MAIN) {
                require(externalBefore == externalWrites + 1, "pre-world pass executed before the mid-world target copy");
                encoder.copyTextureToTexture(source.getColorTexture(), destination.getColorTexture(), 0, 0, 0, 0, 0, source.width, source.height);
                encoder.copyTextureToTexture(source.getDepthTexture(), destination.getDepthTexture(), 0, 0, 0, 0, 0, source.width, source.height);
            } else {
                encoder.clearColorAndDepthTextures(destination.getColorTexture(), new Vector4f(1, 0, 1, 1), destination.getDepthTexture(), 0.9);
            }
            encoder.submit();
            ++externalWrites;
        });
    }

    public static void afterMain(FrameGraphBuilder graph, LevelTargetBundle targets) {
        if (scenario == Scenario.URP || scenario == Scenario.OVERRIDES) {
            var main = targets.main;
            var after = graph.addPass("probe: read world output");
            after.reads(main);
            after.disableCulling();
            after.executes(() -> {
                if (scenario == Scenario.URP) {
                    require(main.get() == replacement, "external reader observes the URP main version");
                    overlay.verifySkipped(main.get());
                } else {
                    var device = (LucioraGpuDevice)RenderSystem.getDevice();
                    CustomOverlayProbe.verifyScene(device, main.get());
                }
                ++externalReads;
            });
            return;
        }
        if (scenario != Scenario.REPLACED_MAIN)
            return;
        var main = targets.main;
        var after = graph.addPass("probe: read replacement main");
        after.reads(main);
        after.disableCulling();
        after.executes(() -> {
            require(main.get() == replacement, "external reader observes the replacement main version");
            overlay.verify(main.get());
            ++externalReads;
        });
    }

    public static void executedOit() {
        ++oitCalls;
    }

    public static void drawCustomGeometry() {
        if (scenario == Scenario.URP || scenario == Scenario.REPLACED_MAIN)
            overlay.draw();
    }

    public static void terrainOverride(boolean logicalIds) {
        if (scenario == Scenario.OVERRIDES && logicalIds)
            ++logicalTerrainStages;
    }

    public static void submitClassicGeometry(SubmitNodeCollector collector) {
        if (scenario != Scenario.CLASSIC)
            return;
        var pose = new PoseStack();
        var position = Minecraft.getInstance().player.getLookAngle().scale(4);
        pose.translate(position.x, position.y, position.z);
        var state = new EntityRenderState();
        int light = 15728880;
        int overlay = OverlayTexture.NO_OVERLAY;
        collector.order(1000).submitModel(classicModel, state, pose, classicMaterial, light, overlay, 0);
        collector.order(1001).submitModel(classicModel, state, pose, classicMaterial, light, overlay, -1, IDENTITY_UV, 0);
        collector.order(1002).submitShadow(pose, 1.0f, List.of(new EntityRenderState.ShadowPiece(0, 0, 0, Shapes.block(), 0.5f)));
        collector.order(1003).submitModel(classicModel, state, pose, classicMaterial, light, overlay, 0);
    }

    public static void capturedInstance(int queue, String mode) {
        switch (mode) {
            case "entity" -> recordClassicDraw(queue, ClassicDraw.ENTITY_INSTANCE);
            case "shadow" -> recordClassicDraw(queue, ClassicDraw.SHADOW_INSTANCE);
            default -> {
            }
        }
    }

    private static void recordClassicDraw(int queue, ClassicDraw draw) {
        if (scenario != Scenario.CLASSIC || queue != WorldRenderQueue.TRANSLUCENT_BEFORE_TERRAIN.queue())
            return;
        if (classicDraws.size() == CLASSIC_ORDER.size())
            classicDraws.removeFirst();
        classicDraws.addLast(draw);
        classicOrder |= CLASSIC_ORDER.equals(List.copyOf(classicDraws));
    }

    public static void capturedDraw(int queue, int kind) {
        if (scenario != Scenario.CLASSIC && scenario != Scenario.LOCAL_OIT)
            return;
        if (scenario == Scenario.CLASSIC) {
            if (queue == WorldRenderQueue.CLOUDS.queue())
                cloudStages = 1;
            if (kind == 0)
                recordClassicDraw(queue, ClassicDraw.IMMEDIATE);
            return;
        }
        if (queue == WorldRenderQueue.WATER_MASK.queue()) {
            waterMask = true;
        }
        for (var stage : OIT_STAGES) {
            if (queue == WorldRenderQueue.CLOUDS.queue(stage))
                cloudStages |= 1 << stage.ordinal();
        }
    }

    public static void world(RenderPassDescriptor main, WorldViewState view, int flags) {
        if ((flags & WorldFrameGraph.MAIN) == 0 || scenario == Scenario.WAIT || scenario == Scenario.SWITCH_URP || scenario == Scenario.SWITCH_VANILLA || scenario == Scenario.RELOAD || scenario == Scenario.DONE)
            return;
        require(view != null, "world supplies the current PerView snapshot");
        var snapshot = MemorySegment.ofArray(new byte[WorldViewState.BYTES]);
        view.writeTo(snapshot);
        int viewFlags = snapshot.get(ValueLayout.JAVA_INT_UNALIGNED, 204);
        ++worldNodes;
        if (scenario == Scenario.CLASSIC) {
            require((viewFlags & 2) == 0, "classic transparency selected in the world snapshot");
            classicDraws.clear();
            return;
        }
        if (scenario == Scenario.URP) {
            require(((viewFlags & 2) != 0) == ((urpStep & 1) != 0), "URP selected transparency before extraction");
            require(main.attachments().get(main.layout().subpass(0).colorAttachments().getByte(0)).textureView().texture() == replacement.getColorTexture(), "URP uses the external main target");
            return;
        }
        require((viewFlags & 2) != 0, "OIT enabled in the world snapshot");
        if (scenario == Scenario.LOCAL_OIT)
            waterInView |= (viewFlags & 4) != 0;
        if (scenario == Scenario.REPLACED_MAIN)
            require(main.attachments().get(main.layout().subpass(0).colorAttachments().getByte(0)).textureView().texture() == replacement.getColorTexture(), "main snapshot uses the external target");
    }

    static void require(boolean condition, String message) {
        if (!condition)
            throw new AssertionError(message);
    }
}
