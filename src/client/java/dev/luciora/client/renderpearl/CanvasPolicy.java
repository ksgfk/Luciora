package dev.luciora.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.BlendFactor;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.BlendOp;
import com.mojang.renderpearl.api.pipeline.CompareOp;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.bridge.Capabilities;
import dev.luciora.client.WorldScene;
import it.unimi.dsi.fastutil.longs.LongArrayList;

import java.lang.foreign.MemorySegment;
import java.util.ArrayList;
import java.util.Arrays;

import net.minecraft.resources.Identifier;

/**
 * Record original commands first. A veto discards only the patch list, including all earlier draws.
 */
public final class CanvasPolicy {
    static final BlendFunction CRUMBLING_BLEND = new BlendFunction(
        BlendFactor.DST_COLOR, BlendFactor.SRC_COLOR, BlendOp.ADD,
        BlendFactor.ONE, BlendFactor.ZERO, BlendOp.ADD);
    private static final Identifier CRUMBLING_PIPELINE = Identifier.withDefaultNamespace("pipeline/crumbling");
    private static final Identifier CRUMBLING_SHADER = Identifier.withDefaultNamespace("core/rendertype_crumbling");

    public enum CanvasVetoReason {
        NONE,
        NO_COLOR_DEPTH_PAIR,
        INCOMPATIBLE_ATTACHMENT,
        UNSUPPORTED_BLEND,
        UNSUPPORTED_WRITE_MASK,
        MAIN_TEXTURE_HAZARD,
        RESOURCE_HAZARD,
        DISCARDED_DRAW_GROUP,
        SHADER_COMPILING,
        SHADER_FAILED,
        MID_WORLD_SUBMIT,
        TILED_OIT
    }

    interface PipelineHandle {
        String pipelineLocation();

        CanvasVetoReason wrapVeto();

        long linear(boolean instanced);

        String canvasFailure();
    }

    private final GpuTexture color;
    private final GpuTexture depth;
    private final GpuBufferSlice projection;
    private final LongArrayList passes = new LongArrayList();
    private final ArrayList<PipelineHandle> pipelines = new ArrayList<>();
    private final LongArrayList draws = new LongArrayList();
    private final LongArrayList capOffsets = new LongArrayList();
    private final LongArrayList handles = new LongArrayList();
    private final LongArrayList descriptors = new LongArrayList();
    private final ArrayList<GpuTexture> crumblingTextures = new ArrayList<>();
    private final ArrayList<GpuBuffer> crumblingBuffers = new ArrayList<>();
    private final LongArrayList crumblingBufferStarts = new LongArrayList();
    private final LongArrayList crumblingBufferEnds = new LongArrayList();
    private boolean main;
    private boolean compatible;
    private boolean reported;
    private CanvasVetoReason vetoReason = CanvasVetoReason.NONE;
    private String vetoPipeline;
    private String vetoDetail;
    private boolean hasAttachmentDetails;
    private int attachmentColors;
    private int attachmentDepth;
    private boolean attachmentPaired;
    private boolean attachmentLoad;
    private boolean attachmentClear;
    private boolean attachmentStore;
    private boolean attachmentTiled;
    private GpuFormat attachmentFormat;
    private int attachmentMips;
    private int matched;
    private long worldProjection = -1L;
    private long shiftedBuffer;
    private float[] shiftedMatrix;
    private LongArrayList redirects;

    // Translate clip xy by the homogeneous w row, including asymmetric and orthographic projections.
    static float[] shift(float[] matrices, float x, float y) {
        var result = Arrays.copyOf(matrices, 16);
        for (int column = 0; column < 16; column += 4) {
            result[column] += x * result[column + 3];
            result[column + 1] += y * result[column + 3];
        }
        return result;
    }

    void jitter(long buffer, float[] projection) {
        shiftedBuffer = buffer;
        shiftedMatrix = projection;
        redirects = new LongArrayList();
    }

    void worldProjection(long offset) {
        worldProjection = offset;
    }

    CanvasPolicy(GpuTexture color, GpuTexture depth, GpuBufferSlice projection) {
        this.color = color;
        this.depth = depth;
        this.projection = projection;
    }

