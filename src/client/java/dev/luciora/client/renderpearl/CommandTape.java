package dev.luciora.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.GpuFence;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.luciora.bridge.NativeBuffer;
import dev.luciora.bridge.NativeFrameBuffer;
import dev.luciora.bridge.NativeMaterial;
import dev.luciora.bridge.NativeRenderer;
import dev.luciora.bridge.NativeTexture;
import dev.luciora.diagnostics.TerrainFrameEvent;
import it.unimi.dsi.fastutil.objects.ObjectArrayList;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.HashSet;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.atomic.AtomicLong;
/** One recording batch. Its texture owners survive application close until native replay has imported them. */
public final class CommandTape implements AutoCloseable {
    public record Region(NativeTexture texture, int mip, int layer, int x, int y, int width, int height) {
        private void validate(NativeRenderer renderer) {
            texture.checkRecordingOwner(renderer);
            if (mip < 0 || mip >= texture.mipLevels() || layer < 0 || layer >= texture.arrayLayers() || x < 0 || y < 0 ||
                width <= 0 || height <= 0 || (long)x + width > Math.max(1, texture.width() >> mip) ||
                (long)y + height > Math.max(1, texture.height() >> mip))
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
    private static final long MAX_IDLE_BYTES = 16L << 20;
    private static final int MAX_IDLE_REFERENCES = 4096;

    private static int capacity(ObjectArrayList<?> list) {
        return list.elements().length;
    }

    static final class Storage implements AutoCloseable {
        static final long INITIAL_COMMANDS = 16 * 1024;
        static final long INITIAL_UPLOADS = 64 * 1024;
        final Stream commands;
        final Stream uploads;
        final Stream instanceUploads;
        final WorldFrameRecording worlds = new WorldFrameRecording();
        final Stream viewTable = new Stream(2L * NativeFrameBuffer.BYTE_SIZE);
        final Stream queryWrites = new Stream(128);

        final ObjectArrayList<NativeTexture> references = new ObjectArrayList<>();
        final ObjectArrayList<NativeMaterial> materials = new ObjectArrayList<>();
        final ObjectArrayList<NativeBuffer> bufferReferences = new ObjectArrayList<>();
        final ObjectArrayList<LucioraQueryPool> queryReferences = new ObjectArrayList<>();
        final ObjectArrayList<LucioraPipeline> pipelines = new ObjectArrayList<>();
        final ObjectArrayList<Object> modelReferences = new ObjectArrayList<>();
        final ObjectArrayList<NativeFrameBuffer> viewStorage = new ObjectArrayList<>(), acquiredViews = new ObjectArrayList<>();
        final ObjectArrayList<Runnable> rollbacks = new ObjectArrayList<>();
        NativeRenderer.BatchCallbacks callbacks = new NativeRenderer.BatchCallbacks();

        Storage() {
            this(INITIAL_COMMANDS, INITIAL_UPLOADS);
        }
        Storage(long initialCommands, long initialUploads) {
            this.commands = new Stream(initialCommands);
            this.uploads = new Stream(initialUploads);
            this.instanceUploads = new Stream(initialUploads);
        }
        boolean fitsIdlePool() {
            long bytes = commands.storage.byteSize() + uploads.storage.byteSize() + instanceUploads.storage.byteSize() + queryWrites.storage.byteSize() + worlds.byteCapacity() + viewTable.capacity();
            long slots = (long)capacity(references) + capacity(materials) + capacity(bufferReferences) + capacity(queryReferences) + capacity(pipelines) + capacity(modelReferences) + capacity(viewStorage) + capacity(acquiredViews) + capacity(rollbacks);
            return bytes <= MAX_IDLE_BYTES && slots + callbacks.submitted.size() + callbacks.completed.size() + callbacks.recyclers.size() <= MAX_IDLE_REFERENCES;
        }
        void reset() {
            commands.reset();
            uploads.reset();
            instanceUploads.reset();
            viewTable.reset();
            queryWrites.reset();
            worlds.reset();
            references.clear();
            materials.clear();
            queryReferences.clear();
            bufferReferences.clear();
            pipelines.clear();
            modelReferences.clear();
            rollbacks.clear();
            callbacks.clear();
        }
        @Override
        public void close() {
            try (commands; uploads; instanceUploads; viewTable; queryWrites; worlds) {
            }
        }
    }
    static final class Stream implements AutoCloseable {
        private final long initialCapacity;
        private Arena arena;
        private MemorySegment storage = MemorySegment.NULL;
        private long used;
        private int lowUsageResets;

        Stream(long initialCapacity) {
            this.initialCapacity = initialCapacity;
        }
        long position() {
            return used;
        }
        long capacity() {
            return storage.byteSize();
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
        }
        @Override
        public void close() {
            used = 0;
            lowUsageResets = 0;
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
    private boolean externalView;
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
    static final class ViewPool implements AutoCloseable {
        final ArrayDeque<NativeFrameBuffer> terrain = new ArrayDeque<>(MAX_IDLE_ITEMS), external = new ArrayDeque<>(MAX_IDLE_ITEMS);
        @Override
        public void close() {
            terrain.forEach(NativeFrameBuffer::close);
            external.forEach(NativeFrameBuffer::close);
            terrain.clear();
            external.clear();
        }
    }
    private final ViewPool freeViews;
    public void retainModel(Object part) {
        checkRecording();
        storage.modelReferences.add(part);
    }
    public void retainModels(Object[] owners, int[] ownerIndices, int count) {
        checkRecording();
        var models = storage.modelReferences;
        int required = Math.addExact(models.size(), count);
        int current = capacity(models);
        if (required > current)
            models.ensureCapacity(Math.max(required, current + (current >>> 1)));
        for (int i = 0; i < count; i++)
            models.add(owners[ownerIndices[i]]);
    }
    private boolean finalized, rasterOpen, worldStage, tiled;
    private TerrainFrameEvent terrainEvent;

    public TerrainFrameEvent measureTerrain() {
        if (terrainEvent == null)
            terrainEvent = TerrainFrameEvent.start();
        return terrainEvent;
    }
    private NativeRenderer.SurfaceState surface;
    private Runnable presentation;
    private long surfaceCommandOffset = -1;

    public CommandTape(NativeRenderer renderer) {
        this(renderer, null, null);
    }
    CommandTape(NativeRenderer renderer, ViewPool freeViews, ArrayDeque<Storage> freeStorage) {
        this.renderer = renderer;
        this.freeViews = freeViews;
        this.freeStorage = freeStorage;
        var pooled = freeStorage == null ? null : freeStorage.pollFirst();
        this.storage = pooled == null ? new Storage() : pooled;
        this.submission = new BatchSubmission(renderer::awaitSubmission);
    }
    private void checkRecording() {
        if (finalized)
            throw new IllegalStateException("Command tape already finalized");
    }
    private void checkOutsideWorldDraws() {
        checkRecording();
        if (collectingWorldDraws())
            throw new IllegalStateException("Finish world draw collection before recording this operation");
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
        checkOutsideWorldDraws();
        target.validate(renderer);
        if ((target.texture.flags() & NativeTexture.ATTACHMENT) == 0 || target.depth() != depth)
            throw new IllegalArgumentException("Invalid clear attachment");
    }
    public void clearColor(Region target, float red, float green, float blue, float alpha) {
        validateAttachment(target, false);
        var entry = command(1, 56, target);
        entry.set(JAVA_FLOAT, 40, red);
        entry.set(JAVA_FLOAT, 44, green);
        entry.set(JAVA_FLOAT, 48, blue);
        entry.set(JAVA_FLOAT, 52, alpha);
    }
    private long lastWorldEnd = -1;
    private long handClearEnd = -1;
    private NativeTexture handDepth;

    public void clearDepth(Region target, float depth) {
        validateAttachment(target, true);
        if (!(depth >= 0 && depth <= 1))
            throw new IllegalArgumentException("Invalid depth");
        boolean adjacentClear = storage.commands.position() == lastWorldEnd && depth == 0 &&
            target.x == 0 && target.y == 0 && target.mip == 0 && target.layer == 0 &&
            target.width == target.texture.getWidth(0) && target.height == target.texture.getHeight(0);
        var entry = command(2, 56, target);
        if (adjacentClear) {
            handDepth = target.texture;
            handClearEnd = storage.commands.position();
        }
        entry.set(JAVA_FLOAT, 40, depth);
        entry.set(JAVA_FLOAT, 44, 0f);
        entry.set(JAVA_FLOAT, 48, 0f);
        entry.set(JAVA_FLOAT, 52, 0f);
    }
    void clearStencil(Region target, byte value) {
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
        if (worldStage) {
            storage.worlds.viewport(x, y, width, height);
            return;
        }
        var entry = storage.commands.append(24);
        entry.set(JAVA_INT, 0, 20);
        entry.set(JAVA_INT, 4, 24);
        entry.set(JAVA_INT, 8, x);
        entry.set(JAVA_INT, 12, y);
        entry.set(JAVA_INT, 16, width);
        entry.set(JAVA_INT, 20, height);
    }

    public void uploadTexture(Region target, int pitch, MemorySegment pixels) {
        checkOutsideWorldDraws();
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
        checkOutsideWorldDraws();
        source.validate(renderer);
        destination.validate(renderer);
        if (source.texture.format() != destination.texture.format() || (source.texture.flags() & NativeTexture.READBACK) == 0 ||
            source.width != destination.width || source.height != destination.height)
            throw new IllegalArgumentException("Invalid texture copy");
        if (source.texture.format().gpu().hasStencilAspect() || (source.depth() && !(source.full() && destination.full())))
            throw new UnsupportedOperationException("Partial depth texture copy");
        if (source.texture == destination.texture && source.mip == destination.mip && source.layer == destination.layer &&
            source.x < destination.x + destination.width && destination.x < source.x + source.width &&
            source.y < destination.y + destination.height && destination.y < source.y + source.height)
            throw new IllegalArgumentException("Overlapping texture copy");
        var entry = command(5, 72, source);
        retain(destination.texture);
        destination.write(entry, 40);
    }
    public record BlitTexture(String name, NativeTexture texture) {}
    public record BlitConstants(String name, byte[] bytes) {}

    /** Draws a mounted fullscreen material into mip zero. Each constant block is copied at recording time. */
    public void blitMaterial(NativeTexture destination, String shader, String lightMode, long keywordMask, String variant,
                             List<BlitTexture> textures, List<BlitConstants> constants) {
        writeMaterialBlit(destination, blitName(shader), null, lightMode, keywordMask, variant, textures, constants);
    }

    public void blitMaterial(NativeTexture destination, NativeMaterial material, String lightMode, long keywordMask, String variant,
                             List<BlitTexture> textures, List<BlitConstants> constants) {
        writeMaterialBlit(destination, null, Objects.requireNonNull(material), lightMode, keywordMask, variant, textures, constants);
    }

    private void writeMaterialBlit(NativeTexture destination, byte[] shader, NativeMaterial material, String lightMode, long keywordMask, String variant,
                                   List<BlitTexture> textures, List<BlitConstants> constants) {
        checkRecording();
        long handle = material == null ? 0 : material.recordingHandle(renderer);
        destination.checkRecordingOwner(renderer);
        if (rasterOpen || destination.arrayLayers() != 1 || (destination.flags() & NativeTexture.ATTACHMENT) == 0 ||
            !destination.format().supportsFloatBlit())
            throw new IllegalArgumentException("Invalid fullscreen material destination");
        int count = Math.addExact(textures.size(), constants.size());
        byte[][] names = new byte[Math.addExact(2, count)][];
        names[0] = blitName(lightMode);
        names[1] = blitName(variant);
        var inputs = new HashSet<String>();
        long size = 32L + (shader == null ? 8L : 4L + shader.length) + 8L * textures.size() + 4L * constants.size();
        int next = 2;
        for (var input : textures) {
            var texture = input.texture();
            texture.checkRecordingOwner(renderer);
            if (texture == destination || texture.arrayLayers() != 1 || texture.format().gpu().hasDepthAspect() || !inputs.add(input.name()))
                throw new IllegalArgumentException("Invalid fullscreen texture " + input.name());
            names[next++] = blitName(input.name());
        }
        for (var input : constants) {
            if (input.bytes().length == 0 || input.bytes().length > 65536 || !inputs.add(input.name()))
                throw new IllegalArgumentException("Invalid fullscreen constant block " + input.name());
            names[next++] = blitName(input.name());
            size += input.bytes().length;
        }
        for (var name : names)
            size += 4L + name.length;
        int aligned = Math.toIntExact((size + 7) & ~7L);
        var wire = storage.commands.append(aligned).asByteBuffer().order(ByteOrder.LITTLE_ENDIAN);
        retain(destination);
        wire.putInt(material == null ? 17 : 18).putInt(aligned).putLong(destination.handle()).putLong(keywordMask).putInt(textures.size()).putInt(constants.size());
        if (material != null) {
            if (material.retainRecording(tapeId))
                storage.materials.add(material);
            wire.putLong(handle);
        } else {
            wire.putInt(shader.length).put(shader);
        }
        for (int i = 0; i < 2; ++i)
            wire.putInt(names[i].length).put(names[i]);
        next = 2;
        for (var input : textures) {
            retain(input.texture());
            byte[] name = names[next++];
            wire.putInt(name.length).put(name).putLong(input.texture().handle());
        }
        for (var input : constants) {
            byte[] name = names[next++];
            wire.putInt(name.length).put(name).putInt(input.bytes().length).put(input.bytes());
        }
        while (wire.hasRemaining())
            wire.put((byte)0);
    }

    private static byte[] blitName(String name) {
        if (name.isEmpty() || name.indexOf('\0') >= 0)
            throw new IllegalArgumentException("Invalid fullscreen material name");
        return name.getBytes(StandardCharsets.UTF_8);
    }

    public void blitToSurface(NativeTexture source, int baseMip, NativeRenderer.SurfaceState target) {
        blitToSurface(source, baseMip, target, null);
    }
    void blitToSurface(NativeTexture source, int baseMip, NativeRenderer.SurfaceState target, Runnable presentation) {
        checkOutsideWorldDraws();
        Objects.requireNonNull(target);
        source.checkRecordingOwner(renderer);
        if (surfaceCommandOffset >= 0 || baseMip < 0 || baseMip >= source.mipLevels() || source.arrayLayers() != 1 ||
            !source.format().supportsFloatBlit() || (source.flags() & NativeTexture.READBACK) == 0)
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
        if (area.x() < 0 || area.y() < 0 || area.width() <= 0 || area.height() <= 0 ||
            (long)area.x() + area.width() > Integer.MAX_VALUE || (long)area.y() + area.height() > Integer.MAX_VALUE)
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
            if (format.hasDepthAspect() && attachment.clearValue() != null &&
                !(attachment.clearValue().depth() >= 0 && attachment.clearValue().depth() <= 1))
                throw new IllegalArgumentException("Invalid depth clear value");
        }
    }
    private static NativeTexture validateAttachmentView(GpuTextureView view,
                                                        RenderPass.RenderArea area, boolean depth) {
        if (view.isClosed() || !(view.texture() instanceof NativeTexture image) ||
            (image.flags() & NativeTexture.ATTACHMENT) == 0 || depth != image.getFormat().hasDepthAspect() ||
            (long)area.x() + area.width() > view.getWidth(0) || (long)area.y() + area.height() > view.getHeight(0))
            throw new IllegalArgumentException("Invalid render pass attachment");
        return image;
    }
    private NativeTexture uiReference;

    NativeTexture uiReference() {
        return uiReference;
    }

    void compositeUi(LucioraGpuDevice.UiLayer layer) {
        checkOutsideWorldDraws();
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
        var layer = LucioraGpuDevice.UI_LAYER.isBound() ? LucioraGpuDevice.UI_LAYER.get() : null;
        if (layer != null && view.texture() == layer.mirror().texture() && view.baseMipLevel() == 0) {
            uiReference = (NativeTexture)view.texture();
            view = layer.target();
        }
        var texture = (NativeTexture)view.texture();
        retain(texture);
        entry.set(JAVA_LONG, at, texture.viewHandle());
        entry.set(JAVA_INT, at + 8, view.baseMipLevel());
        entry.set(JAVA_INT, at + 12, 0);
        entry.set(JAVA_INT, at + 16, clear ? 1 : 0);
        entry.set(JAVA_INT, at + 20, 0);
        return texture;
    }
    void beginRaster(RenderPassDescriptor desc) {
        uiReference = null;
        validatePass(desc);
        checkRecording();
        if (rasterOpen)
            throw new IllegalStateException("A render pass is already open");
        for (var a : desc.attachments())
            ((NativeTexture)a.textureView().texture()).checkViewOwner(renderer);
        long layout = renderer.passLayout(desc.layout());
        tiled = layout != 0;
        if (tiled)
            writeTiledTarget(desc, layout);
        else
            writeRasterTarget(desc);
        rasterOpen = true;
    }

    void beginWorldNode(RenderPassDescriptor main, GpuTextureView outline, WorldFrameData view, int flags) {
        checkRecording();
        if (rasterOpen || recordingWorldNode())
            throw new IllegalStateException("A pass is already open");
        try {
            storage.worlds.begin(this, main, outline, view, flags);
        } catch (RuntimeException | Error failure) {
            storage.worlds.cancel();
            throw failure;
        }
    }

    void cancelWorldNode() {
        storage.worlds.cancel();
        worldStage = false;
        rasterOpen = false;
    }

    void finishWorldNode() {
        if (!storage.worlds.active() || rasterOpen)
            throw new IllegalStateException("World node has an unfinished stage");
        var entry = storage.commands.append(16);
        entry.set(JAVA_INT, 0, 19);
        entry.set(JAVA_INT, 4, 16);
        entry.set(JAVA_INT, 8, storage.worlds.finish());
        entry.set(JAVA_INT, 12, 0);
        lastWorldEnd = storage.commands.position();
    }

    void beginViewModel(RenderPassDescriptor main) {
        checkRecording();
        if (rasterOpen || recordingWorldNode())
            throw new IllegalStateException("Cannot nest view model passes");
        var depthIndex = main.layout().subpass(0).depthStencilAttachment();
        var depth = depthIndex < 0 ? null : main.attachments().get(depthIndex).textureView();
        boolean adjacentClear = handClearEnd == storage.commands.position() && depth != null &&
            depth.texture() == handDepth && depth.baseMipLevel() == 0;
        if (storage.worlds.beginViewModel(this, main, LucioraGpuDevice.VIEW_MODEL_PROJECTION.get(),
                                         adjacentClear || lastWorldEnd == storage.commands.position())) {
            // Replace the previous ExecuteWorld and the matching hand depth clear with one extended node.
            storage.commands.truncate(lastWorldEnd - 16);
        }
        handClearEnd = -1;
        handDepth = null;
        beginWorldNodeStage();
        setWorldQueue(WorldFrameData.VIEW_MODEL_QUEUE);
    }

    boolean recordingWorldNode() {
        return storage.worlds.active();
    }

    void beginWorldNodeStage() {
        uiReference = null;
        if (rasterOpen || !recordingWorldNode())
            throw new IllegalStateException("World collector cannot open a stage");
        storage.worlds.beginStage();
        worldStage = true;
        rasterOpen = true;
    }

    void finishWorldNodeStage() {
        if (!rasterOpen || !recordingWorldNode())
            throw new IllegalStateException("World collector has no open stage");
        worldStage = false;
        rasterOpen = false;
    }

    void setWorldQueue(int queue) {
        if (!collectingWorldDraws())
            throw new IllegalStateException("World draw collection is closed");
        storage.worlds.queue(queue);
    }

    boolean collectingWorldDraws() {
        return worldStage;
    }

    long drawCheckpoint() {
        if (worldStage)
            storage.worlds.checkpoint();
        return storage.commands.used;
    }

    void discardDrawGroup(long checkpoint) {
        if (worldStage)
            storage.worlds.rollback();
        storage.commands.used = checkpoint;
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
    }
    public record TerrainView(CommandTape batch, int id) {}
    public NativeFrameBuffer acquireViewStorage() {
        return acquireViewStorage(false);
    }
    public NativeFrameBuffer acquireViewStorage(boolean pooledTerrain) {
        checkRecording();
        NativeFrameBuffer storage = null;
        if (freeViews != null) {
            var pool = pooledTerrain ? freeViews.terrain : freeViews.external;
            do {
                storage = pool.pollFirst();
            } while (storage != null && storage.isClosed());
        }
        if (storage == null)
            storage = new NativeFrameBuffer(pooledTerrain);
        this.storage.acquiredViews.add(storage);
        return storage;
    }
    public int viewCount() {
        return storage == null ? 0 : Math.toIntExact(storage.viewTable.position() / NativeFrameBuffer.BYTE_SIZE);
    }
    public TerrainView addView(NativeFrameBuffer storage, MemorySegment parameters) {
        checkRecording();
        var header = parameters.asSlice(0, NativeFrameBuffer.BYTE_SIZE);
        var view = new TerrainView(this, viewCount());
        this.storage.viewTable.append(NativeFrameBuffer.BYTE_SIZE).copyFrom(header);
        externalView = true;
        retainViewStorage(storage);
        return view;
    }
    public TerrainView addPooledView(NativeFrameBuffer storage, NativeRenderer.Frame frame) {
        checkRecording();
        if (!storage.isTerrainStorage() || !this.storage.acquiredViews.contains(storage))
            throw new IllegalArgumentException("View storage belongs to another tape");
        var table = this.storage.viewTable;
        var view = new TerrainView(this, viewCount());
        long start = table.position();
        try {
            storage.writeDescriptor(frame, table.append(NativeFrameBuffer.BYTE_SIZE));
        } catch (RuntimeException | Error failure) {
            table.truncate(start);
            throw failure;
        }
        retainViewStorage(storage);
        return view;
    }
    private void retainViewStorage(NativeFrameBuffer view) {
        storage.viewStorage.add(view);
        storage.acquiredViews.remove(view);
    }
    MemorySegment terrain(TerrainView view, int stage, int scissorX, int scissorY, int scissorW, int scissorH,
                          TextureViewAndSampler atlas, TextureViewAndSampler light, LucioraPipeline compat, byte[] push, int pushBytes) {
        checkRecording();
        if (!rasterOpen || view.batch() != this || view.id() < 0 || view.id() >= viewCount())
            throw new IllegalStateException("Terrain view belongs to another batch");
        for (int i = 0; i < 2; ++i) {
            var pair = i == 0 ? atlas : light;
            if (pair.view().isClosed() || pair.sampler().isClosed() || !(pair.view().texture() instanceof NativeTexture image))
                throw new IllegalArgumentException("Invalid terrain material");
            validateTexture(image);
        }
        if (compat != null && (compat.owner != renderer || !compat.supportsInstanced("terrain")))
            throw new IllegalArgumentException("Invalid resident terrain pipeline");
        if (!collectingWorldDraws())
            throw new IllegalStateException("Terrain requires an open world collector");
        if (compat != null)
            retain(compat);
        return storage.worlds.terrain(this, view.id(), stage, scissorX, scissorY, scissorW, scissorH, atlas, light, compat, push, pushBytes);
    }

    void markTerrainOverride(TerrainView view, int stage, boolean logicalIds, boolean overridden) {
        var parameters = storage.viewTable.slice((long)view.id() * NativeFrameBuffer.BYTE_SIZE, NativeFrameBuffer.BYTE_SIZE);
        int layerBit = 2048 << Math.min(stage, 2);
        parameters.set(JAVA_INT, 4, parameters.get(JAVA_INT, 4) | (overridden ? layerBit : 0) | (logicalIds ? layerBit << 4 : 0));
    }
    public long reserveInstanceUpload(long bytes, int alignment) {
        checkRecording();
        if (bytes <= 0 || alignment <= 0 || (alignment & (alignment - 1)) != 0)
            throw new IllegalArgumentException("Invalid aligned upload reservation");
        long mask = (long)alignment - 1L;
        long aligned = (storage.instanceUploads.used + mask) & ~mask;
        if (aligned > storage.instanceUploads.used)
            storage.instanceUploads.reserve(aligned - storage.instanceUploads.used);
        storage.instanceUploads.reserve(bytes);
        return aligned;
    }
    public MemorySegment instanceUploadSlice(long offset, long bytes) {
        checkRecording();
        return storage.instanceUploads.slice(offset, bytes);
    }
    MemorySegment beginInstancedGeometry(LucioraPipeline pipeline, long uploadOffset, int instanceCount, int instanceStride, int runCount,
                                         int x, int y, int width, int height, int bindings, byte[] push, int pushLength) {
        checkRecording();
        if (!rasterOpen || pipeline.owner != renderer || pipeline.isClosed() || pipeline.instancedHandle == 0)
            throw new IllegalStateException("Invalid instanced geometry pipeline");
        if (instanceCount <= 0 || instanceStride <= 0 || runCount <= 0 || uploadOffset < 0 || pushLength < 0 || pushLength > push.length)
            throw new IllegalArgumentException("Invalid instanced geometry arguments");
        if (!collectingWorldDraws())
            throw new IllegalStateException("Instance batches require an open world collector");
        retain(pipeline);
        return storage.worlds.instances(pipeline, uploadOffset, instanceCount, instanceStride, runCount,
                                        x, y, width, height, bindings, push, pushLength);
    }

    MemorySegment beginDraw(LucioraPipeline pipeline, int kind, int count, int instances, int first, int firstInstance, int baseVertex,
                            int x, int y, int width, int height, int bindings, byte[] push, int pushLength) {
        checkRecording();
        if (!rasterOpen || pipeline.owner != renderer || pipeline.isClosed())
            throw new IllegalStateException("Invalid draw pipeline");
        if (pushLength < 0 || pushLength > push.length)
            throw new IllegalArgumentException("Invalid push constant length");
        if (worldStage) {
            retain(pipeline);
            return storage.worlds.draw(pipeline, kind, count, instances, first, firstInstance, baseVertex,
                                       x, y, width, height, bindings, push, pushLength);
        }
        int size = (Math.addExact(64 + Math.multiplyExact(48, bindings), pushLength) + 7) & ~7;
        var entry = storage.commands.append(size);
        retain(pipeline);
        entry.set(JAVA_INT, 0, 14);
        entry.set(JAVA_INT, 4, size);
        entry.set(JAVA_LONG, 8, uiReference != null && pipeline.hdrUiHandle != 0 ? pipeline.hdrUiHandle : pipeline.handle);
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
    void validateTexture(NativeTexture image) {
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
        checkOutsideWorldDraws();
        long size = bytes.byteSize();
        target.checkRange(renderer, offset, size, GpuBuffer.USAGE_COPY_DST);
        long upload = storage.uploads.used;
        storage.uploads.append(size).copyFrom(bytes);
        var entry = storage.commands.append(40);
        entry.set(JAVA_INT, 0, 8);
        entry.set(JAVA_INT, 4, 40);
        entry.set(JAVA_LONG, 8, target.handle());
        entry.set(JAVA_LONG, 16, offset);
        entry.set(JAVA_LONG, 24, size);
        entry.set(JAVA_LONG, 32, upload);
        retain(target);
    }
    public void copyBuffer(NativeBuffer source, long srcOffset, NativeBuffer target, long dstOffset, long size) {
        checkOutsideWorldDraws();
        source.checkRange(renderer, srcOffset, size, GpuBuffer.USAGE_COPY_SRC);
        target.checkRange(renderer, dstOffset, size, GpuBuffer.USAGE_COPY_DST);
        if (source == target && srcOffset < dstOffset + size && dstOffset < srcOffset + size)
            throw new IllegalArgumentException("Overlapping buffer copy");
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
        checkOutsideWorldDraws();
        image.validate(renderer);
        if (image.texture.format().gpu().hasStencilAspect() || (image.depth() && (toImage || !image.full())))
            throw new UnsupportedOperationException("Unsupported depth or stencil buffer transfer");
        if (!toImage && (image.texture.flags() & NativeTexture.READBACK) == 0)
            throw new IllegalArgumentException("Missing copy source usage");
        long row = (long)image.width * image.texture.format().bytesPerPixel();
        if (pitch < row)
            throw new IllegalArgumentException("Invalid texture row pitch");
        buffer.checkRange(renderer, offset, (long)pitch * (image.height - 1) + row, toImage ? GpuBuffer.USAGE_COPY_SRC : GpuBuffer.USAGE_COPY_DST);
        var entry = command(toImage ? 10 : 11, 64, image);
        entry.set(JAVA_LONG, 40, buffer.handle());
        entry.set(JAVA_LONG, 48, offset);
        entry.set(JAVA_LONG, 56, pitch);
        retain(buffer);
    }
    public void writeTimestamp(LucioraQueryPool pool, int index) {
        checkOutsideWorldDraws();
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
    }
    public GpuFence createFence() {
        checkRecording();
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
        if (recordingWorldNode())
            throw new IllegalStateException("Finish the world frame before submitting its tape");
        if (rasterOpen)
            throw new IllegalStateException("Close the render pass before submission");
        boolean borrow = freeStorage != null && !externalView;
        NativeRenderer.PendingSubmit result;
        long start = terrainEvent == null ? 0 : System.nanoTime();
        try {
            result = renderer.enqueueFrame(storage.commands.contents(), storage.uploads.contents(), storage.instanceUploads.contents(), surface, storage.viewTable.contents(), measure, borrow, storage.queryWrites.contents(), storage.worlds.freeze());
        } catch (RuntimeException | Error failure) {
            close();
            throw failure;
        }
        try {
            if (terrainEvent != null) {
                terrainEvent.ffm = System.nanoTime() - start;
                terrainEvent.sequence = result.sequence();
                terrainEvent.commit();
                terrainEvent = null;
            }
            if (result.sequence() > 0) {
                finalized = true;
                submission.enqueued(result.sequence());
                storage.rollbacks.clear();
                storage.callbacks = renderer.trackBatch(result.sequence(), storage.callbacks, this::release, submission::failed);
                if (!borrow) {
                    releaseViews();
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
        terrainEvent = null;
        releaseViews();
        for (int i = 0; i < owned.references.size(); ++i)
            owned.references.get(i).releaseRecording();
        for (int i = 0; i < owned.materials.size(); ++i)
            owned.materials.get(i).releaseRecording();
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
            if (freeStorage == null || freeStorage.size() >= MAX_IDLE_ITEMS || !owned.fitsIdlePool())
                owned.close();
            else {
                owned.reset();
                freeStorage.addFirst(owned);
            }
        }
    }
    private void releaseViews() {
        for (int i = 0; i < storage.viewStorage.size(); ++i) {
            var view = storage.viewStorage.get(i);
            view.clearBorrowed();
            var pool = freeViews == null ? null : (view.isTerrainStorage() ? freeViews.terrain : freeViews.external);
            if (pool == null || pool.size() >= MAX_IDLE_ITEMS || !view.fitsIdlePool(MAX_IDLE_BYTES, MAX_IDLE_REFERENCES))
                view.close();
            else
                pool.addLast(view);
        }
        for (int i = 0; i < storage.acquiredViews.size(); ++i)
            storage.acquiredViews.get(i).close();
        storage.acquiredViews.clear();
        storage.viewStorage.clear();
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
