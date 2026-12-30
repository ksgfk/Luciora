package dev.luciora.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.GpuFence;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.bridge.Capabilities;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.client.SceneResources;
import dev.luciora.client.WorldScene;
import dev.luciora.client.material.PbrAtlases;
import dev.luciora.client.renderpearl.CanvasPolicy.CanvasVetoReason;
import dev.luciora.client.rhi.NativeBuffer;
import dev.luciora.client.rhi.NativeRenderer;
import dev.luciora.client.rhi.NativeTexture;
import dev.luciora.diagnostics.LucioraDiagnostics;
import dev.luciora.diagnostics.LucioraTelemetry;
import dev.luciora.diagnostics.LucioraTelemetry.TapeRecycle;
import it.unimi.dsi.fastutil.objects.ObjectArrayList;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.util.ArrayDeque;
import java.util.Arrays;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.atomic.AtomicLong;
/** One recording batch. Its texture owners survive application close until native replay has imported them. */
public final class CommandTape implements AutoCloseable {
    public record Region(NativeTexture texture, int mip, int layer, int x, int y, int width, int height) {
        private void validate(NativeRenderer renderer) {
            texture.checkRecordingOwner(renderer);
            if (mip < 0 || mip >= texture.mipLevels() || layer < 0 || layer >= texture.arrayLayers() || x < 0 || y < 0 || width <= 0 || height <= 0 || (long)x + width > Math.max(1, texture.width() >> mip) || (long)y + height > Math.max(1, texture.height() >> mip))
                throw new IllegalArgumentException("Invalid texture region");
        }
        private boolean full() {
            return width == Math.max(1, texture.width() >> mip) && height == Math.max(1, texture.height() >> mip);
        }
        private boolean depth() {
            return texture.format().gpu().hasDepthAspect();
        }
        private void write(MemorySegment entry, long offset) {
            entry.set(JAVA_LONG, offset, texture.handle());
            entry.set(JAVA_INT, offset + 8, mip);
            entry.set(JAVA_INT, offset + 12, layer);
            entry.set(JAVA_INT, offset + 16, x);
            entry.set(JAVA_INT, offset + 20, y);
            entry.set(JAVA_INT, offset + 24, width);
            entry.set(JAVA_INT, offset + 28, height);
        }
    }
    static final int MAX_IDLE_ITEMS = 2;
    static final long MAX_DEFERRED_STAGING_UPLOAD_BYTES = 64L << 20;
    private static final long MAX_IDLE_BYTES = 16L << 20;
    private static final int MAX_IDLE_REFERENCES = 4096;
    private static final int MAX_IDLE_ZERO_BASE = 1024;
    private static final int NON_CANVAS_LOG_BURST = 8;

    public enum MidWorldSubmitTrigger {
        BUFFER_STAGING_GROWTH,
        EXPLICIT_READBACK,
        EXTERNAL_FLUSH
    }

    public record MidWorldSubmitRecord(
        MidWorldSubmitTrigger trigger,
        long tapeId,
        boolean managedWorld,
        boolean canvasActive,
        boolean readback,
        boolean fence,
        boolean timestamp,
        int uploadGrowthCount,
        long uploadBytes,
        int commandGrowthCount,
        long commandBytes,
        String detail
    ) {
        public String summary() {
            var out = new StringBuilder(128);
            out.append("mid-world submit trigger=").append(trigger.name())
                .append(" tape=").append(tapeId)
                .append(" managed=").append(managedWorld)
                .append(" readback=").append(readback)
                .append(" fence=").append(fence)
                .append(" uploadGrowth=").append(uploadGrowthCount)
                .append(" uploadBytes=").append(uploadBytes);
            if (detail != null && !detail.isEmpty()) {
                out.append(" detail=").append(detail);
            }
            return out.toString();
        }
    }

    public record MidWorldSubmitStats(long bufferStagingGrowth, long explicitReadback, long externalFlush, long deferredStagingFlushes) {
        public long totalMidWorldSubmits() {
            return bufferStagingGrowth + explicitReadback + externalFlush;
        }
    }

    private static final AtomicLong MID_WORLD_STAGING_GROWTH_COUNT = new AtomicLong();
    private static final AtomicLong MID_WORLD_READBACK_COUNT = new AtomicLong();
    private static final AtomicLong MID_WORLD_EXTERNAL_FLUSH_COUNT = new AtomicLong();
    private static final AtomicLong DEFERRED_STAGING_FLUSH_COUNT = new AtomicLong();
    private static final Object NON_CANVAS_LOG_LOCK = new Object();
    private static MidWorldSubmitTrigger lastLoggedNonCanvasTrigger;
    private static int nonCanvasLogCount;

    public static MidWorldSubmitStats midWorldSubmitStats() {
        return new MidWorldSubmitStats(
            MID_WORLD_STAGING_GROWTH_COUNT.get(),
            MID_WORLD_READBACK_COUNT.get(),
            MID_WORLD_EXTERNAL_FLUSH_COUNT.get(),
            DEFERRED_STAGING_FLUSH_COUNT.get());
    }

    static void resetMidWorldSubmitStats() {
        MID_WORLD_STAGING_GROWTH_COUNT.set(0L);
        MID_WORLD_READBACK_COUNT.set(0L);
        MID_WORLD_EXTERNAL_FLUSH_COUNT.set(0L);
        DEFERRED_STAGING_FLUSH_COUNT.set(0L);
        synchronized (NON_CANVAS_LOG_LOCK) {
            lastLoggedNonCanvasTrigger = null;
            nonCanvasLogCount = 0;
        }
    }

    private static void recordMidWorldSubmitMetric(MidWorldSubmitTrigger trigger) {
        switch (trigger) {
            case BUFFER_STAGING_GROWTH -> MID_WORLD_STAGING_GROWTH_COUNT.incrementAndGet();
            case EXPLICIT_READBACK -> MID_WORLD_READBACK_COUNT.incrementAndGet();
            case EXTERNAL_FLUSH -> MID_WORLD_EXTERNAL_FLUSH_COUNT.incrementAndGet();
        }
    }

    private static void logNonCanvasMidWorldSubmit(MidWorldSubmitRecord record) {
        boolean shouldLog;
        synchronized (NON_CANVAS_LOG_LOCK) {
            shouldLog = nonCanvasLogCount < NON_CANVAS_LOG_BURST || record.trigger() != lastLoggedNonCanvasTrigger;
            if (shouldLog) {
                nonCanvasLogCount++;
                lastLoggedNonCanvasTrigger = record.trigger();
            }
        }
        if (shouldLog) {
            LucioraDiagnostics.info(record.summary());
        }
    }

    private static int capacity(ObjectArrayList<?> list) {
        return list.elements().length;
    }

    static final class Storage implements AutoCloseable {
        static final long INITIAL_COMMANDS = 16 * 1024;
        static final long INITIAL_UPLOADS = 64 * 1024;
        final Stream commands;
        final Stream uploads;
        final Stream instances = new Stream(4096);
        final Stream queryWrites = new Stream(128);

        final ObjectArrayList<NativeTexture> references = new ObjectArrayList<>();
        final ObjectArrayList<NativeBuffer> bufferReferences = new ObjectArrayList<>();
        final ObjectArrayList<LucioraQueryPool> queryReferences = new ObjectArrayList<>();
        final ObjectArrayList<LucioraPipeline> pipelines = new ObjectArrayList<>();
        final ObjectArrayList<NativeBuffer> worldResources = new ObjectArrayList<>();
        final ObjectArrayList<NativeTexture> worldTextures = new ObjectArrayList<>();
        final ZeroBaseDraws zeroBase = new ZeroBaseDraws();
        final ObjectArrayList<Runnable> rollbacks = new ObjectArrayList<>();
        NativeRenderer.BatchCallbacks callbacks = new NativeRenderer.BatchCallbacks();

