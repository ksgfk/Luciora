package dev.luciora.client.renderpearl;

import com.google.gson.JsonParseException;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.GpuQueryPool;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.device.DeviceInfo;
import com.mojang.renderpearl.api.device.GpuDebugOptions;
import com.mojang.renderpearl.api.device.GpuDevice;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.SpvModule;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.frontend.FrontendCommandEncoder;
import com.mojang.renderpearl.frontend.FrontendGpuDevice;
import com.mojang.renderpearl.util.ShaderCompileException;
import dev.luciora.bridge.Capabilities;
import dev.luciora.client.WorldScene;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.config.PipelineConfigs;
import dev.luciora.client.renderpearl.CommandTape.MidWorldSubmitTrigger;
import dev.luciora.client.renderpearl.LucioraPipeline.CanvasDerivation;
import dev.luciora.client.rhi.NativeBuffer;
import dev.luciora.client.rhi.NativeEnvironment;
import dev.luciora.client.rhi.NativeRenderer;
import dev.luciora.client.rhi.NativeRuntime;
import dev.luciora.diagnostics.ExtractionProfile;
import dev.luciora.diagnostics.SurfaceMaterial;

import java.io.IOException;
import java.lang.ref.WeakReference;
import java.nio.ByteBuffer;
import java.nio.file.Path;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.OptionalDouble;
import java.util.concurrent.ArrayBlockingQueue;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.Executor;
import java.util.concurrent.RejectedExecutionException;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.function.BooleanSupplier;
import java.util.function.IntConsumer;
import java.util.function.Supplier;

import org.slf4j.LoggerFactory;

public final class LucioraGpuDevice implements GpuDevice, AutoCloseable {
    /**
     * Device-owned bounded daemon executor for non-blocking 0A canvas SPIR-V prewarm.
     * Isolated from Minecraft chunk workers; stale reload generations are discarded without join().
     */
    static final class CanvasPrewarmer implements AutoCloseable {
        static final int DEFAULT_MAX_QUEUE_CAPACITY = 512;
        static final String THREAD_NAME_PREFIX = "luciora-canvas-prewarm-";

        static final class PrewarmScope {
            private final long generation;
            private final AtomicBoolean retired = new AtomicBoolean();
            private final AtomicBoolean installReady;

            PrewarmScope(long generation, boolean installReady) {
                this.generation = generation;
                this.installReady = new AtomicBoolean(installReady);
            }

            long generation() {
                return generation;
            }

            boolean isRetired() {
                return retired.get();
            }

            boolean isInstallReady() {
                return installReady.get();
            }

            void markInstallReady() {
                installReady.set(true);
            }

            boolean retire() {
                return retired.compareAndSet(false, true);
            }
        }

        private static final class CompletedDerivation {
            final LucioraPipeline pipeline;
            final CanvasDerivation derivation;
            private final AtomicBoolean claimed = new AtomicBoolean();

            CompletedDerivation(LucioraPipeline pipeline, CanvasDerivation derivation) {
                this.pipeline = pipeline;
                this.derivation = derivation;
            }

            boolean claim() {
                return claimed.compareAndSet(false, true);
            }
        }

        private static final class SourceEntry {
            final WeakReference<ShaderSource> source;
            final PrewarmScope scope;

            SourceEntry(ShaderSource source, PrewarmScope scope) {
                this.source = new WeakReference<>(source);
                this.scope = scope;
            }
        }

        private final class PrewarmTask implements Runnable {
            final LucioraPipeline pipeline;
            final Supplier<ShaderProgramCache.Artifact> supplier;
            final PrewarmScope scope;

            PrewarmTask(LucioraPipeline pipeline, Supplier<ShaderProgramCache.Artifact> supplier, PrewarmScope scope) {
                this.pipeline = pipeline;
                this.supplier = supplier;
                this.scope = scope;
            }

            @Override
            public void run() {
                runPrewarmTask(this);
            }
        }

        private final ThreadPoolExecutor executor;
        private final int maxRetryCapacity;
        private final AtomicLong generation = new AtomicLong(1L);
        private volatile PrewarmScope globalScope = new PrewarmScope(1L, true);
        private final ConcurrentLinkedQueue<CompletedDerivation> completed = new ConcurrentLinkedQueue<>();
        private final ArrayList<SourceEntry> sourceScopes = new ArrayList<>(4);
        private PrewarmScope activeReloadScope;
        private final Object deferredLock = new Object();
        private final ArrayDeque<CompletedDerivation> deferredInstall = new ArrayDeque<>();
        private final Object retryLock = new Object();
        private final ArrayDeque<PrewarmTask> retryQueue;
        private final AtomicBoolean closed = new AtomicBoolean();
        private final AtomicLong submittedCount = new AtomicLong();
        private final AtomicLong completedCount = new AtomicLong();
        private final AtomicLong discardedCount = new AtomicLong();
        private final AtomicLong rejectedCount = new AtomicLong();
        private long registeredCount;

        CanvasPrewarmer() {
            this(defaultThreadCount(), DEFAULT_MAX_QUEUE_CAPACITY);
        }

        CanvasPrewarmer(int maxThreads, int queueCapacity) {
            if (maxThreads < 1 || queueCapacity < 1) {
                throw new IllegalArgumentException("Invalid canvas prewarmer bounds");
            }
            this.maxRetryCapacity = queueCapacity;
            this.retryQueue = new ArrayDeque<>(Math.min(queueCapacity, 64));
            this.executor = createBoundedExecutor(maxThreads, queueCapacity);
        }

        private static int defaultThreadCount() {
            return Math.clamp(Runtime.getRuntime().availableProcessors() / 2, 1, 2);
        }

