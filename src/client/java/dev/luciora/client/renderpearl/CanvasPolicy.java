package dev.luciora.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.bridge.Capabilities;
import dev.luciora.client.WorldScene;
import it.unimi.dsi.fastutil.longs.LongArrayList;

import java.lang.foreign.MemorySegment;
import java.util.ArrayList;
import java.util.Arrays;

/**
 * Record original commands first. A veto discards only the patch list, including all earlier draws.
 */
final class CanvasPolicy {
    private final GpuTexture color;
    private final GpuTexture depth;
    private final GpuBufferSlice projection;
    private final LongArrayList passes = new LongArrayList();
    private final ArrayList<LucioraPipeline> pipelines = new ArrayList<>();
    private final LongArrayList draws = new LongArrayList();
    private final LongArrayList capOffsets = new LongArrayList();
    private final LongArrayList handles = new LongArrayList();
    private final LongArrayList descriptors = new LongArrayList();
    private boolean main;
    private boolean compatible;
    private String reason;
    private String details;
    private int matched;
    private long worldProjection = -1;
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

    static boolean accepts(RenderPipeline pipeline) {
        var colors = pipeline.getColorTargetStates();
        if (colors.size() != 1 || colors.getFirst() == null || (colors.getFirst().writeMask() & 15) != 15) {
            return false;
        }
        return blend(colors.getFirst().blendFunction().orElse(null));
    }

    static boolean blend(BlendFunction function) {
        return function == null || function.equals(BlendFunction.TRANSLUCENT) || function.equals(BlendFunction.ADDITIVE);
    }

    static boolean matches(GpuBufferSlice slice, GpuBufferSlice projection) {
        return projection != null && slice != null && slice.buffer() == projection.buffer() && slice.offset() == projection.offset() && slice.length() == projection.length();
    }

    void hazard(GpuTexture texture, String operation) {
        if (texture == color && !passes.isEmpty() && reason == null) {
            reason = operation;
        }
    }

    void discardDrawGroup() {
        // A failed group can leave partially recorded patches at offsets the next command will reuse.
        if (reason == null) {
            reason = "draw group discarded";
        }
    }

    void begin(RenderPassDescriptor desc, long offset, boolean tiled) {
        main = false;
        compatible = false;
        if (reason != null) {
            return;
        }
        var attachments = desc.attachments();
        for (var attachment : attachments) {
            main |= attachment.textureView().texture() == color;
        }
        if (!main) {
            return;
        }
        var sub = desc.layout().subpass(0);
        int slot = sub.colorAttachments().size() == 1 ? sub.colorAttachments().getByte(0) : -1;
        int z = sub.depthStencilAttachment();
        // A color-only sky prepass is the initial gamma image, before any depth-coupled geometry.
        if (z < 0 && passes.isEmpty() && !tiled && attachments.size() == 1) {
            main = false;
            return;
        }
        compatible = !tiled && slot >= 0 && z >= 0 && attachments.size() == 2 && attachments.get(slot).load() && attachments.get(slot).store() && attachments.get(slot).textureView().texture() == color && attachments.get(slot).textureView().baseMipLevel() == 0 && attachments.get(z).textureView().texture() == depth && attachments.get(z).textureView().baseMipLevel() == 0 && color.getFormat() == GpuFormat.RGBA8_UNORM && color.getMipLevels() == 1;
        if (!compatible) {
            details = " colors=" + sub.colorAttachments().size() + " depth=" + z + " paired=" + (z >= 0 && attachments.get(z).textureView().texture() == depth) + " load=" + (slot >= 0 && attachments.get(slot).load()) + " clear=" + (slot >= 0 && attachments.get(slot).clearValue() != null) + " store=" + (slot >= 0 && attachments.get(slot).store()) + " tiled=" + tiled + " format=" + color.getFormat() + " mips=" + color.getMipLevels();
        }
        if (compatible) {
            passes.add(offset);
        } else if (!passes.isEmpty() && attachments.stream().anyMatch(a -> a.textureView().texture() == color && a.clearValue() != null)) {
            reason = "main color cleared during world";
        }
    }

    void draw(LucioraPipeline pipeline, long offset, long capOffset, boolean instanced, boolean managed) {
        if (!main || reason != null) {
            return;
        }
        if (!compatible) {
            reason = pipeline.location + " main attachment layout" + details;
            return;
        }
        if (!managed) {
            if (!pipeline.canWrap()) {
                reason = pipeline.location + " blend or write mask";
                return;
            }
            pipelines.add(pipeline);
            draws.add(instanced ? -offset : offset);
            capOffsets.add(capOffset);
            descriptors.add(WorldScene.opaqueDescriptor());
        }
    }

    void uniform(GpuBufferSlice slot, long address) {
        if (reason == null && main && compatible && matches(slot, projection)) {
            matched++;
            if (redirects != null) {
                redirects.add(address);
            }
        }
    }

    void finish(MemorySegment commands) {
        if (reason == null && passes.isEmpty()) {
            reason = "no main color and depth pair";
        }
        if (reason == null) {
            for (int i = 0; i < draws.size(); ++i) {
                var pipeline = pipelines.get(i);
                long handle = pipeline.linear(draws.getLong(i) < 0);
                if (handle == 0 && reason == null) {
                    reason = pipeline.location + " " + (pipeline.canvasFailure() == null ? "compiling" : pipeline.canvasFailure());
                }
                handles.add(handle);
            }
        }
        if (reason == null) {
            applyPatches(commands);
        }
        WorldScene.canvas(reason, matched);
    }

    void abort(String abortReason) {
        if (reason == null) {
            reason = abortReason;
        }
        WorldScene.canvas(reason, matched);
    }

    void applyPatches(MemorySegment commands) {
        if (redirects != null) {
            for (int i = 0; i < redirects.size(); i++) {
                long address = redirects.getLong(i);
                commands.set(JAVA_LONG, address, shiftedBuffer);
                commands.set(JAVA_LONG, address + 8, 0);
            }
            if (worldProjection >= 0) {
                commands.asSlice(worldProjection, 64).copyFrom(MemorySegment.ofArray(shiftedMatrix));
            }
        }
        for (int i = 0; i < passes.size(); ++i) {
            commands.set(JAVA_INT, passes.getLong(i), 28);
        }
        for (int i = 0; i < draws.size(); ++i) {
            commands.set(JAVA_LONG, Math.abs(draws.getLong(i)) + 8, handles.getLong(i));
            int flags = WorldScene.wrapped(descriptors.getLong(i));
            long capOffset = capOffsets.getLong(i);
            if (WorldScene.MANAGED && capOffset >= 0) {
                commands.set(JAVA_INT, capOffset, (commands.get(JAVA_INT, capOffset) & ~Capabilities.DRAW_PASSTHROUGH) | flags);
            }
        }
    }
}