        Storage() {
            this(INITIAL_COMMANDS, INITIAL_UPLOADS);
        }
        Storage(long initialCommands, long initialUploads) {
            this.commands = new Stream(initialCommands);
            this.uploads = new Stream(initialUploads);
        }
        TapeRecycle recycle(ArrayDeque<Storage> pool) {
            if (pool.size() >= MAX_IDLE_ITEMS) {
                close();
                return TapeRecycle.FULL;
            }
            long bytes = commands.storage.byteSize() + uploads.storage.byteSize() + queryWrites.storage.byteSize() + instances.storage.byteSize();
            if (bytes > MAX_IDLE_BYTES) {
                close();
                return TapeRecycle.BYTES;
            }
            // Count the two retained reference arrays after reset, independent of the peak draw count.
            long slots = (long)capacity(references) + capacity(bufferReferences) + capacity(queryReferences) + capacity(pipelines) + capacity(rollbacks) + Math.min(zeroBase.capacity(), 2 * MAX_IDLE_ZERO_BASE);
            if (slots + callbacks.submitted.size() + callbacks.completed.size() + callbacks.recyclers.size() > MAX_IDLE_REFERENCES) {
                close();
                return TapeRecycle.REFERENCES;
            }
            reset();
            pool.addFirst(this);
            return TapeRecycle.POOLED;
        }
        void reset() {
            commands.reset();
            uploads.reset();
            queryWrites.reset();
            instances.reset();
            references.clear();
            queryReferences.clear();
            bufferReferences.clear();
            pipelines.clear();
            worldResources.clear();
            worldTextures.clear();
            zeroBase.discard(0);
            zeroBase.trim(MAX_IDLE_ZERO_BASE);
            rollbacks.clear();
            callbacks.clear();
        }
        @Override
        public void close() {
            try (commands; uploads; instances; queryWrites) {
            }
        }
    }
    static final class Stream implements AutoCloseable {
        private final long initialCapacity;
        private Arena arena;
        private MemorySegment storage = MemorySegment.NULL;
        private long used;
        private int lowUsageResets;
        private int growthCount;

        Stream(long initialCapacity) {
            this.initialCapacity = initialCapacity;
        }
        long position() {
            return used;
        }
        long capacity() {
            return storage.byteSize();
        }
        int growthCount() {
            return growthCount;
        }
        void truncate(long position) {
            used = position;
        }
        MemorySegment append(long bytes) {
            long at = reserve(bytes);
            return storage.asSlice(at, bytes);
        }
        long reserve(long bytes) {
            if (bytes < 0)
                throw new IllegalArgumentException("Negative stream reservation");
            long size = Math.addExact(used, bytes);
            if (size > storage.byteSize()) {
                boolean grew = storage.byteSize() > 0L || size > initialCapacity;
                long doubled = storage.byteSize() <= Long.MAX_VALUE / 2 ? storage.byteSize() * 2 : Long.MAX_VALUE;
                long capacity = Math.max(size, Math.max(initialCapacity, doubled));
                var nextArena = Arena.ofConfined();
                MemorySegment replacement;
                try {
                    replacement = nextArena.allocate(capacity, 8);
                } catch (Throwable failure) {
                    nextArena.close();
                    throw failure;
                }
                if (used > 0)
                    MemorySegment.copy(storage, 0, replacement, 0, used);
                if (arena != null)
                    arena.close();
                arena = nextArena;
                storage = replacement;
                if (grew) {
                    growthCount++;
                }
            }
            long result = used;
            used = size;
            return result;
        }
        MemorySegment slice(long offset, long bytes) {
            Objects.checkFromIndexSize(offset, bytes, used);
            return storage.asSlice(offset, bytes);
        }
        MemorySegment contents() {
            return used == 0 ? MemorySegment.NULL : storage.asSlice(0, used);
        }
        void reset() {
            if (storage.byteSize() > 2L * 1024 * 1024 && used < storage.byteSize() / 4) {
                if (++lowUsageResets == 120)
                    close();
            } else {
                lowUsageResets = 0;
            }
            used = 0;
            growthCount = 0;
        }
        @Override
        public void close() {
            used = 0;
            lowUsageResets = 0;
            growthCount = 0;
            storage = MemorySegment.NULL;
            if (arena != null) {
                var owned = arena;
                arena = null;
                owned.close();
            }
        }
    }
    private static final AtomicLong NEXT_TAPE_ID = new AtomicLong(1);
    private final long tapeId = NEXT_TAPE_ID.getAndIncrement();
    public long id() {
        return tapeId;
    }
    private final NativeRenderer renderer;
    private final BatchSubmission submission;
    private final ArrayDeque<Storage> freeStorage;
    private Storage storage;
    public void onDiscard(Runnable rollback) {
        checkRecording();
        storage.rollbacks.add(rollback);
    }
    void reserveRecyclers(int additional) {
        checkRecording();
        var recyclers = storage.callbacks.recyclers;
        recyclers.ensureCapacity(Math.addExact(recyclers.size(), additional));
    }
    void recycleAfterBatch(Runnable recycle) {
        checkRecording();
        storage.callbacks.recyclers.add(recycle);
    }
    public void onSubmitted(Runnable callback) {
        checkRecording();
        storage.callbacks.submitted.add(callback);
    }
    private boolean finalized, rasterOpen, tiled;
    private boolean managedWorld;
    private CanvasPolicy canvas;

    public void canvas(GpuTexture color, GpuTexture depth, GpuBufferSlice projection) {
        canvas = new CanvasPolicy(color, depth, projection);
    }

    void jitter(NativeBuffer buffer, float[] shifted) {
        writeBuffer(buffer, 0, MemorySegment.ofArray(shifted));
        canvas.jitter(buffer.handle(), shifted);
    }

    void uniform(GpuBufferSlice slot, MemorySegment entry, long at) {
        if (canvas != null)
            canvas.uniform(slot, entry.address() + at - storage.commands.storage.address());
    }

    void trackCrumblingBuffer(GpuBuffer buffer, long offset, long size) {
        if (canvas != null)
            canvas.trackCrumblingBuffer(buffer, offset, size);
    }

    void trackCrumblingTexture(GpuTexture texture) {
        if (canvas != null)
            canvas.trackCrumblingTexture(texture);
    }
    private int managedLayers;
    private final int[] managedPassGen = {-1, -1, -1, -1};
    private final int[] managedScissor = new int[16];
    private long worldSceneOffset = -1;
    private long worldCoreOffset = -1;
    private long worldResourceOffset = -1;
    private long worldVisibleOffset = -1;
    private int worldVisibleBytes;
    private long worldEnvOffset = -1;
    private int worldEnvBytes;
    private NativeBuffer worldMaterials;
    private NativeRenderer.SurfaceState surface;
    private Runnable presentation;
    private long surfaceCommandOffset = -1;
    private boolean inWorldSegment;
    private boolean recordedReadback;
    private boolean worldReadback;
    private boolean recordedFence;
    private boolean worldFence;
    private boolean recordedTimestamp;
    private boolean worldTimestamp;
    private int worldStartUploadGrowth;
    private long worldStartUploadBytes;
    private int worldStartCommandGrowth;
    private long worldStartCommandBytes;
    private String readbackDetail;
    private MidWorldSubmitTrigger pendingSubmitTrigger;
    private String pendingSubmitDetail;
    private MidWorldSubmitRecord lastMidWorldSubmit;
    private int deferredStagingFlushCount;
    private String lastDeferredStagingDetail;

    static final class WorldContinuation {
        final long epoch;
        final int options;
        final long now;
        final long fade;
        final byte[] coreView;
        final byte[] environment;
        final byte[] visibleIds;
        final long[] resourceIds;
        final NativeBuffer[] resources;
        final NativeTexture[] textures;
        final NativeBuffer materials;
        final int managedLayers;

        WorldContinuation(long epoch, int options, long now, long fade, byte[] coreView, byte[] environment,
                          byte[] visibleIds, long[] resourceIds, NativeBuffer[] resources,
                          NativeTexture[] textures, NativeBuffer materials, int managedLayers) {
            this.epoch = epoch;
            this.options = options;
            this.now = now;
            this.fade = fade;
            this.coreView = coreView;
            this.environment = environment;
            this.visibleIds = visibleIds;
            this.resourceIds = resourceIds;
            this.resources = resources;
            this.textures = textures;
            this.materials = materials;
            this.managedLayers = managedLayers;
        }
    }

