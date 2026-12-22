package dev.luciora.harness.benchmark;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.GpuQueryPool;
import com.mojang.renderpearl.api.commands.RenderPass;
import org.lwjgl.vulkan.VkDrawIndexedIndirectCommand;

/** Render-thread timestamps. Keep the queries and indirect counts together until the same batch retires. */
public final class TerrainTimings {
    public static final int SOLID = 0;
    public static final int CUTOUT = 1;
    public static final int TRANSLUCENT = 2;
    private static final boolean MANAGED = Boolean.getBoolean("luciora.world.managed");
    private static final int BATCHES = 64;
    private static final int PAIRS = 8;
    private static final Batch[] pending = new Batch[BATCHES];
    private static GpuQueryPool queries;
    private static double period;
    private static int head;
    private static int tail;
    private static int active = -1;

    private TerrainTimings() {
    }

    private static final class Batch {
        final int[] layers = new int[PAIRS];
        int count;
        long sequence;
        long solidIndices;
        long cutoutIndices;
        long solidRecords;
        long cutoutRecords;
    }

    public static void begin(RenderPass pass, int layer) {
        if (queries == null) {
            var device = RenderSystem.getDevice();
            queries = device.createTimestampQueryPool(BATCHES * PAIRS * 2);
            period = device.getDeviceInfo().timestampPeriod();
            for (int i = 0; i < BATCHES; i++) {
                pending[i] = new Batch();
            }
        }
        var batch = pending[tail];
        if (active != -1 || batch.sequence != 0 || batch.count >= PAIRS) {
            throw new IllegalStateException("Overlapping or exhausted terrain timestamp slots");
        }
        active = layer;
        batch.layers[batch.count] = layer;
        pass.writeTimestamp(queries, (tail * PAIRS + batch.count) * 2);
    }

    public static void end(RenderPass pass) {
        var batch = pending[tail];
        pass.writeTimestamp(queries, (tail * PAIRS + batch.count) * 2 + 1);
        batch.count++;
        active = -1;
    }

    public static void drawn(long commands, int count) {
        // Managed draws use different arguments on the worker. Never count their Java binding anchors.
        if (MANAGED || (active != SOLID && active != CUTOUT)) {
            return;
        }
        long indices = 0;
        for (int i = 0; i < count; i++) {
            indices += Integer.toUnsignedLong(VkDrawIndexedIndirectCommand.nindexCount(commands + (long) i * VkDrawIndexedIndirectCommand.SIZEOF));
        }
        var batch = pending[tail];
        if (active == SOLID) {
            batch.solidIndices += indices;
            batch.solidRecords += count;
        } else {
            batch.cutoutIndices += indices;
            batch.cutoutRecords += count;
        }
    }

    static void submitted(long sequence) {
        if (queries == null || pending[tail].count == 0) {
            return;
        }
        pending[tail].sequence = sequence;
        tail = (tail + 1) % BATCHES;
        if (head == tail) {
            throw new IllegalStateException("Unretired terrain timestamp batches");
        }
    }

    static void retired(long sequence) {
        if (queries == null || head == tail || sequence < pending[head].sequence) {
            return;
        }
        var batch = pending[head];
        if (sequence != batch.sequence) {
            throw new IllegalStateException("Skipped terrain timestamp batch " + batch.sequence);
        }
        var ticks = queries.getValues(head * PAIRS * 2, batch.count * 2);
        for (int i = 0; i < batch.count; i++) {
            long elapsed = ticks[2 * i + 1].orElseThrow() - ticks[2 * i].orElseThrow();
            if (elapsed < 0) {
                throw new IllegalStateException("Invalid terrain timestamp order");
            }
            long ns = Math.round(elapsed * period);
            switch (batch.layers[i]) {
                case SOLID -> Benchmark.solidGpuNs += ns;
                case CUTOUT -> Benchmark.cutoutGpuNs += ns;
                case TRANSLUCENT -> Benchmark.translucentGpuNs += ns;
                default -> throw new IllegalStateException("Unknown terrain layer");
            }
        }
        Benchmark.solidIndices += batch.solidIndices;
        Benchmark.cutoutIndices += batch.cutoutIndices;
        Benchmark.solidRecords += batch.solidRecords;
        Benchmark.cutoutRecords += batch.cutoutRecords;
        batch.solidIndices = batch.cutoutIndices = batch.solidRecords = batch.cutoutRecords = 0;
        batch.sequence = batch.count = 0;
        head = (head + 1) % BATCHES;
    }

    static void close() {
        if (queries != null) {
            queries.close();
            queries = null;
        }
    }
}
