package dev.luciora.harness;

import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;

import com.mojang.blaze3d.pipeline.PipelineCache;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.blaze3d.vertex.VertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.GpuFence;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.diagnostics.SceneTelemetry;
import net.fabricmc.fabric.api.resource.v1.ResourceLoader;
import net.fabricmc.fabric.api.resource.v1.pack.PackActivationType;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.client.gui.GuiPipeline;
import net.minecraft.resources.Identifier;
import org.joml.Vector4f;
import org.slf4j.LoggerFactory;

/** Deliberate foreign pipeline identities exist only in the integration fixture. */
public final class ConflictProbe {
    private static final String CASE = System.getProperty("luciora.harness.conflict", "");
    private static final IdentityHashMap<RenderPipeline, RenderPipeline> COPIES = new IdentityHashMap<>();
    private static boolean switched;
    private static boolean verified;
    private static boolean reloading;
    private static boolean changed;
    private static boolean sawVeto;

    private ConflictProbe() {
    }

    public static boolean override() {
        return CASE.equals("source") || CASE.equals("sodium-source");
    }

    static void install() {
        if ((override() || CASE.equals("reload")) && !ResourceLoader.registerBuiltinPack(
                Identifier.parse("luciora-harness:foreign"), FabricLoader.getInstance().getModContainer("luciora-harness").orElseThrow(),
                override() ? PackActivationType.ALWAYS_ENABLED : PackActivationType.NORMAL)) {
            throw new IllegalStateException("Missing terrain conflict pack");
        }
    }

    private static final class Foreign extends RenderPipeline {
        Foreign(RenderPipeline source) {
            super(Identifier.parse("luciora-harness:foreign/" + CASE + "/" + source.getLocation().getPath()),
                    source.getShaders(), source.getShaderDefines(), groups(source),
                    CASE.equals("blend") ? new ColorTargetState[]{new ColorTargetState(BlendFunction.INVERT)}
                            : source.getColorTargetStates().toArray(ColorTargetState[]::new),
                    source.getDepthStencilState(), source.getPolygonMode(), source.isCull(), formats(source),
                    source.getPrimitiveTopology(), source.pushConstantSize());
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
        if (source instanceof Foreign || !source.getShaders().get(ShaderType.VERTEX).getPath().equals("core/terrain")
                || source.getColorTargetStates().size() != 1 || source.getColorTargetStates().getFirst().blendFunction().isPresent()) {
            return key;
        }
        var copy = COPIES.computeIfAbsent(source, Foreign::new);
        var foreign = new PipelineCache.Key(copy, key.subpass());
        if (switched) {
            changed = true;
            return foreign;
        }
        cache.get(foreign);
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
        try (var texture = device.createTexture("Probe.RTT", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST,
                     GpuFormat.R8_UNORM, 8, 8, 1, 1);
             var buffer = device.createBuffer(() -> "Probe.Readback", GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 64)) {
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
                case "level-hook" -> status.contains("LevelRenderer.extractSectionDrawGroups")
                        && status.contains("lucioraHarness$conflict") && status.contains(" L1 ");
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
}