    public static boolean isCrumblingOverlayState(RenderPipeline pipeline) {
        if (pipeline == null
            || !CRUMBLING_PIPELINE.equals(pipeline.getLocation())
            || pipeline.getPolygonMode() != PolygonMode.FILL) {
            return false;
        }
        var topology = pipeline.getPrimitiveTopology();
        if (topology != PrimitiveTopology.QUADS && topology != PrimitiveTopology.TRIANGLES) {
            return false;
        }
        var shaders = pipeline.getShaders();
        if (shaders.size() != 2
            || !CRUMBLING_SHADER.equals(shaders.get(ShaderType.VERTEX))
            || !CRUMBLING_SHADER.equals(shaders.get(ShaderType.FRAGMENT))) {
            return false;
        }
        var defines = pipeline.getShaderDefines();
        if (!defines.flags().isEmpty() || !defines.values().isEmpty()) {
            return false;
        }
        var colors = pipeline.getColorTargetStates();
        if (colors.size() != 1 || colors.getFirst() == null) {
            return false;
        }
        var target = colors.getFirst();
        if ((target.writeMask() & 15) != 15 || !CRUMBLING_BLEND.equals(target.blendFunction().orElse(null))) {
            return false;
        }
        var depth = pipeline.getDepthStencilState();
        if (depth == null
            || depth.depthTest() != CompareOp.GREATER_THAN_OR_EQUAL
            || depth.writeDepth()
            || depth.stencilTest() != null) {
            return false;
        }
        float biasSlope = depth.depthBiasScaleFactor();
        float biasConstant = depth.depthBiasConstant();
        return Float.isFinite(biasSlope)
            && Float.isFinite(biasConstant)
            && (double) biasConstant >= Integer.MIN_VALUE
            && (double) biasConstant <= Integer.MAX_VALUE
            && (biasSlope != 0.0F || (int) biasConstant != 0);
    }

    static CanvasVetoReason evaluate(RenderPipeline pipeline) {
        return evaluate(pipeline, false);
    }

    static CanvasVetoReason evaluate(RenderPipeline pipeline, boolean crumblingOverlay) {
        var colors = pipeline.getColorTargetStates();
        if (colors.size() != 1 || colors.getFirst() == null) {
            return CanvasVetoReason.INCOMPATIBLE_ATTACHMENT;
        }
        var target = colors.getFirst();
        if ((target.writeMask() & 15) != 15) {
            return CanvasVetoReason.UNSUPPORTED_WRITE_MASK;
        }
        if (crumblingOverlay && isCrumblingOverlayState(pipeline)) {
            return CanvasVetoReason.NONE;
        }
        if (!blend(target.blendFunction().orElse(null))) {
            return CanvasVetoReason.UNSUPPORTED_BLEND;
        }
        return CanvasVetoReason.NONE;
    }

    static boolean accepts(RenderPipeline pipeline) {
        return accepts(pipeline, false);
    }

    static boolean accepts(RenderPipeline pipeline, boolean crumblingOverlay) {
        return evaluate(pipeline, crumblingOverlay) == CanvasVetoReason.NONE;
    }

    static boolean blend(BlendFunction function) {
        return function == null || function.equals(BlendFunction.TRANSLUCENT) || function.equals(BlendFunction.ADDITIVE);
    }

    static boolean matches(GpuBufferSlice slice, GpuBufferSlice projection) {
        return projection != null && slice != null && slice.buffer() == projection.buffer() && slice.offset() == projection.offset() && slice.length() == projection.length();
    }

    CanvasVetoReason vetoReason() {
        return vetoReason;
    }

    String vetoPipeline() {
        return vetoPipeline;
    }

    String vetoDetail() {
        if (vetoDetail == null && vetoReason == CanvasVetoReason.INCOMPATIBLE_ATTACHMENT && hasAttachmentDetails) {
            var details = new StringBuilder(96);
            appendAttachmentDetails(details, attachmentColors, attachmentDepth, attachmentPaired, attachmentLoad, attachmentClear, attachmentStore, attachmentTiled, attachmentFormat, attachmentMips);
            return details.toString();
        }
        return vetoDetail;
    }

    private void veto(CanvasVetoReason reason, String pipelineLocation, String detail) {
        vetoReason = reason;
        vetoPipeline = pipelineLocation;
        vetoDetail = detail;
    }

    void hazard(GpuTexture texture, String operation) {
        hazard(texture, operation, null);
    }

    void hazard(GpuTexture texture, String operation, String pipelineLocation) {
        if (texture == color && !passes.isEmpty() && vetoReason == CanvasVetoReason.NONE) {
            veto(CanvasVetoReason.MAIN_TEXTURE_HAZARD, pipelineLocation, operation);
        }
    }

    void trackCrumblingTexture(GpuTexture texture) {
        if (!main || !compatible || texture == null || vetoReason != CanvasVetoReason.NONE) {
            return;
        }
        for (int i = 0; i < crumblingTextures.size(); ++i) {
            if (crumblingTextures.get(i) == texture) {
                return;
            }
        }
        crumblingTextures.add(texture);
    }