    public CommandTape(NativeRenderer renderer) {
        this(renderer, null);
    }
    CommandTape(NativeRenderer renderer, ArrayDeque<Storage> freeStorage) {
        this.renderer = renderer;
        this.freeStorage = freeStorage;
        var pooled = freeStorage == null ? null : freeStorage.pollFirst();
        this.storage = pooled == null ? new Storage() : pooled;
        this.submission = new BatchSubmission(renderer == null ? (sequence, timeoutNs) -> false : renderer::awaitSubmission);
    }
    private void checkRecording() {
        if (finalized)
            throw new IllegalStateException("Command tape already finalized");
    }
    private MemorySegment command(int opcode, int size, Region region) {
        var entry = storage.commands.append(size);
        retain(region.texture);
        entry.set(JAVA_INT, 0, opcode);
        entry.set(JAVA_INT, 4, size);
        region.write(entry, 8);
        return entry;
    }
    void validateAttachment(Region target, boolean depth) {
        checkRecording();
        target.validate(renderer);
        if ((target.texture.flags() & NativeTexture.ATTACHMENT) == 0 || target.depth() != depth)
            throw new IllegalArgumentException("Invalid clear attachment");
    }
    public void clearColor(Region target, float red, float green, float blue, float alpha) {
        if (canvas != null) {
            canvas.hazard(target.texture, "main clear");
            canvas.textureWrite(target.texture, "clearColor");
        }
        validateAttachment(target, false);
        var entry = command(1, 56, target);
        entry.set(JAVA_FLOAT, 40, red);
        entry.set(JAVA_FLOAT, 44, green);
        entry.set(JAVA_FLOAT, 48, blue);
        entry.set(JAVA_FLOAT, 52, alpha);
    }
    public void clearDepth(Region target, float depth) {
        if (canvas != null) {
            canvas.textureWrite(target.texture, "clearDepth");
        }
        validateAttachment(target, true);
        if (!(depth >= 0 && depth <= 1))
            throw new IllegalArgumentException("Invalid depth");
        var entry = command(2, 56, target);
        entry.set(JAVA_FLOAT, 40, depth);
        entry.set(JAVA_FLOAT, 44, 0f);
        entry.set(JAVA_FLOAT, 48, 0f);
        entry.set(JAVA_FLOAT, 52, 0f);
    }
    void clearStencil(Region target, byte value) {
        if (canvas != null) {
            canvas.textureWrite(target.texture, "clearStencil");
        }
        validateAttachment(target, true);
        if (!target.texture.getFormat().hasStencilAspect())
            throw new IllegalArgumentException("Texture has no stencil aspect");
        var entry = command(3, 56, target);
        entry.set(JAVA_FLOAT, 40, Byte.toUnsignedInt(value));
    }

    void viewport(int x, int y, int width, int height) {
        if (!rasterOpen)
            throw new IllegalStateException("Viewport requires an open raster pass");
        if (x < 0 || y < 0 || width <= 0 || height <= 0)
            throw new IllegalArgumentException("Invalid viewport");
        var entry = storage.commands.append(24);
        entry.set(JAVA_INT, 0, 20);
        entry.set(JAVA_INT, 4, 24);
        entry.set(JAVA_INT, 8, x);
        entry.set(JAVA_INT, 12, y);
        entry.set(JAVA_INT, 16, width);
        entry.set(JAVA_INT, 20, height);
    }

    public void uploadTexture(Region target, int pitch, MemorySegment pixels) {
        if (canvas != null) {
            canvas.textureWrite(target.texture, "uploadTexture");
        }
        checkRecording();
        target.validate(renderer);
        if (target.depth())
            throw new UnsupportedOperationException("Depth texture uploads");
        long row = (long)target.width * target.texture.format().bytesPerPixel();
        long size = (long)pitch * (target.height - 1) + row;
        if (pitch < row || pixels.byteSize() < size)
            throw new IllegalArgumentException("Invalid upload row pitch or size");
        long offset = storage.uploads.reserve(size);
        MemorySegment.copy(pixels, 0, storage.uploads.storage, offset, size);
        var entry = command(4, 56, target);
        entry.set(JAVA_INT, 40, pitch);
        entry.set(JAVA_INT, 44, 0);
        entry.set(JAVA_LONG, 48, offset);
    }
    public void copyTexture(Region source, Region destination) {
        if (canvas != null) {
            canvas.hazard(source.texture, "main copy source");
            canvas.hazard(destination.texture, "main copy destination");
            canvas.textureWrite(destination.texture, "copyTexture");
        }
        checkRecording();
        source.validate(renderer);
        destination.validate(renderer);
        if (source.texture.format() != destination.texture.format() || (source.texture.flags() & NativeTexture.READBACK) == 0 || source.width != destination.width || source.height != destination.height)
            throw new IllegalArgumentException("Invalid texture copy");
        if (source.texture.format().gpu().hasStencilAspect() || (source.depth() && !(source.full() && destination.full())))
            throw new UnsupportedOperationException("Partial depth texture copy");
        if (source.texture == destination.texture && source.mip == destination.mip && source.layer == destination.layer && source.x < destination.x + destination.width && destination.x < source.x + source.width && source.y < destination.y + destination.height && destination.y < source.y + source.height)
            throw new IllegalArgumentException("Overlapping texture copy");
        var entry = command(5, 72, source);
        retain(destination.texture);
        destination.write(entry, 40);
    }
    public void blitToSurface(NativeTexture source, int baseMip, NativeRenderer.SurfaceState target) {
        blitToSurface(source, baseMip, target, null);
    }
    void blitToSurface(NativeTexture source, int baseMip, NativeRenderer.SurfaceState target, Runnable presentation) {
        checkRecording();
        Objects.requireNonNull(target);
        source.checkRecordingOwner(renderer);
        if (surfaceCommandOffset >= 0 || baseMip < 0 || baseMip >= source.mipLevels() || source.arrayLayers() != 1 || !source.format().supportsFloatBlit() || (source.flags() & NativeTexture.READBACK) == 0)
            throw new IllegalArgumentException("Invalid surface blit");
        surfaceCommandOffset = storage.commands.position();
        var entry = storage.commands.append(24);
        retain(source);
        entry.set(JAVA_INT, 0, 6);
        entry.set(JAVA_INT, 4, 24);
        entry.set(JAVA_LONG, 8, source.handle());
        entry.set(JAVA_INT, 16, baseMip);
        entry.set(JAVA_INT, 20, 0);
        surface = target;
        this.presentation = presentation;
    }
    void markWindowHidden() {
        checkRecording();
        surface = new NativeRenderer.SurfaceState(0, 0, NativeRenderer.SurfaceState.HIDDEN);
    }
    void cancelWindowBlit() {
        checkRecording();
        if (surface == null)
            return;
        if (surfaceCommandOffset >= 0) {
            storage.commands.storage.set(JAVA_INT, surfaceCommandOffset, 0);
            surfaceCommandOffset = -1;
        }
        surface = null;
        presentation = null;
    }
    static void validatePass(RenderPassDescriptor desc) {
        var area = desc.renderArea();
        if (area.x() < 0 || area.y() < 0 || area.width() <= 0 || area.height() <= 0 || (long)area.x() + area.width() > Integer.MAX_VALUE || (long)area.y() + area.height() > Integer.MAX_VALUE)
            throw new IllegalArgumentException("Invalid render area");
        var attachments = desc.attachments();
        if (attachments.isEmpty() || attachments.size() != desc.layout().attachmentFormats().size())
            throw new IllegalArgumentException("Invalid render pass attachment count");
        for (int i = 0; i < attachments.size(); ++i) {
            var attachment = attachments.get(i);
            var format = desc.layout().attachmentFormats().get(i);
            var image = validateAttachmentView(attachment.textureView(), area, format.hasDepthAspect());
            if (image.getFormat() != format)
                throw new IllegalArgumentException("Render pass attachment format mismatch");
            for (int j = 0; j < i; ++j)
                if (attachments.get(j).textureView().texture() == image)
                    throw new IllegalArgumentException("Duplicate render pass attachment");
            if (format.hasDepthAspect() && attachment.clearValue() != null && !(attachment.clearValue().depth() >= 0 && attachment.clearValue().depth() <= 1))
                throw new IllegalArgumentException("Invalid depth clear value");
        }
    }
    private static NativeTexture validateAttachmentView(GpuTextureView view, RenderPass.RenderArea area, boolean depth) {
        if (view.isClosed() || !(view.texture() instanceof NativeTexture image) || (image.flags() & NativeTexture.ATTACHMENT) == 0 || depth != image.getFormat().hasDepthAspect() || (long)area.x() + area.width() > view.getWidth(0) || (long)area.y() + area.height() > view.getHeight(0))
            throw new IllegalArgumentException("Invalid render pass attachment");
        return image;
    }
    private LucioraGpuDevice.UiLayer ui;
    private long uiAttachment;

    void compositeUi(LucioraGpuDevice.UiLayer layer) {
        checkRecording();
        if (rasterOpen)
            throw new IllegalStateException("The UI pass must be closed before presentation");
        var mirror = (NativeTexture)layer.mirror().texture();
        var ui = (NativeTexture)layer.target().texture();
        retain(mirror);
        retain(ui);
        var entry = storage.commands.append(24);
        entry.set(JAVA_INT, 0, 24);
        entry.set(JAVA_INT, 4, 24);
        entry.set(JAVA_LONG, 8, mirror.viewHandle());
        entry.set(JAVA_LONG, 16, ui.viewHandle());
    }