        private static ThreadPoolExecutor createBoundedExecutor(int maxThreads, int queueCapacity) {
            var threadIds = new AtomicInteger();
            var pool = new ThreadPoolExecutor(
                maxThreads,
                maxThreads,
                30L,
                TimeUnit.SECONDS,
                new ArrayBlockingQueue<>(queueCapacity),
                runnable -> {
                    var thread = new Thread(runnable, THREAD_NAME_PREFIX + threadIds.incrementAndGet());
                    thread.setDaemon(true);
                    thread.setPriority(Math.max(Thread.MIN_PRIORITY, Thread.NORM_PRIORITY - 1));
                    return thread;
                },
                new ThreadPoolExecutor.AbortPolicy()
            );
            pool.allowCoreThreadTimeOut(true);
            return pool;
        }

        long currentGeneration() {
            return generation.get();
        }

        PrewarmScope currentScope() {
            return globalScope;
        }

        boolean isStale(PrewarmScope scope) {
            return closed.get() || scope == null || scope.isRetired() || scope.generation() != generation.get();
        }

        boolean canInstall(PrewarmScope scope) {
            return !isStale(scope) && scope.isInstallReady();
        }

        boolean isClosed() {
            return closed.get();
        }

        boolean isShutdown() {
            return executor.isShutdown();
        }

        private static PrewarmScope retiredScope(long generationValue) {
            var scope = new PrewarmScope(generationValue, false);
            scope.retire();
            return scope;
        }

        private SourceEntry findOrCreateSourceEntry(ShaderSource source, boolean reloadManaged) {
            sourceScopes.removeIf(entry -> entry.source.get() == null);
            long activeGeneration = generation.get();
            for (int i = sourceScopes.size() - 1; i >= 0; --i) {
                var entry = sourceScopes.get(i);
                if (entry.source.get() == source) {
                    if (!entry.scope.isRetired() && entry.scope.generation() != activeGeneration) {
                        var refreshed = new SourceEntry(
                            source,
                            new PrewarmScope(activeGeneration, entry.scope.isInstallReady()));
                        if (activeReloadScope == entry.scope) {
                            activeReloadScope = refreshed.scope;
                        }
                        sourceScopes.set(i, refreshed);
                        return refreshed;
                    }
                    return entry;
                }
            }
            var created = new SourceEntry(source, new PrewarmScope(activeGeneration, !reloadManaged));
            sourceScopes.add(created);
            trimRetiredSourceEntries();
            return created;
        }

        private void trimRetiredSourceEntries() {
            if (sourceScopes.size() <= 64) {
                return;
            }
            sourceScopes.removeIf(entry -> entry.source.get() == null || entry.scope.isRetired());
        }

        synchronized PrewarmScope scopeFor(ShaderSource source) {
            if (closed.get()) {
                return retiredScope(generation.get());
            }
            if (source == null) {
                return globalScope;
            }
            return findOrCreateSourceEntry(source, false).scope;
        }

        synchronized PrewarmScope registerReloadSource(ShaderSource source) {
            if (closed.get()) {
                return retiredScope(generation.get());
            }
            if (source == null) {
                return globalScope;
            }
            return findOrCreateSourceEntry(source, true).scope;
        }

        synchronized void retireSource(ShaderSource source) {
            if (source == null) {
                return;
            }
            sourceScopes.removeIf(entry -> entry.source.get() == null);
            boolean found = false;
            for (int i = sourceScopes.size() - 1; i >= 0; --i) {
                var entry = sourceScopes.get(i);
                if (entry.source.get() == source) {
                    entry.scope.retire();
                    if (activeReloadScope == entry.scope) {
                        activeReloadScope = null;
                    }
                    found = true;
                    break;
                }
            }
            if (!found && !closed.get()) {
                sourceScopes.add(new SourceEntry(source, retiredScope(generation.get())));
                trimRetiredSourceEntries();
            }
            purgeStaleWork();
        }

        synchronized void onReloadApplied(ShaderSource activeSource) {
            if (closed.get()) {
                return;
            }
            sourceScopes.removeIf(entry -> entry.source.get() == null);
            PrewarmScope appliedScope = null;
            if (activeSource != null) {
                var entry = findOrCreateSourceEntry(activeSource, true);
                if (!entry.scope.isRetired()) {
                    appliedScope = entry.scope;
                }
            }
            if (activeReloadScope != null && activeReloadScope != appliedScope) {
                activeReloadScope.retire();
            }
            if (appliedScope != null) {
                activeReloadScope = appliedScope;
                synchronized (deferredLock) {
                    appliedScope.markInstallReady();
                    promoteDeferredInstallLocked(appliedScope);
                }
            } else {
                activeReloadScope = null;
            }
            purgeStaleWork();
        }

        synchronized long bumpGeneration() {
            if (closed.get()) {
                return generation.get();
            }
            long next = generation.incrementAndGet();
            globalScope = new PrewarmScope(next, true);
            purgeStaleWork();
            return next;
        }

        boolean submit(LucioraPipeline pipeline, Supplier<ShaderProgramCache.Artifact> supplier, PrewarmScope scope) {
            if (pipeline == null || supplier == null || isStale(scope) || pipeline.isCanvasPrewarmCancelled()) {
                discardedCount.incrementAndGet();
                return false;
            }
            var task = new PrewarmTask(pipeline, supplier, scope);
            try {
                executor.execute(task);
                submittedCount.incrementAndGet();
                return true;
            } catch (RejectedExecutionException rejected) {
                if (closed.get() || isStale(scope) || pipeline.isCanvasPrewarmCancelled()) {
                    discardedCount.incrementAndGet();
                    return false;
                }
                rejectedCount.incrementAndGet();
                return enqueueRetry(task);
            }
        }

