package dev.luciora.client.world;

import com.mojang.blaze3d.vertex.BufferBuilder;
import com.mojang.blaze3d.vertex.ByteBufferBuilder;
import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.blaze3d.vertex.PoseStack;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.client.rhi.NativeBuffer;

import java.lang.foreign.MemorySegment;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;

import net.minecraft.client.model.geom.ModelPart;
import net.minecraft.client.renderer.StagedVertexBuffer.Draw;

/**
 * Only a contiguous rigid prefix can be deferred. A non-instanced consumer replays it before reading the slice.
 */
final class RigidBakes {
    private static final class Part {
        final PoseStack.Pose pose = new PoseStack.Pose();
        List<ModelPart.Cube> cubes;
        int light;
        int overlay;
        int color;
        int end;
        Part next;
    }

    private final ArrayList<Part> parts = new ArrayList<>();
    private final IdentityHashMap<Draw, Part> tails = new IdentityHashMap<>();
    private int used;
    private long deferred;
    private long replayed;

    boolean empty() {
        return tails.isEmpty();
    }

    boolean contiguous(Draw draw, int start) {
        var tail = tails.get(draw);
        return start == (tail == null ? 0 : tail.end);
    }

    void append(Draw draw, int end, List<ModelPart.Cube> cubes, PoseStack.Pose pose, int light, int overlay, int color) {
        if (used == parts.size()) {
            parts.add(new Part());
        }
        var part = parts.get(used++);
        part.pose.set(pose);
        part.cubes = cubes;
        part.light = light;
        part.overlay = overlay;
        part.color = color;
        part.end = end;
        var previous = tails.put(draw, part);
        part.next = previous == null ? part : previous.next;
        if (previous != null) {
            previous.next = part;
        }
        deferred++;
    }

    void restore(Draw draw, CommandTape tape, GpuBuffer vertex, long offset) {
        var tail = tails.remove(draw);
        if (tail == null) {
            return;
        }
        int size = Math.multiplyExact(tail.end, DefaultVertexFormat.ENTITY.getVertexSize());
        try (var storage = new ByteBufferBuilder(size)) {
            var builder = new BufferBuilder(storage, PrimitiveTopology.QUADS, DefaultVertexFormat.ENTITY);
            var part = tail;
            do {
                part = part.next;
                for (var cube : part.cubes) {
                    cube.compile(part.pose, builder, part.light, part.overlay, part.color);
                }
                replayed++;
            } while (part != tail);
            try (var mesh = builder.buildOrThrow()) {
                var data = mesh.vertexBuffer();
                if (data.remaining() != size) {
                    throw new IllegalStateException("Rigid fallback changed vertex count");
                }
                tape.writeBuffer((NativeBuffer) vertex, offset, MemorySegment.ofBuffer(data));
            }
        }
    }

    String stats() {
        return "rigidDeferred=" + deferred + " rigidReplayed=" + replayed;
    }

    void clear() {
        tails.clear();
        while (used > 0) {
            var part = parts.get(--used);
            part.cubes = null;
            part.next = null;
        }
    }
}