    private NativeTexture putAttachment(MemorySegment entry, long at, GpuTextureView view, boolean clear) {
        var texture = (NativeTexture)view.texture();
        retain(texture);
        entry.set(JAVA_LONG, at, texture.viewHandle());
        entry.set(JAVA_INT, at + 8, view.baseMipLevel());
        entry.set(JAVA_INT, at + 12, 0);
        entry.set(JAVA_INT, at + 16, clear ? 1 : 0);
        entry.set(JAVA_INT, at + 20, 0);
        return texture;
    }
    private long worldTexture(GpuTexture texture) {
        if (texture == null) {
            return 0;
        }
        var image = (NativeTexture)texture;
        image.checkRecordingOwner(renderer);
        retain(image);
        storage.worldTextures.add(image);
        return image.handle();
    }

    public void world(SceneFrameWriter source, List<GpuBuffer> resources, int depthViews, GpuTexture lightmap, GpuTexture mainDepth, NativeBuffer materials, long now, long fade, boolean rgss, boolean ordered, boolean wireframe, int atlasSamplerFormat, boolean extendedColor, int atlasBaseMip, int atlasMipCount, float atlasMaxLod, int atlasMaxAnisotropy) {
        checkRecording();
        storage.worldResources.clear();
        storage.worldTextures.clear();
        worldMaterials = materials;
        var updates = source.updates();
        var visible = source.visibleIds();
        var removed = source.removedIds();
        var env = source.environmentSegment();
        boolean hasEnv = env.byteSize() > 0;
        // Envelope(40) + CoreView(8 + 368) + ResourceTable(8 + 16*N) + SectionDelta(8 + 16 + aligned(u+v+r)) + optional Environment(8 + 288)
        long corePayload = 368L; // luciora_world_view_desc(260) + pad(4) + WorldFrameContext(104)
        long resPayload = resources.size() * 16L;
        long deltaPayload = 16L + updates.byteSize() + visible.byteSize() + removed.byteSize();
        long deltaAligned = (deltaPayload + 7L) & ~7L;
        long envChunk = hasEnv ? (8L + ((env.byteSize() + 7L) & ~7L)) : 0L;
        int chunkCount = hasEnv ? 4 : 3;
        int size = Math.toIntExact(40L + 8L + corePayload + 8L + resPayload + 8L + deltaAligned + envChunk);
        long startPos = storage.commands.position();
        var entry = storage.commands.append(size);
        entry.set(JAVA_INT, 0, 26);
        entry.set(JAVA_INT, 4, size);
        entry.set(JAVA_LONG, 8, source.epoch());
        // GameRenderer writes the same texture filtering choice into Globals.UseRgss for this frame.
        entry.set(JAVA_INT, 16, depthViews | (rgss ? 256 : 0) | (ordered ? 512 : 0) | (wireframe ? 1024 : 0));
        entry.set(JAVA_INT, 20, chunkCount);
        entry.set(JAVA_LONG, 24, now);
        entry.set(JAVA_LONG, 32, fade);

        long offset = 40;
        // Tag 1: CoreView
        entry.set(JAVA_INT, offset, 1);
        entry.set(JAVA_INT, offset + 4, Math.toIntExact(corePayload));
        offset += 8;
        worldCoreOffset = startPos + offset;
        entry.asSlice(offset, 260).copyFrom(source.worldView());
        if (canvas != null)
            canvas.worldProjection(startPos + offset + 4);
        entry.set(JAVA_INT, offset + 260, 0);
        entry.set(JAVA_LONG, offset + 264, worldTexture(PbrAtlases.blockTexture()));
        entry.set(JAVA_LONG, offset + 272, worldTexture(lightmap));
        entry.set(JAVA_LONG, offset + 280, worldTexture(PbrAtlases.normalTexture()));
        entry.set(JAVA_LONG, offset + 288, worldTexture(PbrAtlases.specularTexture()));
        entry.set(JAVA_LONG, offset + 296, worldTexture(PbrAtlases.lutTexture()));
        entry.set(JAVA_LONG, offset + 304, worldTexture(mainDepth));
        if (materials != null) {
            retain(materials);
            entry.set(JAVA_LONG, offset + 312, materials.handle());
            entry.set(JAVA_INT, offset + 328, Math.toIntExact(materials.size() / GpuMaterialTable.STRIDE));
        } else {
            entry.set(JAVA_LONG, offset + 312, 0L);
            entry.set(JAVA_INT, offset + 328, 0);
        }
        entry.set(JAVA_INT, offset + 320, source.atlases().lutWidth());
        entry.set(JAVA_INT, offset + 324, source.atlases().lutHeight());
        entry.set(JAVA_INT, offset + 332, source.terrainFlags());
        entry.set(JAVA_INT, offset + 336, source.takeoverLevel());
        entry.set(JAVA_INT, offset + 340, atlasSamplerFormat & 63);
        entry.set(JAVA_INT, offset + 344, extendedColor ? 1 : 0);
        entry.set(JAVA_INT, offset + 348, 0);
        entry.set(JAVA_INT, offset + 352, atlasBaseMip);
        entry.set(JAVA_INT, offset + 356, atlasMipCount);
        entry.set(JAVA_FLOAT, offset + 360, atlasMaxLod);
        entry.set(JAVA_INT, offset + 364, Math.max(1, atlasMaxAnisotropy));
        offset += corePayload;

        // Tag 2: ResourceTable
        entry.set(JAVA_INT, offset, 2);
        entry.set(JAVA_INT, offset + 4, Math.toIntExact(resPayload));
        offset += 8;
        worldResourceOffset = startPos + offset;
        for (int i = 0; i < resources.size(); ++i) {
            var buffer = (NativeBuffer)resources.get(i);
            retain(buffer);
            storage.worldResources.add(buffer);
            entry.set(JAVA_LONG, offset, SceneResources.id(buffer));
            entry.set(JAVA_LONG, offset + 8, buffer.handle());
            offset += 16;
        }

        // Tag 3: SectionDelta
        entry.set(JAVA_INT, offset, 3);
        entry.set(JAVA_INT, offset + 4, Math.toIntExact(deltaPayload));
        offset += 8;
        entry.set(JAVA_INT, offset, Math.toIntExact(updates.byteSize()));
        entry.set(JAVA_INT, offset + 4, Math.toIntExact(visible.byteSize()));
        entry.set(JAVA_INT, offset + 8, Math.toIntExact(removed.byteSize()));
        entry.set(JAVA_INT, offset + 12, 0);
        entry.asSlice(offset + 16, updates.byteSize()).copyFrom(updates);
        worldVisibleOffset = startPos + offset + 16 + updates.byteSize();
        worldVisibleBytes = Math.toIntExact(visible.byteSize());
        entry.asSlice(offset + 16 + updates.byteSize(), visible.byteSize()).copyFrom(visible);
        entry.asSlice(offset + 16 + updates.byteSize() + visible.byteSize(), removed.byteSize()).copyFrom(removed);
        if (deltaAligned > deltaPayload) {
            entry.asSlice(offset + deltaPayload, deltaAligned - deltaPayload).fill((byte)0);
        }
        offset += deltaAligned;

        // Tag 4: Environment (optional)
        if (hasEnv) {
            entry.set(JAVA_INT, offset, 4);
            entry.set(JAVA_INT, offset + 4, Math.toIntExact(env.byteSize()));
            offset += 8;
            worldEnvOffset = startPos + offset;
            worldEnvBytes = Math.toIntExact(env.byteSize());
            entry.asSlice(offset, env.byteSize()).copyFrom(env);
        } else {
            worldEnvOffset = -1;
            worldEnvBytes = 0;
        }
        managedWorld = true;
        managedLayers = 0;
        Arrays.fill(managedPassGen, -1);
        worldSceneOffset = startPos;
        enterWorldSegment();
    }

    private void enterWorldSegment() {
        if (!inWorldSegment) {
            inWorldSegment = true;
            worldStartUploadGrowth = storage.uploads.growthCount();
            worldStartUploadBytes = storage.uploads.position();
            worldStartCommandGrowth = storage.commands.growthCount();
            worldStartCommandBytes = storage.commands.position();
            worldReadback = false;
            worldFence = false;
            worldTimestamp = false;
            if (!recordedReadback) {
                readbackDetail = null;
            }
        }
    }

    void markReadback(String detail) {
        boolean firstWorldReadback = inWorldSegment && !worldReadback;
        recordedReadback = true;
        if (inWorldSegment) {
            worldReadback = true;
        }
        if (detail != null && !detail.isEmpty() && (readbackDetail == null || firstWorldReadback)) {
            readbackDetail = detail;
        }
    }

    void tagPendingMidWorldSubmit(MidWorldSubmitTrigger trigger, String detail) {
        checkRecording();
        pendingSubmitTrigger = trigger;
        pendingSubmitDetail = detail;
    }