        private boolean enqueueRetry(PrewarmTask task) {
            synchronized (retryLock) {
                pruneRetryQueueLocked();
                if (closed.get() || isStale(task.scope) || task.pipeline.isCanvasPrewarmCancelled()) {
                    discardedCount.incrementAndGet();
                    return false;
                }
                if (retryQueue.size() >= maxRetryCapacity) {
                    return false;
                }
                retryQueue.addLast(task);
                return true;
            }
        }

        private void pruneRetryQueueLocked() {
            retryQueue.removeIf(task -> {
                if (isStale(task.scope) || task.pipeline.isCanvasPrewarmCancelled()) {
                    discardedCount.incrementAndGet();
                    return true;
                }
                return false;
            });
        }

        private void flushRetryQueue() {
            synchronized (retryLock) {
                while (!retryQueue.isEmpty() && !closed.get()) {
                    PrewarmTask task = retryQueue.peekFirst();
                    if (isStale(task.scope) || task.pipeline.isCanvasPrewarmCancelled()) {
                        retryQueue.removeFirst();
                        discardedCount.incrementAndGet();
                        continue;
                    }
                    try {
                        executor.execute(task);
                        retryQueue.removeFirst();
                        submittedCount.incrementAndGet();
                    } catch (RejectedExecutionException stillFull) {
                        break;
                    }
                }
            }
        }

        private static boolean isFatalJvmError(Throwable error) {
            return error instanceof VirtualMachineError
                || error instanceof LinkageError;
        }

        private void runPrewarmTask(PrewarmTask task) {
            var pipeline = task.pipeline;
            var scope = task.scope;
            if (isStale(scope) || pipeline.isCanvasPrewarmCancelled()) {
                discardedCount.incrementAndGet();
                return;
            }
            ShaderProgramCache.Artifact artifact = null;
            Throwable failure = null;
            Error fatalError = null;
            try {
                artifact = task.supplier.get();
            } catch (RuntimeException ex) {
                failure = LucioraPipeline.unwrapFailure(ex);
            } catch (Error error) {
                LoggerFactory.getLogger("luciora").error("Canvas prewarm worker failed for {}", pipeline.location, error);
                Throwable unwrapped = LucioraPipeline.unwrapFailure(error);
                failure = unwrapped;
                if (isFatalJvmError(error) || isFatalJvmError(unwrapped)) {
                    fatalError = error;
                }
            }
            if (fatalError != null) {
                try {
                    publishPrewarmResult(pipeline, scope, null, failure);
                } catch (Throwable suppressed) {
                    fatalError.addSuppressed(suppressed);
                }
                throw fatalError;
            }
            publishPrewarmResult(pipeline, scope, artifact, failure);
        }

        private void publishPrewarmResult(LucioraPipeline pipeline, PrewarmScope scope, ShaderProgramCache.Artifact artifact, Throwable failure) {
            if (isStale(scope) || pipeline.isCanvasPrewarmCancelled()) {
                discardedCount.incrementAndGet();
                return;
            }
            var derivation = new CanvasDerivation(scope, artifact, failure);
            pipeline.publishCanvasDerivation(derivation);
            completed.add(new CompletedDerivation(pipeline, derivation));
            completedCount.incrementAndGet();
            if (isStale(scope) || pipeline.isCanvasPrewarmCancelled()) {
                purgeStaleCompleted();
            }
        }

        int drainCompleted(BooleanSupplier rendererReady) {
            if (closed.get() || (rendererReady != null && !rendererReady.getAsBoolean())) {
                purgeAllCompleted();
                purgeAllDeferredInstall();
                purgeAllRetry();
                return 0;
            }
            int registered = 0;
            CompletedDerivation entry;
            while ((entry = completed.poll()) != null) {
                if (closed.get() || (rendererReady != null && !rendererReady.getAsBoolean())) {
                    if (entry.claim()) {
                        discardedCount.incrementAndGet();
                    }
                    purgeAllCompleted();
                    purgeAllDeferredInstall();
                    purgeAllRetry();
                    break;
                }
                var scope = entry.derivation.scope();
                if (isStale(scope) || entry.pipeline.isCanvasPrewarmCancelled()) {
                    if (entry.claim()) {
                        discardedCount.incrementAndGet();
                    }
                    continue;
                }
                if (!scope.isInstallReady()) {
                    boolean parked = false;
                    synchronized (deferredLock) {
                        if (!closed.get() && !isStale(scope) && !entry.pipeline.isCanvasPrewarmCancelled() && !scope.isInstallReady()) {
                            deferredInstall.addLast(entry);
                            parked = true;
                        }
                    }
                    if (parked) {
                        continue;
                    }
                    if (closed.get() || isStale(scope) || entry.pipeline.isCanvasPrewarmCancelled()) {
                        if (entry.claim()) {
                            discardedCount.incrementAndGet();
                        }
                        continue;
                    }
                }
                if (!entry.claim()) {
                    continue;
                }
                if (entry.pipeline.installCanvasDerivation(entry.derivation, this)) {
                    registered++;
                }
            }
            registeredCount += registered;
            flushRetryQueue();
            return registered;
        }

        private void promoteDeferredInstallLocked(PrewarmScope targetScope) {
            int count = deferredInstall.size();
            for (int i = 0; i < count; ++i) {
                CompletedDerivation entry = deferredInstall.removeFirst();
                var scope = entry.derivation.scope();
                if (isStale(scope) || entry.pipeline.isCanvasPrewarmCancelled()) {
                    if (entry.claim()) {
                        discardedCount.incrementAndGet();
                    }
                } else if (scope == targetScope) {
                    completed.add(entry);
                } else {
                    deferredInstall.addLast(entry);
                }
            }
        }

