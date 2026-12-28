package dev.luciora.harness;

import com.mojang.blaze3d.pipeline.PipelineCache;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vertex.VertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.GpuFence;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.frontend.FrontendRenderPass;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import dev.luciora.diagnostics.SceneTelemetry;

import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;

import net.fabricmc.fabric.api.resource.v1.ResourceLoader;
import net.fabricmc.fabric.api.resource.v1.pack.PackActivationType;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.GuiPipeline;
import net.minecraft.core.BlockPos;
import net.minecraft.resources.Identifier;
import net.minecraft.world.level.block.Blocks;
import org.joml.Vector4f;
import org.slf4j.LoggerFactory;

/**
 * Deliberate foreign pipeline identities exist only in the integration fixture.
 */
public final class ConflictProbe {
    private static final String CASE = System.getProperty("luciora.harness.conflict", "");
    private static final IdentityHashMap<RenderPipeline, RenderPipeline> COPIES = new IdentityHashMap<>();
    private static boolean switched;
    private static boolean verified;
    private static boolean reloading;
    private static boolean changed;
    private static boolean sawVeto;
    private static boolean midWorldArmed;
    private static boolean midWorldInProgress;
    private static int midWorldWarmup;
    private static int midWorldSubmits;
    private static int[] midWorldBaselineRgb;
    private static boolean scissorApplied;
    private static boolean scissorArmed;
    private static boolean scissorFirstFrameActive;
    private static boolean scissorFirstFrameChecked;
    private static int scissorFirstFrameDraws;
    private static int scissorWarmup;
    private static int scissorSampleXLeft;
    private static int scissorSampleXRight;
    private static int scissorSampleY;
    private static int[] scissorBaselineLeft;
    private static int[] scissorBaselineRight;
    private static int[] scissorAfterLeft;
    private static int[] scissorAfterRight;
    private static int scissorFirstFrameLeftDiff;
    private static int scissorFirstFrameRightDiff;
    private static long scissorVetoTerrainCalls = -1;
    private static int scissorPostVetoTicks;

    private ConflictProbe() {
    }

    public static boolean override() {
        return CASE.equals("source") || CASE.equals("sodium-source");
    }

    public static boolean vetoesBeforeWorld() {
        return override() || CASE.equals("layout") || CASE.equals("blend") || CASE.equals("hook") || CASE.equals("level-hook")
            || CASE.equals("draw-indirect-hook") || CASE.equals("draw-separate-hook");
    }

    public static void beforeTerrainIndirect(FrontendRenderPass pass, FrontendRenderPipeline pipeline) {
        if (!CASE.equals("scissor") || !scissorArmed || verified || !DrawAudit.isTerrain(pipeline)) {
            return;
        }
        var target = Minecraft.getInstance().gameRenderer.mainRenderTarget();
        int width = Math.max(1, target.width / 2);
        int height = Math.max(1, target.height);
        pass.enableScissor(0, 0, width, height);
        scissorApplied = true;
        if (!scissorFirstFrameChecked) {
            scissorFirstFrameActive = true;
            scissorFirstFrameDraws++;
        }
    }

    static void afterRenderLevel() {
        if (!CASE.equals("scissor") || !scissorFirstFrameActive || scissorFirstFrameChecked) {
            return;
        }
        scissorFirstFrameActive = false;
        scissorFirstFrameChecked = true;
        var client = Minecraft.getInstance();
        int[] leftAfter = readPixel(client, scissorSampleXLeft, scissorSampleY);
        int[] rightAfter = readPixel(client, scissorSampleXRight, scissorSampleY);
        scissorAfterLeft = leftAfter;
        scissorAfterRight = rightAfter;
        scissorFirstFrameLeftDiff = maxChannelDiff(scissorBaselineLeft, leftAfter);
        scissorFirstFrameRightDiff = maxChannelDiff(scissorBaselineRight, rightAfter);
        String status = SceneTelemetry.status();
        if (scissorFirstFrameDraws < 3) {
            throw new IllegalStateException("Conflict scissor first frame missed terrain layers (draws="
                + scissorFirstFrameDraws + ", status=" + status + ")");
        }
        if (scissorFirstFrameLeftDiff > 16) {
            throw new IllegalStateException("Conflict scissor first frame broke left scissored terrain (diff="
                + scissorFirstFrameLeftDiff + " baseline=" + rgbText(scissorBaselineLeft)
                + " after=" + rgbText(leftAfter) + " status=" + status + ")");
        }
        if (scissorFirstFrameRightDiff <= 20) {
            throw new IllegalStateException("Conflict scissor first frame leaked terrain into clipped right half (diff="
                + scissorFirstFrameRightDiff + " baseline=" + rgbText(scissorBaselineRight)
                + " after=" + rgbText(rightAfter) + " status=" + status + ")");
        }
        if (!status.contains("partial scissor")) {
            throw new IllegalStateException("Conflict scissor first frame did not latch veto: " + status);
        }
    }