    boolean canDeferStagingFlush() {
        return !finalized
            && !rasterOpen
            && inWorldSegment
            && !recordedReadback
            && !recordedFence
            && !recordedTimestamp
            && surface == null
            && storage.callbacks.submitted.isEmpty()
            && storage.callbacks.completed.isEmpty()
            && storage.uploads.position() <= MAX_DEFERRED_STAGING_UPLOAD_BYTES;
    }

    boolean tryDeferStagingFlush(String detail) {
        checkRecording();
        if (!canDeferStagingFlush()) {
            return false;
        }
        deferredStagingFlushCount++;
        lastDeferredStagingDetail = detail;
        DEFERRED_STAGING_FLUSH_COUNT.incrementAndGet();
        return true;
    }

    int deferredStagingFlushCount() {
        return deferredStagingFlushCount;
    }

    String lastDeferredStagingDetail() {
        return lastDeferredStagingDetail;
    }

    MidWorldSubmitRecord lastMidWorldSubmit() {
        return lastMidWorldSubmit;
    }

    private static MidWorldSubmitTrigger classifyMidWorldSubmit(MidWorldSubmitTrigger explicitTrigger, boolean readback) {
        if (readback) {
            return MidWorldSubmitTrigger.EXPLICIT_READBACK;
        }
        if (explicitTrigger != null) {
            return explicitTrigger;
        }
        return MidWorldSubmitTrigger.EXTERNAL_FLUSH;
    }

    /**
     * Prepares an open Phase.WORLD tape for a mid-world submit and returns a continuation
     * snapshot so the following tape preserves the managed world scene and layer state.
     */
    WorldContinuation prepareMidWorldSubmit() {
        return prepareMidWorldSubmit(pendingSubmitTrigger, pendingSubmitDetail);
    }

    WorldContinuation prepareMidWorldSubmit(MidWorldSubmitTrigger explicitTrigger, String explicitDetail) {
        checkRecording();
        int uploadGrowth = Math.max(0, storage.uploads.growthCount() - worldStartUploadGrowth);
        long uploadBytes = Math.max(0L, storage.uploads.position() - worldStartUploadBytes);
        int commandGrowth = Math.max(0, storage.commands.growthCount() - worldStartCommandGrowth);
        long commandBytes = Math.max(0L, storage.commands.position() - worldStartCommandBytes);
        boolean readback = worldReadback || recordedReadback;
        boolean fence = worldFence || recordedFence;
        boolean timestamp = worldTimestamp || recordedTimestamp;
        MidWorldSubmitTrigger trigger = classifyMidWorldSubmit(explicitTrigger, readback);
        String detail = explicitDetail != null && !explicitDetail.isEmpty()
            ? explicitDetail
            : (trigger == MidWorldSubmitTrigger.EXPLICIT_READBACK ? readbackDetail : null);
        boolean canvasActive = canvas != null;
        var record = new MidWorldSubmitRecord(
            trigger,
            tapeId,
            managedWorld && worldSceneOffset >= 0L,
            canvasActive,
            readback,
            fence,
            timestamp,
            uploadGrowth,
            uploadBytes,
            commandGrowth,
            commandBytes,
            detail
        );
        lastMidWorldSubmit = record;
        pendingSubmitTrigger = null;
        pendingSubmitDetail = null;
        recordMidWorldSubmitMetric(trigger);
        if (canvas != null) {
            canvas.abort(CanvasVetoReason.MID_WORLD_SUBMIT, record.summary());
            canvas = null;
        } else {
            logNonCanvasMidWorldSubmit(record);
        }
        if (!managedWorld || worldSceneOffset < 0) {
            return null;
        }
        var cmd = storage.commands.storage;
        long epoch = cmd.get(JAVA_LONG, worldSceneOffset + 8);
        int originalOptions = cmd.get(JAVA_INT, worldSceneOffset + 16);
        long now = cmd.get(JAVA_LONG, worldSceneOffset + 24);
        long fade = cmd.get(JAVA_LONG, worldSceneOffset + 32);
        boolean translucentRecorded = recordedLayer(3);
        if (!translucentRecorded && (originalOptions & 512) != 0) {
            cmd.set(JAVA_INT, worldSceneOffset + 16, originalOptions & ~512);
        }
        int nextOptions = translucentRecorded ? (originalOptions & ~512) : originalOptions;
        byte[] coreView = cmd.asSlice(worldCoreOffset, 368L).toArray(JAVA_BYTE);
        byte[] env = worldEnvOffset >= 0 && worldEnvBytes > 0 ? cmd.asSlice(worldEnvOffset, worldEnvBytes).toArray(JAVA_BYTE) : null;
        byte[] visibleIds = worldVisibleBytes > 0 ? cmd.asSlice(worldVisibleOffset, worldVisibleBytes).toArray(JAVA_BYTE) : new byte[0];
        int resCount = storage.worldResources.size();
        long[] resourceIds = new long[resCount];
        NativeBuffer[] resources = new NativeBuffer[resCount];
        for (int i = 0; i < resCount; ++i) {
            resourceIds[i] = cmd.get(JAVA_LONG, worldResourceOffset + i * 16L);
            resources[i] = storage.worldResources.get(i);
        }
        NativeTexture[] textures = new NativeTexture[storage.worldTextures.size()];
        for (int i = 0; i < textures.length; ++i) {
            textures[i] = storage.worldTextures.get(i);
        }
        return new WorldContinuation(epoch, nextOptions, now, fade, coreView, env, visibleIds, resourceIds, resources, textures, worldMaterials, managedLayers);
    }

    /**
     * Re-establishes the active world context on a new tape after a mid-world submit.
     * Prior removals and upserts have already been applied to native VisibleScene.
     */
    void continueWorld(WorldContinuation state) {
        checkRecording();
        storage.worldResources.clear();
        storage.worldTextures.clear();
        worldMaterials = state.materials;
        for (var texture : state.textures) {
            retain(texture);
            storage.worldTextures.add(texture);
        }
        if (state.materials != null) {
            retain(state.materials);
        }
        boolean hasEnv = state.environment != null && state.environment.length > 0;
        long corePayload = 368L;
        long resPayload = state.resources.length * 16L;
        long deltaPayload = 16L + state.visibleIds.length;
        long deltaAligned = (deltaPayload + 7L) & ~7L;
        long envChunk = hasEnv ? (8L + ((state.environment.length + 7L) & ~7L)) : 0L;
        int chunkCount = hasEnv ? 4 : 3;
        int size = Math.toIntExact(40L + 8L + corePayload + 8L + resPayload + 8L + deltaAligned + envChunk);
        long startPos = storage.commands.position();
        var entry = storage.commands.append(size);
        entry.set(JAVA_INT, 0, 26);
        entry.set(JAVA_INT, 4, size);
        entry.set(JAVA_LONG, 8, state.epoch);
        entry.set(JAVA_INT, 16, state.options);
        entry.set(JAVA_INT, 20, chunkCount);
        entry.set(JAVA_LONG, 24, state.now);
        entry.set(JAVA_LONG, 32, state.fade);

        long offset = 40;
        entry.set(JAVA_INT, offset, 1);
        entry.set(JAVA_INT, offset + 4, Math.toIntExact(corePayload));
        offset += 8;
        worldCoreOffset = startPos + offset;
        MemorySegment.copy(state.coreView, 0, entry, JAVA_BYTE, offset, state.coreView.length);
        offset += corePayload;

        entry.set(JAVA_INT, offset, 2);
        entry.set(JAVA_INT, offset + 4, Math.toIntExact(resPayload));
        offset += 8;
        worldResourceOffset = startPos + offset;
        for (int i = 0; i < state.resources.length; ++i) {
            var buffer = state.resources[i];
            retain(buffer);
            storage.worldResources.add(buffer);
            entry.set(JAVA_LONG, offset, state.resourceIds[i]);
            entry.set(JAVA_LONG, offset + 8, buffer.handle());
            offset += 16;
        }

        entry.set(JAVA_INT, offset, 3);
        entry.set(JAVA_INT, offset + 4, Math.toIntExact(deltaPayload));
        offset += 8;
        entry.set(JAVA_INT, offset, 0);
        entry.set(JAVA_INT, offset + 4, state.visibleIds.length);
        entry.set(JAVA_INT, offset + 8, 0);
        entry.set(JAVA_INT, offset + 12, 0);
        worldVisibleOffset = startPos + offset + 16;
        worldVisibleBytes = state.visibleIds.length;
        if (state.visibleIds.length > 0) {
            MemorySegment.copy(state.visibleIds, 0, entry, JAVA_BYTE, offset + 16, state.visibleIds.length);
        }
        if (deltaAligned > deltaPayload) {
            entry.asSlice(offset + deltaPayload, deltaAligned - deltaPayload).fill((byte)0);
        }
        offset += deltaAligned;

        if (hasEnv) {
            entry.set(JAVA_INT, offset, 4);
            entry.set(JAVA_INT, offset + 4, state.environment.length);
            offset += 8;
            worldEnvOffset = startPos + offset;
            worldEnvBytes = state.environment.length;
            MemorySegment.copy(state.environment, 0, entry, JAVA_BYTE, offset, state.environment.length);
        } else {
            worldEnvOffset = -1;
            worldEnvBytes = 0;
        }
        managedWorld = true;
        managedLayers = state.managedLayers;
        Arrays.fill(managedPassGen, -1);
        worldSceneOffset = startPos;
        enterWorldSegment();
    }