        private void purgeStaleWork() {
            executor.getQueue().removeIf(runnable -> {
                if (runnable instanceof PrewarmTask task && (isStale(task.scope) || task.pipeline.isCanvasPrewarmCancelled())) {
                    discardedCount.incrementAndGet();
                    return true;
                }
                return false;
            });
            synchronized (retryLock) {
                pruneRetryQueueLocked();
            }
            purgeStaleCompleted();
            purgeStaleDeferredInstall();
            flushRetryQueue();
        }

        private void purgeStaleCompleted() {
            completed.removeIf(entry -> {
                if (isStale(entry.derivation.scope()) || entry.pipeline.isCanvasPrewarmCancelled()) {
                    if (entry.claim()) {
                        discardedCount.incrementAndGet();
                    }
                    return true;
                }
                return false;
            });
        }

        private void purgeStaleDeferredInstall() {
            synchronized (deferredLock) {
                deferredInstall.removeIf(entry -> {
                    if (isStale(entry.derivation.scope()) || entry.pipeline.isCanvasPrewarmCancelled()) {
                        if (entry.claim()) {
                            discardedCount.incrementAndGet();
                        }
                        return true;
                    }
                    return false;
                });
            }
        }

        private void purgeAllCompleted() {
            CompletedDerivation entry;
            while ((entry = completed.poll()) != null) {
                if (entry.claim()) {
                    discardedCount.incrementAndGet();
                }
            }
        }

        private void purgeAllDeferredInstall() {
            synchronized (deferredLock) {
                while (!deferredInstall.isEmpty()) {
                    if (deferredInstall.removeFirst().claim()) {
                        discardedCount.incrementAndGet();
                    }
                }
            }
        }

        private void purgeAllRetry() {
            synchronized (retryLock) {
                if (!retryQueue.isEmpty()) {
                    discardedCount.addAndGet(retryQueue.size());
                    retryQueue.clear();
                }
            }
        }

        long submittedCount() {
            return submittedCount.get();
        }

        long completedCount() {
            return completedCount.get();
        }

        long discardedCount() {
            return discardedCount.get();
        }

        long rejectedCount() {
            return rejectedCount.get();
        }

        long registeredCount() {
            return registeredCount;
        }

        int pendingCompletedCount() {
            return completed.size();
        }

        int pendingDeferredInstallCount() {
            synchronized (deferredLock) {
                return deferredInstall.size();
            }
        }

        int pendingRetryCount() {
            synchronized (retryLock) {
                return retryQueue.size();
            }
        }

        @Override
        public void close() {
            if (!closed.compareAndSet(false, true)) {
                return;
            }
            long next = generation.incrementAndGet();
            globalScope = retiredScope(next);
            synchronized (this) {
                if (activeReloadScope != null) {
                    activeReloadScope.retire();
                    activeReloadScope = null;
                }
                for (int i = 0; i < sourceScopes.size(); ++i) {
                    sourceScopes.get(i).scope.retire();
                }
                sourceScopes.clear();
            }
            List<Runnable> dropped = executor.shutdownNow();
            if (!dropped.isEmpty()) {
                discardedCount.addAndGet(dropped.size());
            }
            purgeAllRetry();
            purgeAllDeferredInstall();
            purgeAllCompleted();
        }
    }

    /**
     * Governs phase transitions, explicit mid-world submit provenance, and safe internal staging deferral.
     */
    static final class SubmitGovernance {
        private final Supplier<CommandTape> currentTape;
        private final BooleanSupplier inRenderPass;
        private final IntConsumer recordPhase;
        private final Runnable submitBatch;
        private final Runnable drainPrewarms;
        private Phase currentPhase = Phase.PRE_WORLD;
        private boolean deferredStagingFlush;

        SubmitGovernance(
            Supplier<CommandTape> currentTape,
            BooleanSupplier inRenderPass,
            IntConsumer recordPhase,
            Runnable submitBatch,
            Runnable drainPrewarms
        ) {
            this.currentTape = Objects.requireNonNull(currentTape, "currentTape");
            this.inRenderPass = Objects.requireNonNull(inRenderPass, "inRenderPass");
            this.recordPhase = Objects.requireNonNull(recordPhase, "recordPhase");
            this.submitBatch = Objects.requireNonNull(submitBatch, "submitBatch");
            this.drainPrewarms = Objects.requireNonNull(drainPrewarms, "drainPrewarms");
        }

        Phase currentPhase() {
            return currentPhase;
        }

        boolean hasDeferredStagingFlush() {
            return deferredStagingFlush;
        }

        void phase(Phase phase) {
            Objects.requireNonNull(phase, "phase");
            drainPrewarms.run();
            currentPhase = phase;
            recordPhase.accept(phase.ordinal());
            if (phase != Phase.WORLD && deferredStagingFlush && !inRenderPass.getAsBoolean()) {
                deferredStagingFlush = false;
                submitBatch.run();
            }
        }

        boolean requestInternalStagingFlush(String detail) {
            if (inRenderPass.getAsBoolean()) {
                throw new IllegalStateException("Close the render pass before submission");
            }
            if (currentPhase == Phase.WORLD) {
                if (currentTape.get().tryDeferStagingFlush(detail)) {
                    deferredStagingFlush = true;
                    return true;
                }
                currentTape.get().tagPendingMidWorldSubmit(MidWorldSubmitTrigger.BUFFER_STAGING_GROWTH, detail);
            }
            submitBatch.run();
            return false;
        }

        void submitExternalFlush(String detail) {
            if (inRenderPass.getAsBoolean()) {
                throw new IllegalStateException("Close the render pass before submission");
            }
            if (currentPhase == Phase.WORLD) {
                currentTape.get().tagPendingMidWorldSubmit(MidWorldSubmitTrigger.EXTERNAL_FLUSH, detail);
            }
            submitBatch.run();
        }