    public static void beforeCreateRenderPass(RenderPassDescriptor descriptor) {
        if (!CASE.equals("mid-world-submit") || !midWorldArmed || midWorldInProgress) {
            return;
        }
        var label = descriptor.label() == null ? null : descriptor.label().get();
        if (!"Main".equals(label) && !"Solid".equals(label)) {
            return;
        }
        midWorldInProgress = true;
        try {
            // Execute a real offscreen copy + submit() inside Phase.WORLD right before Main draws terrain/translucent!
            offscreen();
            midWorldSubmits++;
        } finally {
            midWorldInProgress = false;
        }
    }

    static void install() {
        if ((override() || CASE.equals("reload")) && !ResourceLoader.registerBuiltinPack(Identifier.parse("luciora-harness:foreign"), FabricLoader.getInstance().getModContainer("luciora-harness").orElseThrow(), override() ? PackActivationType.ALWAYS_ENABLED : PackActivationType.NORMAL)) {
            throw new IllegalStateException("Missing terrain conflict pack");
        }
    }

    private static final class Foreign extends RenderPipeline {
        Foreign(RenderPipeline source) {
            super(Identifier.parse("luciora-harness:foreign/" + CASE + "/" + source.getLocation().getPath()), source.getShaders(), source.getShaderDefines(), groups(source), CASE.equals("blend") ? new ColorTargetState[]{new ColorTargetState(BlendFunction.INVERT)} : source.getColorTargetStates().toArray(ColorTargetState[]::new), source.getDepthStencilState(), source.getPolygonMode(), source.isCull(), formats(source), source.getPrimitiveTopology(), source.pushConstantSize());
        }

        private static List<BindGroupLayout> groups(RenderPipeline source) {
            var layouts = new ArrayList<>(source.getBindGroupLayouts());
            if (CASE.equals("layout")) {
                layouts.add(BindGroupLayout.builder().withUniform("ForeignUniform", UniformType.UNIFORM_BUFFER).build());
            }
            return layouts;
        }

        private static VertexFormat[] formats(RenderPipeline source) {
            var formats = source.getVertexFormatBindings().toArray(VertexFormat[]::new);
            if (CASE.equals("layout")) {
                for (int i = 0; i < formats.length; i++) {
                    var original = formats[i];
                    if (original != null && original.getElements().size() > 1) {
                        var builder = VertexFormat.builder(original.getStepRate());
                        for (var element : original.getElements().reversed()) {
                            builder.addAttribute(element.name(), element.format());
                        }
                        formats[i] = builder.build();
                        if (formats[i].getVertexSize() != original.getVertexSize()) {
                            throw new IllegalStateException("Changed stride in layout adversary");
                        }
                    }
                }
            }
            return formats;
        }
    }

    public static PipelineCache.Key replace(PipelineCache cache, PipelineCache.Key key) {
        if (!CASE.equals("layout") && !CASE.equals("hot") && !CASE.equals("blend")) {
            return key;
        }
        var source = key.pipeline();
        if (source instanceof Foreign || !source.getShaders().get(ShaderType.VERTEX).getPath().equals("core/terrain") || source.getColorTargetStates().size() != 1 || source.getColorTargetStates().getFirst().blendFunction().isPresent()) {
            return key;
        }
        var copy = COPIES.computeIfAbsent(source, Foreign::new);
        var foreign = new PipelineCache.Key(copy, key.subpass());
        if (switched) {
            changed = true;
            return foreign;
        }
        if (!CASE.equals("hot")) {
            cache.get(foreign);
        }
        return key;
    }

