package dev.luciora.harness.benchmark;

import java.lang.management.GarbageCollectorMXBean;
import java.lang.management.ManagementFactory;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.LongAdder;

import com.sun.management.ThreadMXBean;
import net.minecraft.client.Minecraft;

/** Cumulative counters. Workers never block on a frame boundary or retain a mesh. */
public final class BenchmarkCounters {
    private static final ThreadMXBean THREADS = ManagementFactory.getPlatformMXBean(ThreadMXBean.class);
    private static final List<GarbageCollectorMXBean> COLLECTORS = ManagementFactory.getGarbageCollectorMXBeans();
    private static final AtomicInteger ACTIVE = new AtomicInteger();
    private static final LongAdder BUILDS = new LongAdder();
    private static final LongAdder FACES = new LongAdder();
    private static final LongAdder WORKER_CPU = new LongAdder();
    private static final LongAdder MAIN_CPU = new LongAdder();
    private static final LongAdder WORKERS = new LongAdder();
    private static final LongAdder WORKER_FACES = new LongAdder();
    static long geometryUploads;
    private static long uploadNanos;
    private static long uploads;

    private BenchmarkCounters() {
    }

    static void enable() {
        THREADS.setThreadCpuTimeEnabled(true);
        THREADS.setThreadAllocatedMemoryEnabled(true);
    }

    public static long begin() {
        ACTIVE.incrementAndGet();
        return THREADS.getCurrentThreadCpuTime();
    }

    public static long elapsed(long start) {
        return THREADS.getCurrentThreadCpuTime() - start;
    }

    public static void end(long cpu, int faces) {
        if (faces >= 0) {
            if (Minecraft.getInstance().isSameThread()) {
                MAIN_CPU.add(cpu);
            } else {
                WORKER_CPU.add(cpu);
                WORKERS.increment();
                WORKER_FACES.add(faces);
            }
            FACES.add(faces);
            BUILDS.increment();
        }
        ACTIVE.decrementAndGet();
    }

    public static void geometryUploaded() {
        geometryUploads++;
    }

    public static void uploaded(long start) {
        uploadNanos += System.nanoTime() - start;
        uploads++;
    }

    static long cpu() {
        return THREADS.getCurrentThreadCpuTime();
    }

    static long allocated() {
        return THREADS.getThreadAllocatedBytes(Thread.currentThread().threadId());
    }

    static long builds() {
        return BUILDS.sum();
    }

    static boolean idle() {
        return ACTIVE.get() == 0;
    }

    record Snapshot(long sections, long faces, long workerSections, long workerFaces, long workerCpuNs, long mainMeshCpuNs,
                    long uploadNs, long uploadCalls, long gcCount, long gcMs) {
        Snapshot delta(Snapshot start) {
            return new Snapshot(sections - start.sections, faces - start.faces, workerSections - start.workerSections,
                    workerFaces - start.workerFaces, workerCpuNs - start.workerCpuNs, mainMeshCpuNs - start.mainMeshCpuNs,
                    uploadNs - start.uploadNs, uploadCalls - start.uploadCalls, gcCount - start.gcCount, gcMs - start.gcMs);
        }
    }

    static Snapshot snapshot() {
        long count = 0;
        long time = 0;
        for (var collector : COLLECTORS) {
            count += collector.getCollectionCount();
            time += collector.getCollectionTime();
        }
        return new Snapshot(builds(), FACES.sum(), WORKERS.sum(), WORKER_FACES.sum(), WORKER_CPU.sum(), MAIN_CPU.sum(),
                uploadNanos, uploads, count, time);
    }
}