        void onEncoderSubmit(Runnable rawSubmit) {
            if (inRenderPass.getAsBoolean()) {
                throw new IllegalStateException("Close the render pass before submission");
            }
            deferredStagingFlush = false;
            rawSubmit.run();
            if (currentPhase != Phase.WORLD) {
                drainPrewarms.run();
            }
        }

        void reset() {
            deferredStagingFlush = false;
        }
    }

    private final LucioraGpuDeviceBackend backend;
    private final FrontendGpuDevice frontend;
    private final LucioraPrograms programs;
    private final Path gameDirectory;
    private final List<ExtractionProfile.RegisteredPipeline> registeredPipelines;
    private final ExtractionProfile extractionProfile;
    private final boolean lockedImprovedTransparency;
    private boolean warnedTransparencyChange;
    private PipelineConfigs pipelineConfigs;
    private final Map<String, String> activePipelineConfigs = new HashMap<>();
    private final CanvasPrewarmer canvasPrewarmer = new CanvasPrewarmer();
    private final SubmitGovernance submitGovernance;

    private void submitExternalFlush(String detail) {
        submitGovernance.submitExternalFlush(detail);
    }

    public void reloadPipelineConfigs() throws IOException {
        submitExternalFlush("pipeline config reload");
        PipelineConfigs reloaded = PipelineConfigs.loadStrict(gameDirectory);
        String active = backend.renderer.worldPipeline();
        String json = reloaded.jsonFor(active);
        if (!backend.renderer.tryConfigureWorldRenderer(active, json)) {
            throw new IllegalArgumentException("Active pipeline " + active + " rejected reloaded configuration");
        }
        pipelineConfigs = reloaded;
        activePipelineConfigs.clear();
        activePipelineConfigs.put(active, json);
    }

    public void tryReloadPipelineConfigs() {
        try {
            reloadPipelineConfigs();
        } catch (IOException | JsonParseException | IllegalArgumentException failure) {
            LoggerFactory.getLogger("luciora").warn("Cannot reload config/{}: {}; keeping active configuration", PipelineConfigs.FILE_NAME, failure.getMessage());
        }
    }

    public boolean configureWorldPipeline(String id, String json) {
        return configureWorldPipeline(id, json, false);
    }

    public boolean configureWorldPipeline(String id, String patchJson, boolean merge) {
        submitExternalFlush("pipeline config update");
        String payload = patchJson;
        if (merge) {
            String base = activePipelineConfigs.getOrDefault(id, pipelineConfigs.jsonFor(id));
            try {
                payload = PipelineConfigs.mergeJson(base, patchJson);
            } catch (RuntimeException failure) {
                LoggerFactory.getLogger("luciora").warn("Invalid pipeline JSON patch for {}: {}", id, failure.getMessage());
                return false;
            }
        }
        if (!backend.renderer.tryConfigureWorldRenderer(id, payload)) {
            return false;
        }
        activePipelineConfigs.put(id, payload);
        return true;
    }

    public String activePipelineConfig(String id) {
        return activePipelineConfigs.getOrDefault(id, pipelineConfigs.jsonFor(id));
    }

    public void saveWorldPipelineConfig(String id, String json) throws IOException {
        submitExternalFlush("pipeline config save");
        if (!backend.renderer.tryConfigureWorldRenderer(id, json)) {
            throw new IllegalArgumentException("Pipeline " + id + " rejected configuration");
        }
        pipelineConfigs = PipelineConfigs.savePipeline(gameDirectory, id, json);
        activePipelineConfigs.put(id, pipelineConfigs.jsonFor(id));
    }

    private void applyPipelineConfig(NativeRenderer renderer, String id) {
        String json = pipelineConfigs.jsonFor(id);
        if (renderer.tryConfigureWorldRenderer(id, json)) {
            activePipelineConfigs.put(id, json);
            return;
        }
        LoggerFactory.getLogger("luciora").warn("Pipeline {} rejected config {}; keeping defaults", id, json);
        renderer.configureWorldRenderer(id, "{}");
        activePipelineConfigs.put(id, "{}");
    }

    private final FrontendCommandEncoder encoder;

    record UiLayer(GpuTextureView mirror, GpuTextureView target) {
    }

    static final ScopedValue<UiLayer> UI_LAYER = ScopedValue.newInstance();
    private GpuTextureView uiTarget;
    private NativeBuffer shiftedProjection;
    private final GpuMaterialTable materials = new GpuMaterialTable();

    public void replaceMaterials(List<SurfaceMaterial> entries) {
        if (extractionProfile.materials()) {
            materials.replace(backend.renderer, entries);
        }
    }

    public NativeBuffer materialTable() {
        return extractionProfile.materials() ? materials.get(backend.renderer) : null;
    }

    private float jitterX;
    private float jitterY;

    /**
     * Request a subpixel offset for the next world canvas. A rejected canvas consumes the request unchanged.
     */
    public void jitter(float pixelsX, float pixelsY) {
        if (!(Math.abs(pixelsX) <= 0.5f && Math.abs(pixelsY) <= 0.5f)) {
            throw new IllegalArgumentException("Jitter outside the pixel");
        }
        jitterX = pixelsX;
        jitterY = pixelsY;
    }

    public String worldPipeline() {
        return backend.renderer.worldPipeline();
    }

    public ExtractionProfile extractionProfile() {
        return extractionProfile;
    }

    public List<ExtractionProfile.RegisteredPipeline> registeredWorldPipelines() {
        return registeredPipelines;
    }

    public boolean lockedImprovedTransparency() {
        return lockedImprovedTransparency;
    }

    public boolean shouldWarnTransparencyChange() {
        if (warnedTransparencyChange) {
            return false;
        }
        warnedTransparencyChange = true;
        return true;
    }