    public static void overlay(GuiGraphicsExtractor graphics) {
        if (CASE.equals("invert") && switched && !verified) {
            graphics.nextStratum();
            graphics.fill(0, 0, 40, 32, 0xFFE0E0E0);
            graphics.nextStratum();
            graphics.fill(GuiPipeline.INVERT, 4, 4, 18, 20, 0xFFFFFFFF);
        }
    }

    private static void invert(Minecraft client) {
        var device = RenderSystem.getDevice();
        var texture = client.gameRenderer.mainRenderTarget().getColorTexture();
        int scale = client.getWindow().getGuiScale();
        try (var buffer = device.createBuffer(() -> "Probe.Invert", GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 8)) {
            var encoder = device.createCommandEncoder();
            // Screenshot.grab flips the bottom-up main target to GUI row order.
            int row = texture.getHeight(0) - 1 - scale * 10;
            encoder.copyTextureToBuffer(texture, buffer, 0, 0, scale * 10, row, 1, 1);
            encoder.copyTextureToBuffer(texture, buffer, 4, 0, scale * 25, row, 1, 1);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                if (!fence.awaitCompletion(GpuFence.NO_TIMEOUT)) {
                    throw new IllegalStateException("Invert readback timeout");
                }
            }
            try (var view = buffer.map(true, false)) {
                for (int i = 0; i < 3; i++) {
                    int inverted = Byte.toUnsignedInt(view.data().get(i));
                    int bright = Byte.toUnsignedInt(view.data().get(4 + i));
                    if (Math.abs(bright - 224) > 1 || Math.abs(inverted - 31) > 1) {
                        throw new IllegalStateException("Invert readback " + bright + " -> " + inverted);
                    }
                }
            }
        }
    }

    private static void offscreen() {
        var device = RenderSystem.getDevice();
        try (var texture = device.createTexture("Probe.RTT", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST, GpuFormat.R8_UNORM, 8, 8, 1, 1); var buffer = device.createBuffer(() -> "Probe.Readback", GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 64)) {
            var encoder = device.createCommandEncoder();
            encoder.clearColorTexture(texture, new Vector4f(204F / 255F, 0, 0, 1));
            encoder.copyTextureToBuffer(texture, buffer, 0, 0);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                if (!fence.awaitCompletion(GpuFence.NO_TIMEOUT)) {
                    throw new IllegalStateException("RTT readback timeout");
                }
            }
            try (var view = buffer.map(true, false)) {
                for (int i = 0; i < 64; ++i) {
                    if (Byte.toUnsignedInt(view.data().get(i)) != 204) {
                        throw new IllegalStateException("RTT byte changed at " + i + " to " + Byte.toUnsignedInt(view.data().get(i)));
                    }
                }
            }
        }
    }

    static boolean tick(Minecraft client, int phase) {
        if (CASE.isEmpty() || verified) {
            return false;
        }
        if (reloading) {
            return true;
        }
        String status = SceneTelemetry.status();
        if (phase >= 1 && !switched) {
            switched = true;
            if (CASE.equals("reload")) {
                if (!status.contains(" L3 ") || !client.getResourcePackRepository().addPack("luciora-harness:foreign")) {
                    throw new IllegalStateException("Cannot start exclusive reload " + status);
                }
                reloading = true;
                client.reloadResourcePacks().whenComplete((ignored, failure) -> {
                    changed = failure == null;
                    reloading = false;
                });
                return true;
            }
            if (CASE.equals("rtt")) {
                offscreen();
                changed = true;
            }
        }
        sawVeto |= status.contains("canvas=0B LDR luciora-harness:foreign/blend");
        if (CASE.equals("scissor") && scissorFirstFrameChecked && status.contains("partial scissor")) {
            if (scissorVetoTerrainCalls < 0) {
                scissorVetoTerrainCalls = ProbeStats.terrainCalls();
                scissorPostVetoTicks = 0;
            } else {
                scissorPostVetoTicks++;
            }
        }
        if (CASE.equals("mid-world-submit")) {
            if (phase < 5) {
                return false;
            }
            if (midWorldBaselineRgb == null) {
                var stats = SceneTelemetry.latest();
                if (stats == null || stats.translucent() == 0
                    || !client.level.getBlockState(new BlockPos(0, 141, 3)).is(Blocks.STAINED_GLASS.blue())
                    || !client.levelRenderer.hasRenderedAllSections()
                    || ++midWorldWarmup < 10) {
                    return false;
                }
                midWorldBaselineRgb = readCenterPixel(client);
                midWorldArmed = true;
                return false;
            }
            if (midWorldSubmits < 3) {
                return false;
            }
            midWorldArmed = false;
            int[] afterRgb = readCenterPixel(client);
            int diff = Math.max(Math.abs(midWorldBaselineRgb[0] - afterRgb[0]),
                Math.max(Math.abs(midWorldBaselineRgb[1] - afterRgb[1]), Math.abs(midWorldBaselineRgb[2] - afterRgb[2])));
            var stats = SceneTelemetry.latest();
            if (diff > 12 || stats == null || stats.errors() != 0 || stats.accepted() != stats.frame() || !status.contains(" L3 ")) {
                throw new IllegalStateException("Conflict mid-world-submit failed submits=" + midWorldSubmits
                    + " pixelDiff=" + diff + " status=" + status + " stats=" + stats);
            }
            verified = true;
            LoggerFactory.getLogger("SceneProbe").info("Conflict mid-world-submit verified submits={} pixelDiff={} {}", midWorldSubmits, diff, status);
            return false;
        }
        if (CASE.equals("scissor")) {
            if (!scissorArmed) {
                if (phase < 5) {
                    return false;
                }
                var stats = SceneTelemetry.latest();
                if (stats == null || stats.translucent() == 0 || stats.solid() == 0
                    || !client.level.getBlockState(new BlockPos(0, 141, 3)).is(Blocks.STAINED_GLASS.blue())
                    || !client.levelRenderer.hasRenderedAllSections()
                    || ++scissorWarmup < 10) {
                    return false;
                }
                captureScissorBaseline(client);
                scissorArmed = true;
                return false;
            }
            if (!scissorFirstFrameChecked || scissorVetoTerrainCalls < 0 || scissorPostVetoTicks < 10) {
                return false;
            }
            // Allow at most 1 in-flight batch that retired right as veto latched; after settling, calls must stop!
            long callsAfter = ProbeStats.terrainCalls();
            if (scissorPostVetoTicks == 10) {
                scissorVetoTerrainCalls = callsAfter;
                return false;
            }
            if (scissorPostVetoTicks < 25) {
                return false;
            }
            boolean ok = scissorApplied && scissorFirstFrameChecked && status.contains("partial scissor")
                && status.contains(" L1 ") && callsAfter == scissorVetoTerrainCalls;
            if (!ok) {
                throw new IllegalStateException("Conflict scissor failed applied=" + scissorApplied
                    + " firstChecked=" + scissorFirstFrameChecked
                    + " calls=" + scissorVetoTerrainCalls + "->" + callsAfter + " " + status);
            }
            verified = true;
            LoggerFactory.getLogger("SceneProbe").info(
                "Conflict scissor verified firstFrameDraws={} sampleY={} left={}->{} (diff={}) right={}->{} (diff={}) {}",
                scissorFirstFrameDraws, scissorSampleY,
                rgbText(scissorBaselineLeft), rgbText(scissorAfterLeft), scissorFirstFrameLeftDiff,
                rgbText(scissorBaselineRight), rgbText(scissorAfterRight), scissorFirstFrameRightDiff, status);
            return false;
        }
        if (phase >= 4) {
            boolean ok = switch (CASE) {
                case "source" -> status.contains("terrain.fsh") && status.contains(" L1 ");
                case "sodium-source" -> status.contains("ExternalRhiProvider") && status.contains(" L1 ");
                case "layout", "hot" -> changed && status.contains("foreign/" + CASE) && status.contains(" L1 ");
                case "blend" -> changed && sawVeto;
                case "invert" -> {
                    invert(client);
                    yield true;
                }
                case "rtt" -> changed;
                case "reload" -> changed && status.contains("terrain.fsh") && status.contains(" L1 ");
                case "hook" -> status.contains("SectionRenderDispatcher") && status.contains(" L1 ");
                case "draw-indirect-hook" -> status.contains("DrawIndirect") && status.contains(" L1 ");
                case "draw-separate-hook" -> status.contains("DrawSeparate") && status.contains(" L1 ");
                case "level-hook" ->
                    status.contains("LevelRenderer.extractSectionDrawGroups") && status.contains("lucioraHarness$conflict") && status.contains(" L1 ");
                default -> false;
            };
            if (!ok) {
                throw new IllegalStateException("Conflict " + CASE + " failed " + status);
            }
            verified = true;
            LoggerFactory.getLogger("SceneProbe").info("Conflict {} verified {}", CASE, status);
        }
        return false;
    }

    private static void captureScissorBaseline(Minecraft client) {
        var texture = client.gameRenderer.mainRenderTarget().getColorTexture();
        int width = texture.getWidth(0);
        int height = texture.getHeight(0);
        int xLeft = Math.max(1, width / 4);
        int xRight = Math.min(width - 2, (width * 3) / 4);
        // mainRenderTarget uses bottom-up rows (row 0 = bottom ground, row height-1 = top sky); scan across lower
        // rows and reject blue sky pixels so both baseline samples are guaranteed to land on symmetric terrain.
        int[] candidateRows = {
            height / 6,
            height / 5,
            height / 4,
            height / 3,
            height * 2 / 3,
            height * 3 / 4,
            height * 4 / 5
        };
        int bestScore = -1;
        int bestY = candidateRows[0];
        int[] bestLeft = null;
        int[] bestRight = null;
        for (int y : candidateRows) {
            int[] left = readPixel(client, xLeft, y);
            int[] right = readPixel(client, xRight, y);
            if (isLikelySky(left) || isLikelySky(right)) {
                continue;
            }
            // Prefer rows where both sides show clear non-sky terrain with high contrast against noon sky blue.
            int leftNonSky = Math.max(0, 220 - Math.max(0, left[2] - left[0]));
            int rightNonSky = Math.max(0, 220 - Math.max(0, right[2] - right[0]));
            int score = Math.min(leftNonSky, rightNonSky) - maxChannelDiff(left, right) / 4;
            if (score > bestScore) {
                bestScore = score;
                bestY = y;
                bestLeft = left;
                bestRight = right;
            }
        }
        if (bestLeft == null) {
            throw new IllegalStateException("Conflict scissor setup could not locate symmetric non-sky terrain pixels");
        }
        scissorSampleXLeft = xLeft;
        scissorSampleXRight = xRight;
        scissorSampleY = bestY;
        scissorBaselineLeft = bestLeft;
        scissorBaselineRight = bestRight;
    }

    private static boolean isLikelySky(int[] rgb) {
        return rgb[2] > 180 && (rgb[2] - rgb[0]) > 35;
    }

    private static int[] readCenterPixel(Minecraft client) {
        var texture = client.gameRenderer.mainRenderTarget().getColorTexture();
        return readPixel(client, texture.getWidth(0) / 2, texture.getHeight(0) / 2);
    }

    private static int[] readPixel(Minecraft client, int x, int y) {
        var device = RenderSystem.getDevice();
        var texture = client.gameRenderer.mainRenderTarget().getColorTexture();
        try (var buffer = device.createBuffer(() -> "Probe.Pixel", GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 4)) {
            var encoder = device.createCommandEncoder();
            encoder.copyTextureToBuffer(texture, buffer, 0, 0, x, y, 1, 1);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                if (!fence.awaitCompletion(GpuFence.NO_TIMEOUT)) {
                    throw new IllegalStateException("Pixel readback timeout");
                }
            }
            try (var view = buffer.map(true, false)) {
                return new int[] {
                    Byte.toUnsignedInt(view.data().get(0)),
                    Byte.toUnsignedInt(view.data().get(1)),
                    Byte.toUnsignedInt(view.data().get(2))
                };
            }
        }
    }

    private static int maxChannelDiff(int[] a, int[] b) {
        return Math.max(Math.abs(a[0] - b[0]), Math.max(Math.abs(a[1] - b[1]), Math.abs(a[2] - b[2])));
    }

    private static String rgbText(int[] rgb) {
        return "(" + rgb[0] + "," + rgb[1] + "," + rgb[2] + ")";
    }
}