    void trackCrumblingBuffer(GpuBuffer buffer, long offset, long size) {
        if (!main || !compatible || buffer == null || size <= 0L || vetoReason != CanvasVetoReason.NONE) {
            return;
        }
        long end = size > Long.MAX_VALUE - offset ? Long.MAX_VALUE : offset + size;
        crumblingBuffers.add(buffer);
        crumblingBufferStarts.add(offset);
        crumblingBufferEnds.add(end);
    }

    void textureWrite(GpuTexture texture, String operation) {
        if (texture == null || crumblingTextures.isEmpty() || vetoReason != CanvasVetoReason.NONE) {
            return;
        }
        for (int i = 0; i < crumblingTextures.size(); ++i) {
            if (crumblingTextures.get(i) == texture) {
                veto(CanvasVetoReason.RESOURCE_HAZARD, null, "crumbling texture mutated (" + operation + ")");
                return;
            }
        }
    }

    void bufferWrite(GpuBuffer buffer, long offset, long size, String operation) {
        if (buffer == null || size <= 0L || crumblingBuffers.isEmpty() || vetoReason != CanvasVetoReason.NONE) {
            return;
        }
        long writeEnd = size > Long.MAX_VALUE - offset ? Long.MAX_VALUE : offset + size;
        for (int i = 0; i < crumblingBuffers.size(); ++i) {
            if (crumblingBuffers.get(i) != buffer) {
                continue;
            }
            long start = crumblingBufferStarts.getLong(i);
            long end = crumblingBufferEnds.getLong(i);
            if (offset < end && start < writeEnd) {
                veto(CanvasVetoReason.RESOURCE_HAZARD, null, "crumbling buffer mutated (" + operation + ")");
                return;
            }
        }
    }

    void discardDrawGroup() {
        discardDrawGroup(null);
    }

    void discardDrawGroup(String pipelineLocation) {
        // A failed group can leave partially recorded patches at offsets the next command will reuse.
        if (vetoReason == CanvasVetoReason.NONE) {
            veto(CanvasVetoReason.DISCARDED_DRAW_GROUP, pipelineLocation, "draw group discarded");
        }
    }

    void begin(RenderPassDescriptor desc, long offset, boolean tiled) {
        main = false;
        compatible = false;
        if (vetoReason != CanvasVetoReason.NONE) {
            return;
        }
        var attachments = desc.attachments();
        int count = attachments.size();
        for (int i = 0; i < count; ++i) {
            if (attachments.get(i).textureView().texture() == color) {
                main = true;
                break;
            }
        }
        if (!main) {
            if (!crumblingTextures.isEmpty()) {
                for (int i = 0; i < count; ++i) {
                    var attachment = attachments.get(i);
                    if (attachment.store() || attachment.clearValue() != null) {
                        textureWrite(attachment.textureView().texture(), "offscreen render pass");
                    }
                }
            }
            return;
        }
        var sub = desc.layout().subpass(0);
        int colorCount = sub.colorAttachments().size();
        int slot = colorCount == 1 ? sub.colorAttachments().getByte(0) : -1;
        int z = sub.depthStencilAttachment();
        // A color-only sky prepass is the initial gamma image, before any depth-coupled geometry.
        if (z < 0 && passes.isEmpty() && !tiled && count == 1) {
            main = false;
            return;
        }
        boolean paired = z >= 0 && attachments.get(z).textureView().texture() == depth;
        boolean load = slot >= 0 && attachments.get(slot).load();
        boolean store = slot >= 0 && attachments.get(slot).store();
        boolean clear = slot >= 0 && attachments.get(slot).clearValue() != null;
        compatible = !tiled && slot >= 0 && z >= 0 && count == 2
            && load && store
            && attachments.get(slot).textureView().texture() == color
            && attachments.get(slot).textureView().baseMipLevel() == 0
            && paired
            && attachments.get(z).textureView().baseMipLevel() == 0
            && color.getFormat() == GpuFormat.RGBA8_UNORM
            && color.getMipLevels() == 1;
        if (compatible) {
            hasAttachmentDetails = false;
            passes.add(offset);
            return;
        }
        hasAttachmentDetails = true;
        attachmentColors = colorCount;
        attachmentDepth = z;
        attachmentPaired = paired;
        attachmentLoad = load;
        attachmentClear = clear;
        attachmentStore = store;
        attachmentTiled = tiled;
        attachmentFormat = color.getFormat();
        attachmentMips = color.getMipLevels();
        if (!passes.isEmpty()) {
            for (int i = 0; i < count; ++i) {
                var attachment = attachments.get(i);
                if (attachment.textureView().texture() == color && attachment.clearValue() != null) {
                    veto(CanvasVetoReason.MAIN_TEXTURE_HAZARD, null, "main color cleared during world");
                    return;
                }
            }
        }
    }

