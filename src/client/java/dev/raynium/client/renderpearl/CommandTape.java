package dev.raynium.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.GpuFence;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.raynium.bridge.NativeBuffer;
import dev.raynium.bridge.NativeFrameBuffer;
import dev.raynium.bridge.NativeMaterial;
import dev.raynium.bridge.NativeRenderer;
import dev.raynium.bridge.NativeSwapchain;
import dev.raynium.bridge.NativeTexture;
import dev.raynium.bridge.FilteringSettings;
import dev.raynium.bridge.MaterialTag;
import dev.raynium.client.pipeline.WorldDrawMetadata;
import dev.raynium.client.pipeline.WorldAttachment;
import dev.raynium.client.pipeline.WorldViewState;
import dev.raynium.diagnostics.TerrainFrameEvent;
import it.unimi.dsi.fastutil.objects.ObjectArrayList;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.atomic.AtomicLong;
import java.util.function.IntConsumer;
import net.minecraft.client.model.geom.ModelPart;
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
        private void write(MemorySegment record, long offset) {
            record.set(JAVA_LONG, offset, texture.handle())
            ;
            record.set(JAVA_INT, offset + 8, mip)
            ;
            record.set(JAVA_INT, offset + 12, layer)
            ;
            record.set(JAVA_INT, offset + 16, x)
            ;
            record.set(JAVA_INT, offset + 20, y)
            ;
            record.set(JAVA_INT, offset + 24, width)
            ;
            record.set(JAVA_INT, offset + 28, height)
            ;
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
        final Stream captureIds = new Stream(64), queryWrites = new Stream(128);

        final ObjectArrayList<NativeTexture> references = new ObjectArrayList<>();
        final ObjectArrayList<NativeMaterial> materials = new ObjectArrayList<>();
        final ObjectArrayList<NativeBuffer> bufferReferences = new ObjectArrayList<>();
        final ObjectArrayList<RayniumQueryPool> queryReferences = new ObjectArrayList<>();
        final ObjectArrayList<RayniumPipeline> pipelines = new ObjectArrayList<>();
        final ObjectArrayList<ModelPart> modelReferences = new ObjectArrayList<>();
        final ObjectArrayList<MemorySegment> views = new ObjectArrayList<>();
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
            long bytes = commands.storage.byteSize() + uploads.storage.byteSize() + instanceUploads.storage.byteSize() + captureIds.storage.byteSize() + queryWrites.storage.byteSize();
            long slots = (long)capacity(references) + capacity(materials) + capacity(bufferReferences) + capacity(queryReferences) + capacity(pipelines) + capacity(modelReferences) + capacity(views) + capacity(viewStorage) + capacity(acquiredViews) + capacity(rollbacks);
            return bytes <= MAX_IDLE_BYTES && slots + callbacks.submitted.size() + callbacks.completed.size() + callbacks.recyclers.size() <= MAX_IDLE_REFERENCES;
        }
        void reset() {
            commands.reset();
            uploads.reset();
            instanceUploads.reset();
            captureIds.reset();
            queryWrites.reset();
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
            try (commands; uploads; instanceUploads; captureIds; queryWrites) {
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
        MemorySegment append(long bytes) {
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
                    replacement.asSlice(0, used).copyFrom(storage.asSlice(0, used));
                if (arena != null)
                    arena.close();
                arena = nextArena;
                storage = replacement;
            }
            var result = storage.asSlice(used, bytes);
            used = size;
            return result;
        }
        MemorySegment slice(long offset, long bytes) {
            return contents().asSlice(offset, bytes);
        }
        MemorySegment contents() {
            return used == 0 ? MemorySegment.NULL : storage.asSlice(0, used);
        }
        void reset() {
            if (storage.byteSize() > 16L * 1024 * 1024 && used < storage.byteSize() / 4) {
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
    public void retainModel(ModelPart part) {
        checkRecording();
        storage.modelReferences.add(part);
    }
    public void retainModels(ModelPart[] owners, int[] ownerIndices, int count) {
        checkRecording();
        var models = storage.modelReferences;
        int required = Math.addExact(models.size(), count);
        int current = capacity(models);
        if (required > current)
            models.ensureCapacity(Math.max(required, current + (current >>> 1)));
        for (int i = 0; i < count; i++)
            models.add(owners[ownerIndices[i]]);
    }
    private boolean finalized, rasterOpen, worldFrameOpen;
    private long worldStart = -1, worldInstanceStart;
    private int worldStreams;
    private ShaderOrigins.Kind worldOrigin;
    private TerrainFrameEvent terrainEvent;

    public TerrainFrameEvent measureTerrain() {
        if (terrainEvent == null)
            terrainEvent = TerrainFrameEvent.start();
        return terrainEvent;
    }
    private NativeSwapchain surface;
    private IntConsumer presentation;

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
        if (worldStart >= 0) throw new IllegalStateException("Finish world draw collection before recording this operation");
    }
    private MemorySegment command(int opcode, int size, Region region) {
        var record = storage.commands.append(size);
        retain(region.texture);
        record.set(JAVA_INT, 0, opcode)
        ;
        record.set(JAVA_INT, 4, size)
        ;
        region.write(record, 8);
        return record;
    }
    void validateAttachment(Region target, boolean depth) {
        checkOutsideWorldDraws();
        target.validate(renderer);
        if ((target.texture.flags() & NativeTexture.ATTACHMENT) == 0 || target.depth() != depth)
            throw new IllegalArgumentException("Invalid clear attachment");
    }
    public void clearColor(Region target, float red, float green, float blue, float alpha) {
        validateAttachment(target, false);
        var record = command(1, 56, target);
        record.set(JAVA_FLOAT, 40, red)
        ;
        record.set(JAVA_FLOAT, 44, green)
        ;
        record.set(JAVA_FLOAT, 48, blue)
        ;
        record.set(JAVA_FLOAT, 52, alpha)
        ;
    }
    public void clearDepth(Region target, float depth) {
        validateAttachment(target, true);
        if (!(depth >= 0 && depth <= 1))
            throw new IllegalArgumentException("Invalid depth");
        var record = command(2, 56, target);
        record.set(JAVA_FLOAT, 40, depth)
        ;
        record.set(JAVA_FLOAT, 44, 0f)
        ;
        record.set(JAVA_FLOAT, 48, 0f)
        ;
        record.set(JAVA_FLOAT, 52, 0f)
        ;
    }
    public void captureColor(Region source, long id) {
        checkOutsideWorldDraws();
        source.validate(renderer);
        if (id <= 0 || source.texture.format() != NativeTexture.Format.RGBA8 ||
            (source.texture.flags() & NativeTexture.READBACK) == 0)
            throw new IllegalArgumentException("Invalid capture source or ID");
        var ids = storage.captureIds.contents();
        for (long at = 0; at < ids.byteSize(); at += 8)
            if (ids.get(JAVA_LONG, at) == id)
                throw new IllegalArgumentException("Duplicate capture ID");
        storage.captureIds.append(8).set(JAVA_LONG, 0, id);
        var record = command(3, 48, source);
        record.set(JAVA_LONG, 40, id)
        ;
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
        long offset = storage.uploads.used;
        storage.uploads.append(size).copyFrom(pixels.asSlice(0, size));
        var record = command(4, 56, target);
        record.set(JAVA_INT, 40, pitch)
        ;
        record.set(JAVA_INT, 44, 0)
        ;
        record.set(JAVA_LONG, 48, offset)
        ;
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
        var record = command(5, 72, source);
        retain(destination.texture);
        destination.write(record, 40);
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
        for (var name : names) size += 4L + name.length;
        int aligned = Math.toIntExact((size + 7) & ~7L);
        var wire = storage.commands.append(aligned).asByteBuffer().order(ByteOrder.LITTLE_ENDIAN);
        retain(destination);
        wire.putInt(material == null ? 17 : 18).putInt(aligned).putLong(destination.handle()).putLong(keywordMask).putInt(textures.size()).putInt(constants.size());
        if (material != null) {
            if (material.retainRecording(tapeId)) storage.materials.add(material);
            wire.putLong(handle);
        } else {
            wire.putInt(shader.length).put(shader);
        }
        for (int i = 0; i < 2; ++i) wire.putInt(names[i].length).put(names[i]);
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
        while (wire.hasRemaining()) wire.put((byte)0);
    }

    private static byte[] blitName(String name) {
        if (name.isEmpty() || name.indexOf('\0') >= 0)
            throw new IllegalArgumentException("Invalid fullscreen material name");
        return name.getBytes(StandardCharsets.UTF_8);
    }

    public void blitToSurface(NativeTexture source, int baseMip, NativeSwapchain target) {
        blitToSurface(source, baseMip, target, null);
    }
    void blitToSurface(NativeTexture source, int baseMip, NativeSwapchain target, IntConsumer presentation) {
        checkOutsideWorldDraws();
        target.checkRecordingOwner(renderer);
        source.checkRecordingOwner(renderer);
        if (surface != null || baseMip < 0 || baseMip >= source.mipLevels() || source.arrayLayers() != 1 ||
            !source.format().supportsFloatBlit() || (source.flags() & NativeTexture.READBACK) == 0)
            throw new IllegalArgumentException("Invalid surface blit");
        var record = storage.commands.append(24);
        retain(source);
        record.set(JAVA_INT, 0, 6)
        ;
        record.set(JAVA_INT, 4, 24)
        ;
        record.set(JAVA_LONG, 8, source.handle())
        ;
        record.set(JAVA_INT, 16, baseMip)
        ;
        record.set(JAVA_INT, 20, 0)
        ;
        surface = target;
        this.presentation = presentation;
    }
    static void validatePass(RenderPassDescriptor desc) {
        var area = desc.renderArea();
        if (area.x() < 0 || area.y() < 0 || area.width() <= 0 || area.height() <= 0 ||
            (long)area.x() + area.width() > Integer.MAX_VALUE || (long)area.y() + area.height() > Integer.MAX_VALUE)
            throw new IllegalArgumentException("Invalid render area");
        var colors = desc.colorAttachments();
        int count = colors.size();
        int present = 0;
        for (int i = 0; i < count; ++i) {
            var a = colors.get(i);
            if (a == null)
                continue;
            var image = validateAttachmentView(a.textureView(), area, false);
            for (int j = 0; j < i; ++j) {
                var prev = colors.get(j);
                if (prev != null && prev.textureView().texture() == image)
                    throw new IllegalArgumentException("Invalid render pass attachment");
            }
            ++present;
        }
        var depth = desc.depthAttachment();
        if (depth != null) {
            var depthImage = validateAttachmentView(depth.textureView(), area, true);
            for (int i = 0; i < count; ++i) {
                var prev = colors.get(i);
                if (prev != null && prev.textureView().texture() == depthImage)
                    throw new IllegalArgumentException("Invalid render pass attachment");
            }
            if (depth.clearValue().isPresent() && !(depth.clearValue().getAsDouble() >= 0 && depth.clearValue().getAsDouble() <= 1))
                throw new IllegalArgumentException("Invalid depth clear value");
            ++present;
        }
        if (present == 0)
            throw new IllegalArgumentException("Render pass has no attachments");
    }
    private static NativeTexture validateAttachmentView(GpuTextureView view,
                                                        RenderPass.RenderArea area, boolean depth) {
        if (view.isClosed() || !(view.texture() instanceof NativeTexture image) ||
            (image.flags() & NativeTexture.ATTACHMENT) == 0 || depth != image.getFormat().hasDepthAspect() ||
            (long)area.x() + area.width() > view.getWidth(0) || (long)area.y() + area.height() > view.getHeight(0))
            throw new IllegalArgumentException("Invalid render pass attachment");
        return image;
    }
    private NativeTexture putAttachment(MemorySegment record, long at, GpuTextureView view, boolean clear) {
        var texture = (NativeTexture)view.texture();
        retain(texture);
        record.set(JAVA_LONG, at, texture.handle())
        ;
        record.set(JAVA_INT, at + 8, view.baseMipLevel())
        ;
        record.set(JAVA_INT, at + 12, 0)
        ;
        record.set(JAVA_INT, at + 16, clear ? 1 : 0)
        ;
        record.set(JAVA_INT, at + 20, 0)
        ;
        return texture;
    }
    void beginRaster(RenderPassDescriptor desc) {
        writeRasterTarget(12, desc, -1, FilteringSettings.ALL);
        rasterOpen = true;
    }

    void beginWorldFrame(RenderPassDescriptor main, Map<WorldAttachment, GpuTexture> attachments, WorldViewState view) {
        if (worldFrameOpen) throw new IllegalStateException("A world frame is already open");
        for (var entry : attachments.entrySet()) {
            if (!(entry.getValue() instanceof NativeTexture texture) || (texture.flags() & NativeTexture.ATTACHMENT) == 0 ||
                texture.arrayLayers() != 1 || texture.getFormat().hasDepthAspect() != entry.getKey().depth)
                throw new IllegalArgumentException("Invalid world attachment " + entry.getKey());
            texture.checkRecordingOwner(renderer);
        }
        writeRasterTarget(26, main, -1, FilteringSettings.ALL);
        if (view != null) {
            int size = 8 + WorldViewState.BYTES;
            var record = storage.commands.append(size);
            record.set(JAVA_INT, 0, 29);
            record.set(JAVA_INT, 4, size);
            view.writeTo(record.asSlice(8));
        }
        for (var entry : attachments.entrySet()) {
            var texture = (NativeTexture)entry.getValue();
            retain(texture);
            var record = storage.commands.append(24);
            record.set(JAVA_INT, 0, 28);
            record.set(JAVA_INT, 4, 24);
            record.set(JAVA_INT, 8, entry.getKey().ordinal());
            record.set(JAVA_INT, 12, 0);
            record.set(JAVA_LONG, 16, texture.handle());
        }
        worldFrameOpen = true;
    }

    void worldEvent(int first, int last) {
        checkRecording();
        if (!worldFrameOpen || (rasterOpen && !collectingWorldDraws())) throw new IllegalStateException("World event outside a world stage");
        var record = storage.commands.append(16);
        record.set(JAVA_INT, 0, 30);
        record.set(JAVA_INT, 4, 16);
        record.set(JAVA_INT, 8, first);
        record.set(JAVA_INT, 12, last);
    }

    void finishWorldFrame() {
        checkRecording();
        if (!worldFrameOpen || rasterOpen) throw new IllegalStateException("World frame has an unfinished pass");
        var record = storage.commands.append(8);
        record.set(JAVA_INT, 0, 27);
        record.set(JAVA_INT, 4, 8);
        worldFrameOpen = false;
    }

    public record WorldDrawStream(CommandTape batch, int index) {}

    public void setWorldDrawMetadata(WorldDrawMetadata metadata) {
        checkRecording();
        if (worldStart < 0) throw new IllegalStateException("World draw collection is closed");
        int size = Math.addExact(16, Math.multiplyExact(8, metadata.tags().size()));
        var record = storage.commands.append(size);
        record.set(JAVA_INT, 0, 22);
        record.set(JAVA_INT, 4, size);
        record.set(JAVA_INT, 8, metadata.queue());
        record.set(JAVA_INT, 12, metadata.renderingLayerMask());
        writeTags(record, 16, metadata.tags());
    }

    private static int writeTags(MemorySegment record, int at, List<MaterialTag> tags) {
        for (var tag : tags) {
            record.set(JAVA_INT, at, tag.key());
            record.set(JAVA_INT, at + 4, tag.value());
            at += 8;
        }
        return at;
    }

    void beginWorldDraws() {
        checkRecording();
        if (rasterOpen) throw new IllegalStateException("A render pass is already open");
        worldStart = storage.commands.used;
        worldOrigin = null;
        worldInstanceStart = storage.instanceUploads.used;
        var record = storage.commands.append(8);
        record.set(JAVA_INT, 0, 19);
        record.set(JAVA_INT, 4, 8);
        rasterOpen = true;
    }

    WorldDrawStream finishWorldDraws() {
        var record = storage.commands.append(8);
        record.set(JAVA_INT, 0, 20);
        record.set(JAVA_INT, 4, 8);
        rasterOpen = false;
        worldStart = -1;
        return new WorldDrawStream(this, worldStreams++);
    }

    void discardWorldDraws() {
        storage.commands.used = worldStart;
        storage.instanceUploads.used = worldInstanceStart;
        worldStart = -1;
        rasterOpen = false;
    }

    private void worldOrigin(RayniumPipeline pipeline) {
        if (worldStart < 0) return;
        var origin = pipeline == null ? ShaderOrigins.Kind.VANILLA : pipeline.origin;
        if (worldOrigin == origin) return;
        var record = storage.commands.append(16);
        record.set(JAVA_INT, 0, 23);
        record.set(JAVA_INT, 4, 16);
        record.set(JAVA_LONG, 8, switch (origin) { case VANILLA -> 1; case OVERRIDDEN_VANILLA -> 2; case CUSTOM -> 3; });
        worldOrigin = origin;
    }

    boolean collectingWorldDraws() { return worldStart >= 0; }

    long drawCheckpoint() { return storage.commands.used; }

    void discardDrawGroup(long checkpoint) {
        storage.commands.used = checkpoint;
        worldOrigin = null;
    }

    public void executeWorldPipeline(WorldDrawStream stream, RenderPassDescriptor target) {
        executeWorldPipeline(stream, target, FilteringSettings.ALL);
    }

    public void executeWorldPipeline(WorldDrawStream stream, RenderPassDescriptor target, FilteringSettings filter) {
        if (stream.batch != this || stream.index < 0 || stream.index >= worldStreams)
            throw new IllegalArgumentException("World draw stream belongs to another batch");
        writeRasterTarget(21, target, stream.index, filter);
    }

    private void writeRasterTarget(int opcode, RenderPassDescriptor desc, int worldStream, FilteringSettings filter) {
        checkRecording();
        if (rasterOpen)
            throw new IllegalStateException("A render pass is already open");
        validatePass(desc);
        for (var a : desc.colorAttachments())
            if (a != null)
                ((NativeTexture)a.textureView().texture()).checkRecordingOwner(renderer);
        if (desc.depthAttachment() != null)
            ((NativeTexture)desc.depthAttachment().textureView().texture()).checkRecordingOwner(renderer);
        int count = desc.colorAttachments().size(), depth = desc.depthAttachment() == null ? 0 : 1;
        int targetBytes = 32 + 40 * (count + depth);
        int size = targetBytes;
        if (worldStream >= 0) {
            int tags = Math.addExact(filter.requiredTags().size(), filter.excludedTags().size());
            size = Math.addExact(targetBytes + 24, Math.multiplyExact(8, tags));
        }
        var record = storage.commands.append(size);
        record.set(JAVA_INT, 0, opcode);
        record.set(JAVA_INT, 4, size)
        ;
        record.set(JAVA_INT, 8, count)
        ;
        record.set(JAVA_INT, 12, depth)
        ;
        var area = desc.renderArea();
        record.set(JAVA_INT, 16, area.x())
        ;
        record.set(JAVA_INT, 20, area.y())
        ;
        record.set(JAVA_INT, 24, area.width())
        ;
        record.set(JAVA_INT, 28, area.height())
        ;
        for (int i = 0; i < count; ++i) {
            var a = desc.colorAttachments().get(i);
            int at = 32 + 40 * i;
            if (a == null) {
                record.set(JAVA_LONG, at, 0)
                ;
                continue;
            }
            var clearValue = a.clearValue();
            putAttachment(record, at, a.textureView(), clearValue.isPresent());
            if (clearValue.isPresent()) {
                var c = clearValue.get();
                record.set(JAVA_FLOAT, at + 24, c.x())
                ;
                record.set(JAVA_FLOAT, at + 28, c.y())
                ;
                record.set(JAVA_FLOAT, at + 32, c.z())
                ;
                record.set(JAVA_FLOAT, at + 36, c.w())
                ;
            } else {
                record.set(JAVA_FLOAT, at + 24, 0f)
                ;
                record.set(JAVA_FLOAT, at + 28, 0f)
                ;
                record.set(JAVA_FLOAT, at + 32, 0f)
                ;
                record.set(JAVA_FLOAT, at + 36, 0f)
                ;
            }
        }
        if (depth != 0) {
            var a = desc.depthAttachment();
            int at = 32 + 40 * count;
            putAttachment(record, at, a.textureView(), a.clearValue().isPresent());
            record.set(JAVA_FLOAT, at + 24, (float)a.clearValue().orElse(0))
            ;
            record.set(JAVA_FLOAT, at + 28, 0f)
            ;
            record.set(JAVA_FLOAT, at + 32, 0f)
            ;
            record.set(JAVA_FLOAT, at + 36, 0f)
            ;
        }
        if (worldStream >= 0) {
            int at = writeTags(record, targetBytes, filter.requiredTags());
            at = writeTags(record, at, filter.excludedTags());
            record.set(JAVA_INT, at, worldStream);
            record.set(JAVA_INT, at + 4, filter.firstQueue());
            record.set(JAVA_INT, at + 8, filter.lastQueue());
            record.set(JAVA_INT, at + 12, filter.renderingLayerMask());
            record.set(JAVA_INT, at + 16, filter.requiredTags().size());
            record.set(JAVA_INT, at + 20, filter.excludedTags().size());
        }
    }
    void endRaster() {
        checkRecording();
        if (!rasterOpen)
            throw new IllegalStateException("No render pass is open");
        var record = storage.commands.append(8);
        record.set(JAVA_INT, 0, 13)
        ;
        record.set(JAVA_INT, 4, 8)
        ;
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
        return storage == null ? 0 : storage.views.size();
    }
    public TerrainView addView(NativeFrameBuffer storage, MemorySegment parameters, NativeTexture atlas, NativeTexture light) {
        externalView = true;
        return appendView(storage, parameters, atlas, light);
    }
    public TerrainView addPooledView(NativeFrameBuffer storage, NativeRenderer.Frame frame, NativeTexture atlas, NativeTexture light) {
        checkRecording();
        if (!storage.isTerrainStorage() || !this.storage.acquiredViews.contains(storage))
            throw new IllegalArgumentException("View storage belongs to another tape");
        return appendView(storage, storage.finish(frame), atlas, light);
    }
    private TerrainView appendView(NativeFrameBuffer storage, MemorySegment parameters, NativeTexture atlas, NativeTexture light) {
        checkRecording();
        atlas.checkRecordingOwner(renderer);
        light.checkRecordingOwner(renderer);
        retain(atlas);
        retain(light);
        var ref = new TerrainView(this, this.storage.views.size());
        this.storage.acquiredViews.remove(storage);
        this.storage.views.add(parameters);
        this.storage.viewStorage.add(storage);
        return ref;
    }
    void terrain(TerrainView view, int stage, int scissorX, int scissorY, int scissorW, int scissorH,
                 TextureViewAndSampler atlas, TextureViewAndSampler light,
                 GpuTextureView bounds,
                 GpuTextureView transmittance0, GpuTextureView transmittance1) {
        terrain(view, stage, scissorX, scissorY, scissorW, scissorH, atlas, light, bounds, transmittance0, transmittance1, null);
    }

    MemorySegment terrain(TerrainView view, int stage, int scissorX, int scissorY, int scissorW, int scissorH,
                          TextureViewAndSampler atlas, TextureViewAndSampler light, GpuTextureView bounds,
                          GpuTextureView transmittance0, GpuTextureView transmittance1, RayniumPipeline compat) {
        checkRecording();
        if (!rasterOpen || view.batch() != this || view.id() < 0 || view.id() >= storage.views.size())
            throw new IllegalStateException("Terrain view belongs to another batch");
        checkTerrainInput(bounds, stage == 4 || stage == 5);
        checkTerrainInput(transmittance0, stage == 5);
        checkTerrainInput(transmittance1, stage == 5);
        for (int i = 0; i < 2; ++i) {
            var pair = i == 0 ? atlas : light;
            if (pair.view().isClosed() || pair.sampler().isClosed() || !(pair.view().texture() instanceof NativeTexture image))
                throw new IllegalArgumentException("Invalid terrain material");
            validateTexture(image);
        }
        if (compat != null && (compat.owner != renderer || !compat.supportsInstanced("terrain")))
            throw new IllegalArgumentException("Invalid resident terrain pipeline");
        int size = compat == null ? 136 : 144 + Math.multiplyExact(48, compat.instancedRoutes.size());
        worldOrigin(compat);
        var record = storage.commands.append(size);
        if (compat != null) {
            record.set(JAVA_LONG, 136, compat.instancedHandle);
            retain(compat);
        }
        record.set(JAVA_INT, 0, 15)
        ;
        record.set(JAVA_INT, 4, size)
        ;
        record.set(JAVA_INT, 68, 0)
        ;
        record.set(JAVA_INT, 8, view.id())
        ;
        record.set(JAVA_INT, 12, stage)
        ;
        record.set(JAVA_INT, 16, scissorX)
        ;
        record.set(JAVA_INT, 20, scissorY)
        ;
        record.set(JAVA_INT, 24, scissorW)
        ;
        record.set(JAVA_INT, 28, scissorH)
        ;
        for (int i = 0; i < 2; ++i) {
            var pair = i == 0 ? atlas : light;
            var image = (NativeTexture)pair.view().texture();
            long at = 72 + 32L * i;
            record.set(JAVA_LONG, at, image.handle())
            ;
            record.set(JAVA_INT, at + 12, 0)
            ;
            record.set(JAVA_INT, at + 8, RayniumSampler.flags(pair.sampler()))
            ;
            record.set(JAVA_INT, at + 16, pair.view().baseMipLevel())
            ;
            record.set(JAVA_INT, at + 20, pair.view().mipLevels())
            ;
            record.set(JAVA_FLOAT, at + 24, (float)pair.sampler().getMaxLod().orElse(1000))
            ;
            record.set(JAVA_INT, at + 28, pair.sampler().getMaxAnisotropy())
            ;
            retain(image);
        }
        writeTerrainInput(record, 0, bounds);
        writeTerrainInput(record, 1, transmittance0);
        writeTerrainInput(record, 2, transmittance1);
        return record;
    }

    void markTerrainOverride(TerrainView view, int stage, boolean logicalIds) {
        var parameters = storage.views.get(view.id());
        int layerBit = 2048 << Math.min(stage, 2);
        parameters.set(JAVA_INT, 4, parameters.get(JAVA_INT, 4) | layerBit | (logicalIds ? layerBit << 4 : 0));
    }
    private void checkTerrainInput(GpuTextureView input, boolean required) {
        if ((input != null) != required || (input != null && input.isClosed()))
            throw new IllegalArgumentException("Invalid terrain stage input");
        if (input != null)
            ((NativeTexture)input.texture()).checkRecordingOwner(renderer);
    }
    private void writeTerrainInput(MemorySegment record, int index, GpuTextureView input) {
        var image = input == null ? null : (NativeTexture)input.texture();
        record.set(JAVA_LONG, 32 + index * 8L, image == null ? 0 : image.handle())
        ;
        record.set(JAVA_INT, 56 + index * 4L, input == null ? 0 : input.baseMipLevel())
        ;
        if (image != null)
            retain(image);
    }
    public long reserveInstanceUpload(long bytes, int alignment) {
        checkRecording();
        if (bytes <= 0 || alignment <= 0 || (alignment & (alignment - 1)) != 0)
            throw new IllegalArgumentException("Invalid aligned upload reservation");
        long mask = (long)alignment - 1L;
        long aligned = (storage.instanceUploads.used + mask) & ~mask;
        if (aligned > storage.instanceUploads.used)
            storage.instanceUploads.append(aligned - storage.instanceUploads.used);
        storage.instanceUploads.append(bytes);
        return aligned;
    }
    public MemorySegment instanceUploadSlice(long offset, long bytes) {
        checkRecording();
        return storage.instanceUploads.slice(offset, bytes);
    }
    MemorySegment beginInstancedGeometry(RayniumPipeline pipeline, long uploadOffset, int instanceCount, int instanceStride, int runCount,
                                         int x, int y, int width, int height, int bindings, byte[] push, int pushLength) {
        checkRecording();
        if (!rasterOpen || pipeline.owner != renderer || pipeline.isClosed() || pipeline.instancedHandle == 0)
            throw new IllegalStateException("Invalid instanced geometry pipeline");
        if (instanceCount <= 0 || instanceStride <= 0 || runCount <= 0 || uploadOffset < 0 || pushLength < 0 || pushLength > push.length)
            throw new IllegalArgumentException("Invalid instanced geometry arguments");
        int headerAndData = Math.addExact(64, Math.addExact(Math.multiplyExact(48, bindings), Math.multiplyExact(16, runCount)));
        int size = (Math.addExact(headerAndData, pushLength) + 7) & ~7;
        worldOrigin(pipeline);
        var record = storage.commands.append(size);
        retain(pipeline);
        record.set(JAVA_INT, 0, pipeline.worldAlternative ? 25 : 16)
        ;
        record.set(JAVA_INT, 4, size)
        ;
        record.set(JAVA_LONG, 8, pipeline.instancedHandle)
        ;
        record.set(JAVA_INT, 16, bindings)
        ;
        record.set(JAVA_INT, 20, runCount)
        ;
        record.set(JAVA_INT, 24, instanceCount)
        ;
        record.set(JAVA_INT, 28, instanceStride)
        ;
        record.set(JAVA_INT, 32, pushLength)
        ;
        record.set(JAVA_INT, 36, 0)
        ;
        record.set(JAVA_LONG, 40, uploadOffset)
        ;
        record.set(JAVA_INT, 48, x)
        ;
        record.set(JAVA_INT, 52, y)
        ;
        record.set(JAVA_INT, 56, width)
        ;
        record.set(JAVA_INT, 60, height)
        ;
        if (pushLength > 0)
            MemorySegment.copy(push, 0, record, JAVA_BYTE, headerAndData, pushLength);
        return record;
    }
    MemorySegment beginDraw(RayniumPipeline pipeline, int kind, int count, int instances, int first, int firstInstance, int baseVertex,
                            int x, int y, int width, int height, int bindings, byte[] push, int pushLength) {
        checkRecording();
        if (!rasterOpen || pipeline.owner != renderer || pipeline.isClosed())
            throw new IllegalStateException("Invalid draw pipeline");
        if (pushLength < 0 || pushLength > push.length)
            throw new IllegalArgumentException("Invalid push constant length");
        int size = (Math.addExact(64 + Math.multiplyExact(48, bindings), pushLength) + 7) & ~7;
        worldOrigin(pipeline);
        var record = storage.commands.append(size);
        retain(pipeline);
        record.set(JAVA_INT, 0, pipeline.worldAlternative ? 24 : 14)
        ;
        record.set(JAVA_INT, 4, size)
        ;
        record.set(JAVA_LONG, 8, pipeline.handle)
        ;
        record.set(JAVA_INT, 16, kind)
        ;
        record.set(JAVA_INT, 20, count)
        ;
        record.set(JAVA_INT, 24, instances)
        ;
        record.set(JAVA_INT, 28, first)
        ;
        record.set(JAVA_INT, 32, firstInstance)
        ;
        record.set(JAVA_INT, 36, baseVertex)
        ;
        record.set(JAVA_INT, 40, x)
        ;
        record.set(JAVA_INT, 44, y)
        ;
        record.set(JAVA_INT, 48, width)
        ;
        record.set(JAVA_INT, 52, height)
        ;
        record.set(JAVA_INT, 56, bindings)
        ;
        record.set(JAVA_INT, 60, pushLength)
        ;
        if (pushLength > 0)
            MemorySegment.copy(push, 0, record, JAVA_BYTE, 64 + 48L * bindings, pushLength);
        return record;
    }
    void discardLastRecord(MemorySegment record) {
        storage.commands.used -= record.byteSize();
    }
    void validateBuffer(NativeBuffer buffer, long offset, long length, int uses) {
        buffer.checkRange(renderer, offset, length, uses);
    }
    void validateTexture(NativeTexture image) {
        image.checkRecordingOwner(renderer);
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
    private void retain(RayniumPipeline pipeline) {
        if (pipeline.lastRetainedTapeId == tapeId)
            return;
        pipeline.retain();
        pipeline.lastRetainedTapeId = tapeId;
        storage.pipelines.add(pipeline);
    }
    private void retain(RayniumQueryPool pool) {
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
        var record = storage.commands.append(40);
        record.set(JAVA_INT, 0, 8)
        ;
        record.set(JAVA_INT, 4, 40)
        ;
        record.set(JAVA_LONG, 8, target.handle())
        ;
        record.set(JAVA_LONG, 16, offset)
        ;
        record.set(JAVA_LONG, 24, size)
        ;
        record.set(JAVA_LONG, 32, upload)
        ;
        retain(target);
    }
    public void copyBuffer(NativeBuffer source, long srcOffset, NativeBuffer target, long dstOffset, long size) {
        checkOutsideWorldDraws();
        source.checkRange(renderer, srcOffset, size, GpuBuffer.USAGE_COPY_SRC);
        target.checkRange(renderer, dstOffset, size, GpuBuffer.USAGE_COPY_DST);
        if (source == target && srcOffset < dstOffset + size && dstOffset < srcOffset + size)
            throw new IllegalArgumentException("Overlapping buffer copy");
        var record = storage.commands.append(48);
        record.set(JAVA_INT, 0, 9)
        ;
        record.set(JAVA_INT, 4, 48)
        ;
        record.set(JAVA_LONG, 8, source.handle())
        ;
        record.set(JAVA_LONG, 16, target.handle())
        ;
        record.set(JAVA_LONG, 24, srcOffset)
        ;
        record.set(JAVA_LONG, 32, dstOffset)
        ;
        record.set(JAVA_LONG, 40, size)
        ;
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
        var record = command(toImage ? 10 : 11, 64, image);
        record.set(JAVA_LONG, 40, buffer.handle())
        ;
        record.set(JAVA_LONG, 48, offset)
        ;
        record.set(JAVA_LONG, 56, pitch)
        ;
        retain(buffer);
    }
    public void writeTimestamp(RayniumQueryPool pool, int index) {
        checkOutsideWorldDraws();
        pool.validateWrite(renderer, index);
        var record = storage.commands.append(24);
        record.set(JAVA_INT, 0, 7)
        ;
        record.set(JAVA_INT, 4, 24)
        ;
        record.set(JAVA_LONG, 8, pool.handle())
        ;
        record.set(JAVA_INT, 16, index)
        ;
        record.set(JAVA_INT, 20, 0)
        ;
        storage.queryWrites.append(16).copyFrom(record.asSlice(8, 16));
        retain(pool);
        pool.written(index, submission);
    }
    public GpuFence createFence() {
        checkRecording();
        return submission.createFence();
    }
    public NativeRenderer.SubmitResult submit() {
        try (var result = enqueue(false)) {
            return result.snapshot();
        }
    }
    long submitSequence(boolean measure) {
        try (var result = enqueue(measure)) {
            return result.sequence();
        }
    }
    private NativeRenderer.PendingSubmit enqueue(boolean measure) {
        checkRecording();
        if (worldFrameOpen) throw new IllegalStateException("Finish the world frame before submitting its tape");
        if (rasterOpen)
            throw new IllegalStateException("Close the render pass before submission");
        boolean borrow = freeStorage != null && !externalView;
        NativeRenderer.PendingSubmit result;
        long start = terrainEvent == null ? 0 : System.nanoTime();
        try {
            result = renderer.enqueueFrame(storage.commands.contents(), storage.uploads.contents(), storage.instanceUploads.contents(), surface, storage.views, measure, borrow, storage.captureIds.contents(), storage.queryWrites.contents());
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
                if (presentation != null)
                    presentation.accept(0);
            } else
                close();
            result.publish();
            if (!result.success())
                throw new IllegalStateException("Frame packet rejected");
            return result;
        } catch (RuntimeException | Error failure) {
            result.close();
            throw failure;
        }
    }
    private void release() {
        finalized = true;
        var owned = storage;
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
        storage.views.clear();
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