    public boolean prewarmShader(RenderPipeline pipeline, ShaderSource source, boolean trusted) {
        boolean zeroBase = trusted && backend() == NativeEnvironment.Backend.D3D12 && WorldScene.supportsZeroBaseTerrain(pipeline, source);
        return programs.prewarm(pipeline, source, trusted, zeroBase);
    }

    public void registerReloadShaderSource(ShaderSource source) {
        canvasPrewarmer.registerReloadSource(source);
    }

    public void onShaderReloadApplied(ShaderSource activeSource) {
        canvasPrewarmer.onReloadApplied(activeSource);
    }

    public void retireShaderSource(ShaderSource source) {
        canvasPrewarmer.retireSource(source);
    }

    public int drainCanvasPrewarms() {
        if (!backend.renderer.linearCanvas()) {
            return 0;
        }
        return canvasPrewarmer.drainCompleted(() -> !backend.renderer.isClosed() && !backend.renderer.isPoisoned());
    }

    public long invalidateCanvasPrewarms() {
        return canvasPrewarmer.bumpGeneration();
    }

    public void canvas(GpuTexture color, GpuTexture depth, GpuBufferSlice projection, float[] matrices, boolean tiled) {
        canvas(color, depth, projection, matrices, tiled, null);
    }

    public void canvas(GpuTexture color, GpuTexture depth, GpuBufferSlice projection, float[] matrices, boolean tiled, float[] outJitterNdc) {
        if (!backend.renderer.linearCanvas() || tiled) {
            jitterX = jitterY = 0;
            if (outJitterNdc != null) {
                outJitterNdc[0] = 0.0F;
                outJitterNdc[1] = 0.0F;
            }
            if (backend.renderer.linearCanvas()) {
                WorldScene.canvas(CanvasPolicy.CanvasVetoReason.TILED_OIT, null, "Tiled OIT", 0);
            } else {
                WorldScene.canvasMode(false);
            }
            return;
        }
        var tape = currentBatch();
        tape.canvas(color, depth, projection);
        float x = jitterX;
        float y = jitterY;
        jitterX = jitterY = 0;
        float ndcX = 2 * x / color.getWidth(0);
        float ndcY = -2 * y / color.getHeight(0);
        if (outJitterNdc != null) {
            outJitterNdc[0] = ndcX;
            outJitterNdc[1] = ndcY;
        }
        if (projection != null && projection.length() == 64 && (x != 0 || y != 0)) {
            if (shiftedProjection == null) {
                shiftedProjection = (NativeBuffer) createBuffer(() -> "Luciora.Jitter", GpuBuffer.USAGE_UNIFORM | GpuBuffer.USAGE_COPY_DST, 64);
            }
            tape.jitter(shiftedProjection, CanvasPolicy.shift(matrices, ndcX, ndcY));
        }
    }

    public void screen(GpuTextureView main, Runnable render) {
        var mirror = main.texture();
        if (!backend.renderer.linearCanvas() || !WorldScene.linearFrame() || mirror.getFormat() != GpuFormat.RGBA8_UNORM || main.baseMipLevel() != 0) {
            render.run();
            return;
        }
        int w = mirror.getWidth(0);
        int h = mirror.getHeight(0);
        if (uiTarget == null || uiTarget.texture().getWidth(0) != w || uiTarget.texture().getHeight(0) != h) {
            releaseUi();
            var image = createTexture("Luciora.UiLayer", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_TEXTURE_BINDING, GpuFormat.RGBA8_UNORM, w, h, 1, 1);
            try {
                uiTarget = createTextureView(image);
            } catch (RuntimeException | Error failure) {
                image.close();
                throw failure;
            }
        }
        ScopedValue.where(UI_LAYER, new UiLayer(main, uiTarget)).run(render);
    }

    private void releaseUi() {
        if (uiTarget != null) {
            var image = uiTarget.texture();
            uiTarget.close();
            image.close();
            uiTarget = null;
        }
    }

    public enum Phase {PRE_WORLD, WORLD, POST_WORLD}

    public void phase(Phase phase) {
        submitGovernance.phase(phase);
    }

    /**
     * Defers an avoidable internal staging flush to the next non-world frame boundary when safe;
     * otherwise submits immediately with BUFFER_STAGING_GROWTH attribution and atomic fallback.
     *
     * @return {@code true} if deferred to the frame boundary, {@code false} if submitted immediately.
     */
    public boolean requestInternalStagingFlush(String detail) {
        return submitGovernance.requestInternalStagingFlush(detail);
    }

    public CommandTape currentBatch() {
        return backend.encoder.tape();
    }

    public LucioraConfig.PresentationLatency presentationLatency() {
        return backend.latency;
    }

    public void setPresentationLatency(LucioraConfig.PresentationLatency latency) {
        backend.renderer.checkOpen();
        try {
            LucioraConfig.savePresentationLatency(gameDirectory, latency);
        } catch (IOException | JsonParseException | IllegalArgumentException failure) {
            LoggerFactory.getLogger("luciora").warn("Cannot save presentation latency; applying it for this session", failure);
        }
        backend.latency = latency;
        if (backend.activeSurface != null) {
            backend.activeSurface.updatePresentationPolicy();
        }
    }

    public int backBufferCount() {
        return backend.backBufferCount;
    }

    public void setBackBufferCount(int count) {
        if (count != 0 && count != 2 && count != 3) {
            throw new IllegalArgumentException("Invalid backBufferCount " + count + " (expected 0, 2, or 3)");
        }
        backend.renderer.checkOpen();
        try {
            LucioraConfig.saveBackBufferCount(gameDirectory, count);
        } catch (IOException | JsonParseException | IllegalArgumentException failure) {
            LoggerFactory.getLogger("luciora").warn("Cannot save back buffer count; applying it for this session", failure);
        }
        if (backend.backBufferCount != count) {
            backend.backBufferCount = count;
            if (backend.activeSurface != null) {
                backend.activeSurface.recreateForPresentationChange();
            }
        }
    }