    // The native world plan expands the first complete binding set into all visible arenas.
    // Tiled stages and passes outside the scene continue to consume every original command.
    boolean recordedLayer(int layer) {
        return managedWorld && !tiled && (managedLayers & (1 << layer)) != 0;
    }

    boolean recordedLayerDraw(int layer, int passGen, int x, int y, int width, int height) {
        if (!managedWorld || tiled || layer <= 0 || layer > 3 || (managedLayers & (1 << layer)) == 0) {
            return false;
        }
        int base = layer * 4;
        return managedPassGen[layer] == passGen
            && managedScissor[base] == x
            && managedScissor[base + 1] == y
            && managedScissor[base + 2] == width
            && managedScissor[base + 3] == height;
    }

    void recordedTerrain(int layer) {
        if (managedWorld && !tiled) {
            managedLayers |= 1 << layer;
            WorldScene.terrainLayer(layer);
        }
    }

    void recordedTerrain(int layer, int passGen, int x, int y, int width, int height) {
        if (managedWorld && !tiled) {
            managedLayers |= 1 << layer;
            if (layer > 0 && layer <= 3) {
                managedPassGen[layer] = passGen;
                int base = layer * 4;
                managedScissor[base] = x;
                managedScissor[base + 1] = y;
                managedScissor[base + 2] = width;
                managedScissor[base + 3] = height;
            }
            WorldScene.terrainLayer(layer);
        }
    }

    void phase(int phase) {
        checkRecording();
        if (rasterOpen || phase < 0 || phase > 2) {
            throw new IllegalStateException("Invalid scene phase boundary");
        }
        var entry = storage.commands.append(16);
        if (phase == 2 && canvas != null) {
            canvas.finish(storage.commands.contents());
            canvas = null;
        } else if (phase == 0 && canvas != null) {
            canvas.abort("world exited to pre-world");
            canvas = null;
        }
        entry.set(JAVA_INT, 0, 25);
        entry.set(JAVA_INT, 4, 16);
        entry.set(JAVA_INT, 8, phase);
        if (phase == 1) {
            enterWorldSegment();
        } else {
            if (managedWorld && worldSceneOffset >= 0 && !recordedLayer(3) && !WorldScene.terrainAllowElision()) {
                int options = storage.commands.storage.get(JAVA_INT, worldSceneOffset + 16);
                if ((options & 512) != 0) {
                    storage.commands.storage.set(JAVA_INT, worldSceneOffset + 16, options & ~512);
                }
            }
            managedWorld = false;
            inWorldSegment = false;
            pendingSubmitTrigger = null;
            pendingSubmitDetail = null;
            if (!recordedReadback) {
                readbackDetail = null;
            }
            worldSceneOffset = -1;
            worldCoreOffset = -1;
            worldResourceOffset = -1;
            worldVisibleOffset = -1;
            worldVisibleBytes = 0;
            worldEnvOffset = -1;
            worldEnvBytes = 0;
            worldMaterials = null;
        }
        entry.set(JAVA_INT, 12, 0);
    }

    void beginRaster(RenderPassDescriptor desc) {
        ui = null;
        validatePass(desc);
        checkRecording();
        if (rasterOpen)
            throw new IllegalStateException("A render pass is already open");
        for (var a : desc.attachments())
            ((NativeTexture)a.textureView().texture()).checkViewOwner(renderer);
        long layout = renderer.passLayout(desc.layout());
        tiled = layout != 0;
        if (canvas != null)
            canvas.begin(desc, storage.commands.position(), tiled);
        if (!tiled && LucioraGpuDevice.UI_LAYER.isBound()) {
            var layer = LucioraGpuDevice.UI_LAYER.get();
            var colors = desc.layout().subpass(0).colorAttachments();
            if (colors.size() == 1 && colors.getByte(0) >= 0) {
                var a = desc.attachments().get(colors.getByte(0));
                if (a.textureView().texture() == layer.mirror().texture() && a.textureView().baseMipLevel() == 0 && a.load() && a.store() && a.clearValue() == null) {
                    ui = layer;
                    uiAttachment = storage.commands.position() + 32;
                }
            }
        }
        if (tiled)
            writeTiledTarget(desc, layout);
        else
            writeRasterTarget(desc);
        rasterOpen = true;
    }

    long drawCheckpoint() {
        return storage.commands.used;
    }

    void discardDrawGroup(long checkpoint, String pipelineLocation) {
        storage.zeroBase.discard(checkpoint);
        if (canvas != null)
            canvas.discardDrawGroup(pipelineLocation);
        storage.commands.truncate(checkpoint);
    }

    void nextRasterSubpass() {
        checkRecording();
        if (!rasterOpen || !tiled)
            throw new IllegalStateException("No tiled render pass is open");
        var entry = storage.commands.append(8);
        entry.set(JAVA_INT, 0, 22);
        entry.set(JAVA_INT, 4, 8);
    }

    private void writeTiledTarget(RenderPassDescriptor desc, long layout) {
        int size = 32 + 40 * desc.attachments().size();
        var entry = storage.commands.append(size);
        entry.set(JAVA_INT, 0, 21);
        entry.set(JAVA_INT, 4, size);
        entry.set(JAVA_LONG, 8, layout);
        var area = desc.renderArea();
        entry.set(JAVA_INT, 16, area.x());
        entry.set(JAVA_INT, 20, area.y());
        entry.set(JAVA_INT, 24, area.width());
        entry.set(JAVA_INT, 28, area.height());
        for (int i = 0; i < desc.attachments().size(); ++i) {
            var attachment = desc.attachments().get(i);
            var clear = attachment.clearValue();
            int at = 32 + 40 * i;
            putAttachment(entry, at, attachment.textureView(), clear != null);
            entry.set(JAVA_INT, at + 20, (attachment.store() ? 0 : 1) | (attachment.load() || clear != null ? 0 : 2));
            entry.asSlice(at + 24, 16).fill((byte)0);
            if (clear != null) {
                if (desc.layout().attachmentFormats().get(i).hasDepthAspect())
                    entry.set(JAVA_FLOAT, at + 24, clear.depth());
                else {
                    var c = clear.color();
                    entry.set(JAVA_FLOAT, at + 24, c.x());
                    entry.set(JAVA_FLOAT, at + 28, c.y());
                    entry.set(JAVA_FLOAT, at + 32, c.z());
                    entry.set(JAVA_FLOAT, at + 36, c.w());
                }
            }
        }
    }

