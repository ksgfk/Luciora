package dev.luciora.harness.benchmark;

import com.sun.management.ThreadMXBean;
import it.unimi.dsi.fastutil.longs.LongOpenHashSet;

import java.lang.management.GarbageCollectorMXBean;
import java.lang.management.ManagementFactory;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.LongAdder;

import net.minecraft.client.Minecraft;

/**
 * Cumulative counters. Workers never block on a frame boundary or retain a mesh.
 */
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
    private static final LongAdder STAGED = new LongAdder();
    private static final LongAdder BYTES = new LongAdder();
    private static final LongAdder POOLED = new LongAdder();
    private static final LongAdder RESERVE = new LongAdder();
    private static final LongAdder COPY = new LongAdder();
    private static final LongAdder PUBLISH_WAIT = new LongAdder();
    private static final LongAdder RELEASE = new LongAdder();
    private static final LongAdder CLOSES = new LongAdder();
    private static final AtomicLong LIVE = new AtomicLong();
    private static final AtomicLong PEAK = new AtomicLong();
    private static final AtomicLong POOL = new AtomicLong();
    private static final LongOpenHashSet SCHEDULED_SECTIONS = new LongOpenHashSet();
    private static final LongOpenHashSet COMPLETED_SECTIONS = new LongOpenHashSet();
    private static volatile boolean trackSections;
    static long drainWait;
    static long residentWrite;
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

    public static void scheduled(long sectionNode) {
        if (!trackSections) {
            return;
        }
        synchronized (SCHEDULED_SECTIONS) {
            SCHEDULED_SECTIONS.add(sectionNode);
        }
    }

    public static void completed(long sectionNode) {
        if (!trackSections) {
            return;
        }
        synchronized (COMPLETED_SECTIONS) {
            COMPLETED_SECTIONS.add(sectionNode);
        }
    }

    static void startSectionTracking() {
        synchronized (SCHEDULED_SECTIONS) {
            SCHEDULED_SECTIONS.clear();
        }
        synchronized (COMPLETED_SECTIONS) {
            COMPLETED_SECTIONS.clear();
        }
        trackSections = true;
    }

    static void stopSectionTracking() {
        trackSections = false;
    }

    static LongOpenHashSet snapshotScheduled() {
        synchronized (SCHEDULED_SECTIONS) {
            return new LongOpenHashSet(SCHEDULED_SECTIONS);
        }
    }

    static LongOpenHashSet snapshotCompleted() {
        synchronized (COMPLETED_SECTIONS) {
            return new LongOpenHashSet(COMPLETED_SECTIONS);
        }
    }

    public static void uploaded(long start) {
        uploadNanos += System.nanoTime() - start;
        uploads++;
    }

    static void staged(long bytes, long reserveNs, long copyNs, boolean pooled, long poolBytes) {
        STAGED.increment();
        BYTES.add(bytes);
        RESERVE.add(reserveNs);
        COPY.add(copyNs);
        if (pooled) {
            POOLED.increment();
        }
        PEAK.accumulateAndGet(LIVE.addAndGet(bytes), Math::max);
        POOL.accumulateAndGet(poolBytes, Math::max);
    }

    static void lockWait(boolean drain, long ns) {
        if (drain) {
            drainWait += ns;
        } else {
            PUBLISH_WAIT.add(ns);
        }
    }

    static void released(long bytes, long elapsedNs, boolean closedArena) {
        LIVE.addAndGet(-bytes);
        RELEASE.add(elapsedNs);
        if (closedArena) {
            CLOSES.increment();
        }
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

    record Snapshot(long sections, long faces, long workerSections, long workerFaces, long workerCpuNs,
                    long mainMeshCpuNs, long uploadNs, long uploadCalls, long gcCount, long gcMs, long stageCount,
                    long stageBytes, long stagePooled, long stageReserveNs, long stageCopyNs, long publishWaitNs,
                    long drainWaitNs, long residentWriteNs, long stageReleaseNs, long arenaCloses, long stagePeakBytes,
                    long stagePoolBytes, long stageLiveBytes) {
        Snapshot delta(Snapshot start) {
            return new Snapshot(sections - start.sections, faces - start.faces, workerSections - start.workerSections, workerFaces - start.workerFaces, workerCpuNs - start.workerCpuNs, mainMeshCpuNs - start.mainMeshCpuNs, uploadNs - start.uploadNs, uploadCalls - start.uploadCalls, gcCount - start.gcCount, gcMs - start.gcMs, stageCount - start.stageCount, stageBytes - start.stageBytes, stagePooled - start.stagePooled, stageReserveNs - start.stageReserveNs, stageCopyNs - start.stageCopyNs, publishWaitNs - start.publishWaitNs, drainWaitNs - start.drainWaitNs, residentWriteNs - start.residentWriteNs, stageReleaseNs - start.stageReleaseNs, arenaCloses - start.arenaCloses, stagePeakBytes, stagePoolBytes, stageLiveBytes);
        }
    }

    static Snapshot startWindow() {
        PEAK.set(LIVE.get());
        return snapshot();
    }

    static Snapshot snapshot() {
        long count = 0;
        long time = 0;
        for (var collector : COLLECTORS) {
            count += collector.getCollectionCount();
            time += collector.getCollectionTime();
        }
        return new Snapshot(builds(), FACES.sum(), WORKERS.sum(), WORKER_FACES.sum(), WORKER_CPU.sum(), MAIN_CPU.sum(), uploadNanos, uploads, count, time, STAGED.sum(), BYTES.sum(), POOLED.sum(), RESERVE.sum(), COPY.sum(), PUBLISH_WAIT.sum(), drainWait, residentWrite, RELEASE.sum(), CLOSES.sum(), PEAK.get(), POOL.get(), LIVE.get());
    }
}
