package dev.raynium.worldprobe;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.pipeline.TextureTarget;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.raynium.bridge.NativeTexture;
import dev.raynium.client.pipeline.WorldAttachment;
import dev.raynium.client.pipeline.WorldFrameGraph;
import dev.raynium.client.pipeline.WorldRenderQueue;
import dev.raynium.client.pipeline.WorldViewState;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayDeque;
import java.util.EnumSet;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.atomic.AtomicIntegerArray;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.minecraft.client.CloudStatus;
import net.minecraft.client.Minecraft;
import net.minecraft.client.model.geom.ModelLayers;
import net.minecraft.client.model.monster.slime.SlimeModel;
import net.minecraft.client.renderer.LevelTargetBundle;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.entity.state.EntityRenderState;
import net.minecraft.client.renderer.oit.OitStage;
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
                            SHARED_OIT,
                            URP,
                            RELOAD,
                            OVERRIDES,
                            DONE }
    private enum ClassicDraw { ENTITY_INSTANCE,
                               IMMEDIATE,
                               SHADOW_INSTANCE }

    private static final EnumSet<WorldAttachment> OIT = EnumSet.range(WorldAttachment.DEPTH_BOUNDS, WorldAttachment.WATER_DEPTH);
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
    private static int worldNodes, oitCalls, externalBefore, externalWrites, externalReads;
    private static int logicalTerrainStages;
    private static int cloudStages;
    private static boolean waterMask, localTargets, classicOrder;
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
        var device = (RayniumGpuDevice)RenderSystem.getDevice();
        switch (scenario) {
            case WAIT -> {
                assertColdCompilerState();
                client.options.cloudStatus().set(CloudStatus.FANCY);
                client.options.improvedTransparency().set(false);
                classicModel = new SlimeModel(client.getEntityModels().bakeLayer(ModelLayers.SLIME_OUTER));
                classicMaterial = RenderType.create("probe_translucent_model", RenderSetup.builder(RenderPipelines.ENTITY_TRANSLUCENT_EMISSIVE)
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
                    require(localTargets, "OIT exposed all seven local attachments");
                    require(cloudStages == (1 << OIT_STAGES.length) - 1, "OIT captured all cloud stages");
                }
                if (worldNodes < 4 || !waterMask || !localTargets || cloudStages != (1 << OIT_STAGES.length) - 1)
                    return;
                require(oitCalls >= 4, "Vanilla executed OIT");
                assertColdCompilerState();
                scenario = Scenario.SHARED_OIT;
                resetCounts();
            }
            case SHARED_OIT -> {
                if (worldNodes < 4)
                    return;
                require(externalBefore == worldNodes && externalWrites == worldNodes && externalReads == worldNodes, "external passes ran once per main node");
                device.setActiveWorldRenderer("raynium:test_urp");
                overlay = new CustomOverlayProbe(device);
                scenario = Scenario.URP;
                resetCounts();
            }
            case URP -> {
                if (worldNodes < 4)
                    return;
                require(oitCalls == 0, "URP collected only classic transparency");
                require(externalReads == worldNodes, "CUSTOM overlay read back after each URP world node");
                overlay.close();
                replacement.destroyBuffers();
                device.setActiveWorldRenderer("raynium:vanilla");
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
                require(externalReads == worldNodes, "read back the resource pack OIT composite marker");
                Files.writeString(client.gameDirectory.toPath().resolve("world-integration.ok"),
                                  "real LevelRenderer world nodes, classic instance/immediate/shadow/instance order and clouds, OIT boat water mask and all three cloud stages, 7 local OIT targets, external OIT consumer, replacement main, test_urp depth-tested CUSTOM overlay, GLSL terrain and OIT composite overrides");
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
        localTargets = false;
    }

    private static void assertColdCompilerState() throws Throwable {
        for (int compiler = 0; compiler < compilerCalls.length(); ++compiler)
            require(compilerCalls.get(compiler) == 0, new String[] {"shaderc", "SPIRV-Cross", "DXC"}[compiler] + " compiled a default shader");
        try (var arena = Arena.ofConfined()) {
            var function = SymbolLookup.libraryLookup("kernel32.dll", arena).find("GetModuleHandleW").orElseThrow();
            var module = Linker.nativeLinker().downcallHandle(function, FunctionDescriptor.of(ValueLayout.ADDRESS, ValueLayout.ADDRESS));
            var name = arena.allocateFrom("dxcompiler.dll", StandardCharsets.UTF_16LE);
            require(MemorySegment.NULL.equals((MemorySegment)module.invokeExact(name)), "dxcompiler.dll unloaded");
        }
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
        if (scenario != Scenario.SHARED_OIT)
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
        if (scenario != Scenario.SHARED_OIT && scenario != Scenario.URP)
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
            if (scenario == Scenario.URP) {
                encoder.clearColorAndDepthTextures(destination.getColorTexture(), new Vector4f(1, 0, 1, 1), destination.getDepthTexture(), 0.9);
            } else {
                require(externalBefore == externalWrites + 1, "pre-world pass executed before the mid-world target copy");
                encoder.copyTextureToTexture(source.getColorTexture(), destination.getColorTexture(), 0, 0, 0, 0, 0, source.width, source.height);
                encoder.copyTextureToTexture(source.getDepthTexture(), destination.getDepthTexture(), 0, 0, 0, 0, 0, source.width, source.height);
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
                    overlay.verify(main.get());
                } else {
                    var device = (RayniumGpuDevice)RenderSystem.getDevice();
                    CustomOverlayProbe.verifyPixels(device, main.get(), 0xffff00ff, 0xffff00ff, "resource pack OIT composite painted the main target");
                }
                ++externalReads;
            });
            return;
        }
        if (scenario != Scenario.SHARED_OIT)
            return;
        var main = targets.main;
        var coefficient = targets.transmittance.getFirst();
        var after = graph.addPass("probe: read shared OIT");
        after.reads(main);
        after.reads(coefficient);
        after.disableCulling();
        after.executes(() -> {
            require(main.get() == replacement, "external reader observes the replacement main version");
            require(!isLocal(coefficient.get().getColorTexture()), "external reader owns a physical OIT target");
            ++externalReads;
        });
    }

    public static void executedOit() {
        ++oitCalls;
    }

    public static void drawCustomGeometry() {
        if (scenario == Scenario.URP)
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

    public static void world(RenderPassDescriptor main, Map<WorldAttachment, GpuTexture> attachments, WorldViewState view, int flags) {
        if ((flags & WorldFrameGraph.MAIN) == 0 || scenario == Scenario.WAIT || scenario == Scenario.RELOAD || scenario == Scenario.DONE)
            return;
        require(view != null, "world supplies the current PerView snapshot");
        ++worldNodes;
        if (scenario == Scenario.CLASSIC || scenario == Scenario.URP) {
            require(attachments.keySet().stream().noneMatch(OIT::contains), "classic world did not prepare OIT attachments");
            if (scenario == Scenario.CLASSIC) {
                classicOrder |= CLASSIC_ORDER.equals(List.copyOf(classicDraws));
                classicDraws.clear();
            }
            if (scenario == Scenario.URP)
                require(main.colorAttachments().getFirst().textureView().texture() == replacement.getColorTexture(), "URP uses the external main target");
            return;
        }
        for (var role : EnumSet.range(WorldAttachment.DEPTH_BOUNDS, WorldAttachment.ACCUMULATION))
            require(attachments.containsKey(role), "missing OIT target " + role);
        attachments.forEach((role, texture) -> {
            if (OIT.contains(role))
                require(isLocal(texture) == (scenario != Scenario.SHARED_OIT || role != WorldAttachment.TRANSMITTANCE_0),
                        "physical allocation for " + role);
        });
        if (scenario == Scenario.LOCAL_OIT)
            localTargets |= attachments.keySet().containsAll(OIT);
        if (scenario == Scenario.SHARED_OIT)
            require(main.colorAttachments().getFirst().textureView().texture() == replacement.getColorTexture(), "main snapshot uses the external target");
    }

    private static boolean isLocal(GpuTexture texture) {
        return texture instanceof NativeTexture nativeTexture && (nativeTexture.flags() & NativeTexture.FRAME_LOCAL) != 0;
    }

    static void require(boolean condition, String message) {
        if (!condition)
            throw new AssertionError(message);
    }
}