    private void writeRasterTarget(RenderPassDescriptor desc) {
        var subpass = desc.layout().subpass(0);
        int count = subpass.colorAttachments().size();
        int depthIndex = subpass.depthStencilAttachment();
        int depth = depthIndex < 0 ? 0 : 1;
        int size = 32 + 40 * (count + depth);
        var entry = storage.commands.append(size);
        entry.set(JAVA_INT, 0, 12);
        entry.set(JAVA_INT, 4, size);
        entry.set(JAVA_INT, 8, count);
        entry.set(JAVA_INT, 12, depth);
        var area = desc.renderArea();
        entry.set(JAVA_INT, 16, area.x());
        entry.set(JAVA_INT, 20, area.y());
        entry.set(JAVA_INT, 24, area.width());
        entry.set(JAVA_INT, 28, area.height());
        for (int i = 0; i < count; ++i) {
            int slot = subpass.colorAttachments().getByte(i);
            int at = 32 + 40 * i;
            if (slot < 0) {
                entry.set(JAVA_LONG, at, 0);
                continue;
            }
            var a = desc.attachments().get(slot);
            var clearValue = a.clearValue();
            putAttachment(entry, at, a.textureView(), clearValue != null);
            if (clearValue != null) {
                var c = clearValue.color();
                entry.set(JAVA_FLOAT, at + 24, c.x());
                entry.set(JAVA_FLOAT, at + 28, c.y());
                entry.set(JAVA_FLOAT, at + 32, c.z());
                entry.set(JAVA_FLOAT, at + 36, c.w());
            } else {
                entry.set(JAVA_FLOAT, at + 24, 0f);
                entry.set(JAVA_FLOAT, at + 28, 0f);
                entry.set(JAVA_FLOAT, at + 32, 0f);
                entry.set(JAVA_FLOAT, at + 36, 0f);
            }
        }
        if (depth != 0) {
            var a = desc.attachments().get(depthIndex);
            var clear = a.clearValue();
            int at = 32 + 40 * count;
            putAttachment(entry, at, a.textureView(), clear != null);
            entry.set(JAVA_FLOAT, at + 24, clear == null ? 0f : clear.depth());
            entry.set(JAVA_FLOAT, at + 28, 0f);
            entry.set(JAVA_FLOAT, at + 32, 0f);
            entry.set(JAVA_FLOAT, at + 36, 0f);
        }
    }
    void endRaster() {
        checkRecording();
        if (!rasterOpen)
            throw new IllegalStateException("No render pass is open");
        var entry = storage.commands.append(8);
        entry.set(JAVA_INT, 0, tiled ? 23 : 13);
        entry.set(JAVA_INT, 4, 8);
        tiled = false;
        rasterOpen = false;
        // Inversion and all other destination-dependent blends keep the entire original pass.
        if (ui != null) {
            var attachment = storage.commands.slice(uiAttachment, 40);
            attachment.set(JAVA_LONG, 0, ((NativeTexture)ui.target().texture()).viewHandle());
            attachment.set(JAVA_INT, 16, 1);
            attachment.asSlice(24, 16).fill((byte)0);
            compositeUi(ui);
            ui = null;
        }
    }
    long appendInstances(MemorySegment bytes) {
        long offset = storage.instances.used;
        storage.instances.append(bytes.byteSize()).copyFrom(bytes);
        return offset;
    }

    MemorySegment beginDraw(LucioraPipeline pipeline, boolean instanced, int managedLayer, int kind, int count, int instances, int first, int firstInstance, int baseVertex, int x, int y, int width, int height, int bindings, byte[] push, int pushLength, GpuBufferSlice indirect) {
        return beginDraw(pipeline, instanced, managedLayer, kind, count, instances, first, firstInstance, baseVertex, x, y, width, height, bindings, push, pushLength, indirect, WorldScene.MANAGED);
    }

    MemorySegment beginDraw(LucioraPipeline pipeline, boolean instanced, int managedLayer, int kind, int count, int instances, int first, int firstInstance, int baseVertex, int x, int y, int width, int height, int bindings, byte[] push, int pushLength, GpuBufferSlice indirect, boolean managedWorldMode) {
        checkRecording();
        if (!rasterOpen || pipeline.owner != renderer || pipeline.isClosed())
            throw new IllegalStateException("Invalid draw pipeline");
        if (pushLength < 0 || pushLength > push.length)
            throw new IllegalArgumentException("Invalid push constant length");
        long capOffset = -1;
        if (managedWorldMode || canvas != null) {
            long markStart = storage.commands.position();
            int layer = managedLayer;
            int semanticKind = layer != 0 ? 4 : pipeline.crumblingOverlay ? 5 : instanced ? ("entity".equals(pipeline.instancedMode) ? 1 : 2) : WorldScene.externalTerrain(kind) ? 3 : 0;
            var mark = storage.commands.append(64);
            mark.set(JAVA_INT, 0, 27);
            mark.set(JAVA_INT, 4, 64);
            mark.set(JAVA_INT, 8, managedWorldMode ? WorldScene.drawDomain() : 0);
            mark.set(JAVA_INT, 12, layer != 0 && pipeline.extendedColor ? layer | 4 : layer);
            mark.set(JAVA_INT, 16, pipeline.atlasRoute);
            mark.set(JAVA_INT, 20, pipeline.lightRoute);
            mark.set(JAVA_INT, 24, managedWorldMode ? WorldScene.drawCapabilities(instanced, layer != 0) : Capabilities.DRAW_PASSTHROUGH);
            mark.set(JAVA_INT, 28, semanticKind | (pipeline.alphaMode << 8));
            mark.set(JAVA_INT, 32, pipeline.skyRoute);
            mark.set(JAVA_INT, 36, pipeline.cloudsRoute);
            mark.set(JAVA_INT, 40, pipeline.cloudsDepthRoute);
            mark.set(JAVA_INT, 44, pipeline.waterRoute);
            mark.set(JAVA_FLOAT, 48, pipeline.alphaCutoff);
            mark.set(JAVA_INT, 52, pipeline.overlayRoute);
            mark.set(JAVA_INT, 56, 0);
            mark.set(JAVA_INT, 60, 0);
            capOffset = markStart + 24;
        }
        int size = (Math.addExact(64 + Math.multiplyExact(48, bindings), pushLength) + 7) & ~7;
        if (!pipeline.uiBlend)
            ui = null;
        if (kind == 3 && indirect != null && pipeline.hasZeroBaseVariant()) {
            storage.zeroBase.add(pipeline, indirect, storage.commands.position());
        }
        if (canvas != null)
            canvas.draw(pipeline, storage.commands.position(), capOffset, instanced, managedLayer != 0);
        var entry = storage.commands.append(size);
        retain(pipeline);
        entry.set(JAVA_INT, 0, 14);
        entry.set(JAVA_INT, 4, size);
        entry.set(JAVA_LONG, 8, instanced ? pipeline.instancedHandle : pipeline.handle);
        entry.set(JAVA_INT, 16, kind);
        entry.set(JAVA_INT, 20, count);
        entry.set(JAVA_INT, 24, instances);
        entry.set(JAVA_INT, 28, first);
        entry.set(JAVA_INT, 32, firstInstance);
        entry.set(JAVA_INT, 36, baseVertex);
        entry.set(JAVA_INT, 40, x);
        entry.set(JAVA_INT, 44, y);
        entry.set(JAVA_INT, 48, width);
        entry.set(JAVA_INT, 52, height);
        entry.set(JAVA_INT, 56, bindings);
        entry.set(JAVA_INT, 60, pushLength);
        if (pushLength > 0)
            MemorySegment.copy(push, 0, entry, JAVA_BYTE, 64 + 48L * bindings, pushLength);
        return entry.asSlice(64);
    }
    void validateBuffer(NativeBuffer buffer, long offset, long length, int uses) {
        buffer.checkRange(renderer, offset, length, uses);
    }
    void validateTexture(NativeTexture image, String pipelineLocation) {
        if (ui != null && image == ui.mirror().texture())
            ui = null;
        if (canvas != null)
            canvas.hazard(image, "main texture sampled", pipelineLocation);
        image.checkViewOwner(renderer);
    }
    void retain(NativeTexture image) {
        if (image.lastRetainedTapeId() == tapeId)
            return;
        image.retainRecording();
        image.setLastRetainedTapeId(tapeId);
        storage.references.add(image);
    }
    void retain(NativeBuffer buffer) {
        if (buffer.lastRetainedTapeId() == tapeId)
            return;
        buffer.retainRecording();
        buffer.setLastRetainedTapeId(tapeId);
        storage.bufferReferences.add(buffer);
    }
    private void retain(LucioraPipeline pipeline) {
        if (pipeline.lastRetainedTapeId == tapeId)
            return;
        pipeline.retain();
        pipeline.lastRetainedTapeId = tapeId;
        storage.pipelines.add(pipeline);
    }
    private void retain(LucioraQueryPool pool) {
        if (pool.lastRetainedTapeId == tapeId)
            return;
        pool.retainRecording();
        pool.lastRetainedTapeId = tapeId;
        storage.queryReferences.add(pool);
    }
    public void writeBuffer(NativeBuffer target, long offset, MemorySegment bytes) {
        checkRecording();
        long size = bytes.byteSize();
        target.checkRange(renderer, offset, size, GpuBuffer.USAGE_COPY_DST);
        if (canvas != null) {
            canvas.bufferWrite(target, offset, size, "writeBuffer");
        }
        recordWriteBuffer(target.handle(), target.usage(), offset, bytes);
        retain(target);
    }