    public String savedWorldPipeline() {
        return LucioraConfig.savedWorldPipeline();
    }

    public void saveWorldPipeline(String pipelineId) throws IOException {
        LucioraConfig.saveWorldPipeline(gameDirectory, pipelineId);
    }

    public void savePbrFormat(String format) throws IOException {
        LucioraConfig.savePbrFormat(gameDirectory, format);
    }

    public void saveMaterialLut(String mode) throws IOException {
        LucioraConfig.saveMaterialLut(gameDirectory, mode);
    }

    public NativeRenderer nativeRenderer() {
        return backend.renderer;
    }

    public NativeEnvironment.Backend backend() {
        return backend.runtime.backend();
    }

    public LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug) {
        this(runtime, renderer, debug, Path.of("."));
    }

    public LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug, Path gameDirectory) {
        this(runtime, renderer, debug, gameDirectory, LucioraConfig.current(), false);
    }

    LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug, Path gameDirectory, LucioraConfig config) {
        this(runtime, renderer, debug, gameDirectory, config, false);
    }

    LucioraGpuDevice(NativeRuntime runtime, NativeRenderer renderer, boolean debug, Path gameDirectory, LucioraConfig config, boolean improvedTransparency) {
        this.gameDirectory = gameDirectory;
        this.lockedImprovedTransparency = improvedTransparency;
        this.pipelineConfigs = PipelineConfigs.loadOrEmpty(gameDirectory);
        this.registeredPipelines = renderer.listWorldRenderers();
        String requested = config.worldPipeline();
        if (WorldScene.externalTerrainSource()) {
            int exclusiveOnly = Capabilities.RESIDENT_360_SCENE | Capabilities.EXACT_PRIMITIVE_MATERIAL | Capabilities.PURE_VOXEL_AO;
            for (var entry : registeredPipelines) {
                if (entry.id().equals(requested)) {
                    int missing = entry.profile().requiredCapabilities() & exclusiveOnly;
                    if (missing != 0) {
                        LoggerFactory.getLogger("luciora").warn("World pipeline '{}' requires exclusive terrain capabilities (0x{}) unavailable under external terrain ({}); falling back to {}", requested, Integer.toHexString(missing), WorldScene.terrainVetoEvidence(), LucioraConfig.DEFAULT_WORLD_PIPELINE);
                        requested = LucioraConfig.DEFAULT_WORLD_PIPELINE;
                    }
                    break;
                }
            }
        }
        ExtractionProfile locked = renderer.tryLockWorldRenderer(requested);
        if (locked == null) {
            LoggerFactory.getLogger("luciora").warn("World pipeline '{}' is unknown or unsupported on this device; falling back to {}", requested, LucioraConfig.DEFAULT_WORLD_PIPELINE);
            locked = renderer.lockWorldRenderer(LucioraConfig.DEFAULT_WORLD_PIPELINE);
        }
        this.extractionProfile = locked;
        ExtractionProfile.freeze(locked);
        applyPipelineConfig(renderer, locked.pipelineId());
        WorldScene.canvasMode(renderer.linearCanvas());
        programs = new LucioraPrograms(gameDirectory, runtime.environment());
        backend = new LucioraGpuDeviceBackend(runtime, renderer, debug, config);
        frontend = new FrontendGpuDevice(backend, new GpuDebugOptions(0, false, false, false, debug));
        encoder = new FrontendCommandEncoder(null, frontend, backend.encoder) {
            @Override
            public RenderPass createRenderPass(RenderPassDescriptor descriptor) {
                CommandTape.validatePass(descriptor);
                return super.createRenderPass(descriptor);
            }

            @Override
            public void submit() {
                submitGovernance.onEncoderSubmit(super::submit);
            }
        };
        submitGovernance = new SubmitGovernance(
            this::currentBatch,
            encoder::isInRenderPass,
            backend.encoder::phase,
            encoder::submit,
            this::drainCanvasPrewarms
        );
    }

    @Override
    public CommandEncoder createCommandEncoder() {
        return encoder;
    }

    @Override
    public GpuSurface createSurface(long window, BooleanSupplier iconified, boolean dxgi) {
        return backend.createSurface(window, iconified, dxgi);
    }

    public void windowClosing(long window) {
        if (backend.activeSurface != null)
            backend.activeSurface.windowClosing(window);
    }

    public boolean supportsLowLatency() {
        return backend.supportsLowLatency;
    }

    public void paceBeforeInput() {
        paceBeforeInput(0, false);
    }

    public void paceBeforeInput(int fps, boolean throttled) {
        markLatency(NativeRenderer.LatencyMarker.SIMULATION_END);
        if (backend.activeSurface != null)
            backend.activeSurface.paceBeforeInput(fps, throttled);
    }

    public boolean reflexSlept() {
        return backend.activeSurface != null && backend.activeSurface.reflexSlept();
    }

    public void markLatency(NativeRenderer.LatencyMarker marker) {
        backend.renderer.markLatency(marker);
    }

    public void beforeWindowModeChange(long window) {
        if (backend.activeSurface != null)
            backend.activeSurface.windowModeChanging(window);
    }

    public void onWindowSurfaceEvent(long window, int type) {
        if (backend.activeSurface != null)
            backend.activeSurface.onWindowEvent(window, type);
    }

    @Override
    public GpuSampler createSampler(AddressMode u, AddressMode v, FilterMode min, FilterMode mag, int anisotropy, OptionalDouble maxLod) {
        return backend.createSampler(u, v, min, mag, anisotropy, maxLod);
    }

    @Override
    public GpuTexture createTexture(Supplier<String> label, int usage, GpuFormat format, int w, int h, int layers, int mips) {
        return createTexture(label == null ? null : label.get(), usage, format, w, h, layers, mips);
    }

    @Override
    public GpuTexture createTexture(String label, int usage, GpuFormat format, int w, int h, int layers, int mips) {
        return frontend.createTexture(label, usage, format, w, h, layers, mips);
    }

    @Override
    public GpuTextureView createTextureView(GpuTexture texture) {
        return createTextureView(texture, 0, texture.getMipLevels());
    }

    @Override
    public GpuTextureView createTextureView(GpuTexture texture, int base, int count) {
        return backend.createTextureView(texture, base, count);
    }

    public static String registrationStats() {
        return LucioraPipeline.registrationStats();
    }

    public GpuBuffer createFenceRotatedBuffer(int usage, long size, NativeBuffer.WriteSource source) {
        // Validate D3D12 indirect arguments in the CPU shadow without reading a write-combined upload heap.
        if (source == NativeBuffer.WriteSource.MAPPABLE_RING && usage == (GpuBuffer.USAGE_MAP_WRITE | GpuBuffer.USAGE_INDIRECT_PARAMETERS) && backend() == NativeEnvironment.Backend.D3D12 && WorldScene.usesPackedTerrain()) {
            return backend.renderer.createBuffer(usage, size, null, backend.encoder::writeStaging);
        }
        return backend.renderer.createFenceRotatedBuffer(usage, size, backend.encoder::writeStaging, source);
    }

    @Override
    public GpuBuffer createBuffer(Supplier<String> label, int usage, long size) {
        return backend.createBuffer(label, usage, size);
    }

    @Override
    public GpuBuffer createBuffer(Supplier<String> label, int usage, ByteBuffer data) {
        return backend.createBuffer(label, usage, data);
    }

    @Override
    public List<String> getLastDebugMessages() {
        return backend.getLastDebugMessages();
    }

    @Override
    public boolean isDebuggingEnabled() {
        return backend.isDebuggingEnabled();
    }

    @Override
    public DeviceInfo getDeviceInfo() {
        return backend.info;
    }

    @Override
    public GpuQueryPool createTimestampQueryPool(int size) {
        return backend.createTimestampQueryPool(size);
    }

    @Override
    public SpvModule createSpvModule(String name, ByteBuffer source, ShaderType stage, String entryPoint) throws ShaderCompileException {
        return frontend.createSpvModule(name, source, stage, entryPoint);
    }

    @Override
    public CompiledRenderPipeline.Pending compilePipeline(CompiledRenderPipeline.CreateInfo info) {
        return frontend.compilePipeline(info);
    }

    public CompletableFuture<CompiledRenderPipeline.Pending> compilePipeline(RenderPipeline pipeline, RenderPassLayout.Subpass subpass, ShaderSource source, Executor executor) {
        // A foreign terrain registration must revoke elision before asynchronous preparation begins.
        boolean trusted = WorldScene.trusted(pipeline, source);
        boolean zeroBase = trusted && backend() == NativeEnvironment.Backend.D3D12 && WorldScene.supportsZeroBaseTerrain(pipeline, source);
        boolean crumblingOverlay = WorldScene.crumblingOverlay(pipeline, source);
        if (pipeline.getPolygonMode() == PolygonMode.WIREFRAME && !backend.info.features().wireframeFillMode()) {
            LoggerFactory.getLogger("luciora").warn("Wireframe pipeline unavailable on this device: {}", pipeline.getLocation());
            return CompletableFuture.completedFuture(CompiledRenderPipeline.Pending.NULL);
        }
        var prewarmScope = canvasPrewarmer.scopeFor(source);
        return CompletableFuture.supplyAsync(() -> {
            try {
                int pushBytes = pipeline.pushConstantSize();
                if (pushBytes < 0 || pushBytes % 4 != 0 || pushBytes > backend.maxPushBytes)
                    throw new IllegalArgumentException("Unsupported push constant range " + pushBytes);
                var prepared = programs.prepare(pipeline, subpass, source, trusted, false, crumblingOverlay);
                LucioraPipeline.Layout packed = null;
                if (zeroBase) {
                    try {
                        var candidate = programs.prepare(pipeline, subpass, source, trusted, true, false);
                        if (prepared.sameBindings(candidate)) {
                            packed = LucioraPipeline.prepare(backend.renderer, pipeline, subpass, candidate, null);
                        }
                    } catch (RuntimeException failure) {
                        LoggerFactory.getLogger("luciora").warn("Skipping zero-base variant for {}", pipeline.getLocation(), failure);
                    }
                }
                var layout = LucioraPipeline.prepare(backend.renderer, pipeline, subpass, prepared, packed);
                return () -> {
                    backend.renderer.checkOpen();
                    try {
                        var prewarmer = backend.renderer.linearCanvas() ? canvasPrewarmer : null;
                        return LucioraPipeline.register(backend.renderer, pipeline, subpass, layout, prewarmer, prewarmScope, null, null);
                    } catch (RuntimeException failure) {
                        LoggerFactory.getLogger("luciora").error("Cannot register pipeline {}", pipeline.getLocation(), failure);
                        return null;
                    }
                };
            } catch (RuntimeException failure) {
                LoggerFactory.getLogger("luciora").error("Cannot prepare pipeline {}", pipeline.getLocation(), failure);
                return CompiledRenderPipeline.Pending.NULL;
            }
        }, executor);
    }

    @Override
    public void close() {
        submitGovernance.reset();
        canvasPrewarmer.close();
        if (shiftedProjection != null) {
            shiftedProjection.close();
            shiftedProjection = null;
        }
        releaseUi();
        materials.close();
        backend.close();
    }
}