    void draw(PipelineHandle pipeline, long offset, long capOffset, boolean instanced, boolean managed) {
        if (!main || vetoReason != CanvasVetoReason.NONE) {
            return;
        }
        if (!compatible) {
            veto(CanvasVetoReason.INCOMPATIBLE_ATTACHMENT, pipeline.pipelineLocation(), null);
            return;
        }
        if (!managed) {
            CanvasVetoReason wrapVeto = pipeline.wrapVeto();
            if (wrapVeto != CanvasVetoReason.NONE) {
                veto(wrapVeto, pipeline.pipelineLocation(), null);
                return;
            }
            pipelines.add(pipeline);
            draws.add(instanced ? -offset : offset);
            capOffsets.add(capOffset);
            descriptors.add(WorldScene.opaqueDescriptor());
        }
    }

    void uniform(GpuBufferSlice slot, long address) {
        if (vetoReason == CanvasVetoReason.NONE && main && compatible && matches(slot, projection)) {
            matched++;
            if (redirects != null) {
                redirects.add(address);
            }
        }
    }

    void finish(MemorySegment commands) {
        if (vetoReason == CanvasVetoReason.NONE && passes.isEmpty()) {
            veto(CanvasVetoReason.NO_COLOR_DEPTH_PAIR, null, "no main color and depth pair");
        }
        if (vetoReason == CanvasVetoReason.NONE) {
            for (int i = 0; i < draws.size(); ++i) {
                var pipeline = pipelines.get(i);
                long handle = pipeline.linear(draws.getLong(i) < 0L);
                if (handle == 0L && vetoReason == CanvasVetoReason.NONE) {
                    String failure = pipeline.canvasFailure();
                    if (failure == null) {
                        veto(CanvasVetoReason.SHADER_COMPILING, pipeline.pipelineLocation(), null);
                    } else {
                        veto(CanvasVetoReason.SHADER_FAILED, pipeline.pipelineLocation(), failure);
                    }
                }
                handles.add(handle);
            }
        }
        if (vetoReason == CanvasVetoReason.NONE) {
            applyPatches(commands);
        }
        report();
    }

    void abort(String abortReason) {
        abort(CanvasVetoReason.MID_WORLD_SUBMIT, abortReason);
    }

    void abort(CanvasVetoReason reason, String abortDetail) {
        if (vetoReason == CanvasVetoReason.NONE) {
            veto(reason == null ? CanvasVetoReason.MID_WORLD_SUBMIT : reason, null, abortDetail);
        }
        report();
    }

    private void report() {
        if (reported) {
            return;
        }
        reported = true;
        if (vetoDetail == null && vetoReason == CanvasVetoReason.INCOMPATIBLE_ATTACHMENT && hasAttachmentDetails) {
            WorldScene.canvasIncompatibleAttachment(vetoPipeline, attachmentColors, attachmentDepth, attachmentPaired, attachmentLoad, attachmentClear, attachmentStore, attachmentTiled, attachmentFormat, attachmentMips, matched);
            return;
        }
        WorldScene.canvas(vetoReason, vetoPipeline, vetoDetail, matched);
    }

    public static void appendAttachmentDetails(StringBuilder out, int colors, int depth, boolean paired, boolean load, boolean clear, boolean store, boolean tiled, GpuFormat format, int mips) {
        out.append("colors=").append(colors)
            .append(" depth=").append(depth)
            .append(" paired=").append(paired)
            .append(" load=").append(load)
            .append(" clear=").append(clear)
            .append(" store=").append(store)
            .append(" tiled=").append(tiled)
            .append(" format=").append(format)
            .append(" mips=").append(mips);
    }

    void applyPatches(MemorySegment commands) {
        if (redirects != null) {
            for (int i = 0; i < redirects.size(); i++) {
                long address = redirects.getLong(i);
                commands.set(JAVA_LONG, address, shiftedBuffer);
                commands.set(JAVA_LONG, address + 8L, 0L);
            }
            if (worldProjection >= 0L) {
                commands.asSlice(worldProjection, 64L).copyFrom(MemorySegment.ofArray(shiftedMatrix));
            }
        }
        for (int i = 0; i < passes.size(); ++i) {
            commands.set(JAVA_INT, passes.getLong(i), 28);
        }
        for (int i = 0; i < draws.size(); ++i) {
            commands.set(JAVA_LONG, Math.abs(draws.getLong(i)) + 8L, handles.getLong(i));
            int flags = WorldScene.wrapped(descriptors.getLong(i));
            long capOffset = capOffsets.getLong(i);
            if (capOffset >= 0L) {
                commands.set(JAVA_INT, capOffset, (commands.get(JAVA_INT, capOffset) & ~Capabilities.DRAW_PASSTHROUGH) | flags);
            }
        }
    }
}