    void recordWriteBuffer(long targetHandle, int targetUsage, long offset, MemorySegment bytes) {
        checkRecording();
        long size = bytes.byteSize();
        long upload = storage.uploads.used;
        storage.uploads.append(size).copyFrom(bytes);
        var entry = storage.commands.append(40);
        entry.set(JAVA_INT, 0, 8);
        entry.set(JAVA_INT, 4, 40);
        entry.set(JAVA_LONG, 8, targetHandle);
        entry.set(JAVA_LONG, 16, offset);
        entry.set(JAVA_LONG, 24, size);
        entry.set(JAVA_LONG, 32, upload);
        if ((targetUsage & GpuBuffer.USAGE_MAP_READ) != 0) {
            markReadback("writeBuffer(MAP_READ)");
        }
    }
    public void copyBuffer(NativeBuffer source, long srcOffset, NativeBuffer target, long dstOffset, long size) {
        checkRecording();
        source.checkRange(renderer, srcOffset, size, GpuBuffer.USAGE_COPY_SRC);
        target.checkRange(renderer, dstOffset, size, GpuBuffer.USAGE_COPY_DST);
        if (source == target && srcOffset < dstOffset + size && dstOffset < srcOffset + size)
            throw new IllegalArgumentException("Overlapping buffer copy");
        if (canvas != null) {
            canvas.bufferWrite(target, dstOffset, size, "copyBuffer");
        }
        var entry = storage.commands.append(48);
        entry.set(JAVA_INT, 0, 9);
        entry.set(JAVA_INT, 4, 48);
        entry.set(JAVA_LONG, 8, source.handle());
        entry.set(JAVA_LONG, 16, target.handle());
        entry.set(JAVA_LONG, 24, srcOffset);
        entry.set(JAVA_LONG, 32, dstOffset);
        entry.set(JAVA_LONG, 40, size);
        retain(source);
        retain(target);
        if ((target.usage() & GpuBuffer.USAGE_MAP_READ) != 0) {
            markReadback("copyBuffer(MAP_READ)");
        }
    }
    public void onCompleted(Runnable callback) {
        checkRecording();
        storage.callbacks.completed.add(Objects.requireNonNull(callback));
    }
    public void bufferToTexture(NativeBuffer source, long offset, int sourcePitch, Region destination) {
        transferTextureBuffer(source, offset, sourcePitch, destination, true);
    }
    public void textureToBuffer(Region source, NativeBuffer destination, long offset, Runnable callback) {
        transferTextureBuffer(destination, offset, Math.multiplyExact(source.width, source.texture.format().bytesPerPixel()), source, false);
        if (callback != null)
            onCompleted(callback);
    }
    private void transferTextureBuffer(NativeBuffer buffer, long offset, int pitch, Region image, boolean toImage) {
        checkRecording();
        image.validate(renderer);
        if (image.texture.format().gpu().hasStencilAspect() || (image.depth() && (toImage || !image.full())))
            throw new UnsupportedOperationException("Unsupported depth or stencil buffer transfer");
        if (!toImage && (image.texture.flags() & NativeTexture.READBACK) == 0)
            throw new IllegalArgumentException("Missing copy source usage");
        long row = (long)image.width * image.texture.format().bytesPerPixel();
        if (pitch < row)
            throw new IllegalArgumentException("Invalid texture row pitch");
        long transferSize = (long)pitch * (image.height - 1) + row;
        buffer.checkRange(renderer, offset, transferSize, toImage ? GpuBuffer.USAGE_COPY_SRC : GpuBuffer.USAGE_COPY_DST);
        if (canvas != null) {
            if (toImage) {
                canvas.textureWrite(image.texture, "bufferToTexture");
            } else {
                canvas.bufferWrite(buffer, offset, transferSize, "textureToBuffer");
            }
        }
        recordTextureBufferTransfer(toImage, image.texture.handle(), image.mip, image.layer, image.x, image.y, image.width, image.height, buffer.handle(), buffer.usage(), offset, pitch, image.texture);
        retain(image.texture);
        retain(buffer);
    }

    void recordTextureBufferTransfer(
        boolean toImage,
        long textureHandle,
        int mip,
        int layer,
        int x,
        int y,
        int width,
        int height,
        long bufferHandle,
        int bufferUsage,
        long offset,
        int pitch,
        GpuTexture hazardTexture
    ) {
        if (canvas != null && hazardTexture != null) {
            canvas.hazard(hazardTexture, "main readback or transfer");
        }
        checkRecording();
        var entry = storage.commands.append(64);
        entry.set(JAVA_INT, 0, toImage ? 10 : 11);
        entry.set(JAVA_INT, 4, 64);
        entry.set(JAVA_LONG, 8, textureHandle);
        entry.set(JAVA_INT, 16, mip);
        entry.set(JAVA_INT, 20, layer);
        entry.set(JAVA_INT, 24, x);
        entry.set(JAVA_INT, 28, y);
        entry.set(JAVA_INT, 32, width);
        entry.set(JAVA_INT, 36, height);
        entry.set(JAVA_LONG, 40, bufferHandle);
        entry.set(JAVA_LONG, 48, offset);
        entry.set(JAVA_LONG, 56, pitch);
        if (!toImage && (bufferUsage & GpuBuffer.USAGE_MAP_READ) != 0) {
            markReadback("textureToBuffer(MAP_READ)");
        }
    }
    public void writeTimestamp(LucioraQueryPool pool, int index) {
        checkRecording();
        pool.validateWrite(renderer, index);
        var entry = storage.commands.append(24);
        entry.set(JAVA_INT, 0, 7);
        entry.set(JAVA_INT, 4, 24);
        entry.set(JAVA_LONG, 8, pool.handle());
        entry.set(JAVA_INT, 16, index);
        entry.set(JAVA_INT, 20, 0);
        long queryAt = storage.queryWrites.reserve(16);
        MemorySegment.copy(entry, 8, storage.queryWrites.storage, queryAt, 16);
        retain(pool);
        pool.written(index, submission);
        recordedTimestamp = true;
        if (inWorldSegment) {
            worldTimestamp = true;
        }
    }
    public GpuFence createFence() {
        checkRecording();
        recordedFence = true;
        if (inWorldSegment) {
            worldFence = true;
        }
        return submission.createFence();
    }
    public NativeRenderer.SubmitResult submit() {
        try (var result = enqueue(false)) {
            result.publish();
            return result.snapshot();
        }
    }
    long submitSequence(boolean measure) {
        try (var result = enqueue(measure)) {
            result.publish();
            return result.sequence();
        }
    }
    NativeRenderer.PendingSubmit enqueue(boolean measure) {
        checkRecording();
        if (rasterOpen)
            throw new IllegalStateException("Close the render pass before submission");
        boolean borrow = freeStorage != null;
        NativeRenderer.PendingSubmit result;
        try {
            var commands = storage.commands.contents();
            if (!storage.zeroBase.isEmpty()) {
                storage.zeroBase.apply(commands);
            }
            result = renderer.enqueueFrame(commands, storage.uploads.contents(), storage.instances.contents(), surface, measure, borrow, storage.queryWrites.contents());
        } catch (RuntimeException | Error failure) {
            close();
            throw failure;
        }
        try {
            if (result.sequence() > 0) {
                finalized = true;
                submission.enqueued(result.sequence());
                storage.rollbacks.clear();
                storage.callbacks = renderer.trackBatch(result.sequence(), storage.callbacks, this::release, submission::failed);
                if (!borrow) {
                    if (freeStorage == null)
                        storage.close();
                }
                var present = presentation;
                presentation = null;
                surface = null;
                if (present != null)
                    present.run();
            } else
                close();
            return result;
        } catch (RuntimeException | Error failure) {
            result.close();
            throw failure;
        }
    }
    private void release() {
        finalized = true;
        var owned = storage;
        presentation = null;
        surface = null;
        for (int i = 0; i < owned.references.size(); ++i)
            owned.references.get(i).releaseRecording();
        for (int i = 0; i < owned.queryReferences.size(); ++i)
            owned.queryReferences.get(i).releaseRecording();
        for (int i = 0; i < owned.bufferReferences.size(); ++i)
            owned.bufferReferences.get(i).releaseRecording();
        for (int i = 0; i < owned.pipelines.size(); ++i)
            owned.pipelines.get(i).release();
        try {
            for (int i = 0; i < owned.callbacks.recyclers.size(); ++i)
                owned.callbacks.recyclers.get(i).run();
        } finally {
            storage = null;
            if (freeStorage == null)
                owned.close();
            else {
                var result = owned.recycle(freeStorage);
                var listener = LucioraTelemetry.listener();
                if (listener != null)
                    listener.onTapeRecycle(result);
            }
        }
    }
    @Override
    public void close() {
        if (!finalized) {
            finalized = true;
            submission.failed();
            try {
                for (int i = storage.rollbacks.size() - 1; i >= 0; --i)
                    storage.rollbacks.get(i).run();
            } finally {
                release();
            }
        }
    }
}
