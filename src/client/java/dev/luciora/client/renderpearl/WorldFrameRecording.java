package dev.luciora.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.luciora.bridge.NativeRenderer;
import dev.luciora.bridge.NativeTexture;
import java.lang.foreign.MemorySegment;
import java.util.Map;

/** Stores descriptor offsets while the batch can grow. Resolves them once before handing the batch to native. */
final class WorldFrameRecording implements AutoCloseable {
    private static final int DRAW_BYTES = 72, INSTANCE_BYTES = 88, ITEM_BYTES = 32, TERRAIN_BYTES = 456;
    private static final int HELPER = 200, VIEW = 584, TERRAIN = 592, DRAWS = 600, INSTANCES = 608, ITEMS = 616;
    private static final int COUNTS = 624;
    private static final int BINDING_BYTES = 48;
    private static final int HELPER_COUNT = 6;
    private static final int FRAME_BYTES = NativeRenderer.WORLD_FRAME_BYTES;

    private final CommandTape.Stream frames = new CommandTape.Stream(FRAME_BYTES);
    private final CommandTape.Stream draws = new CommandTape.Stream(4096);
    private final CommandTape.Stream instances = new CommandTape.Stream(4096);
    private final CommandTape.Stream items = new CommandTape.Stream(2048);
    private final CommandTape.Stream payload = new CommandTape.Stream(8192);
    private final CommandTape.Stream terrain = new CommandTape.Stream(TERRAIN_BYTES);
    private MemorySegment frame;
    private int viewIndex, queue;
    private long drawStart, instanceStart, itemStart;
    private long frameStart, terrainStart, payloadStart;
    private long savedPayload, savedDraws, savedInstances, savedItems;
    private int savedHelper;

    void begin(CommandTape tape, RenderPassDescriptor main, Map<? extends WorldFrameData.Attachment, GpuTexture> attachments, WorldFrameData view, int flags) {
        if (frame != null)
            throw new IllegalStateException("A world frame is already open");
        var subpass = main.layout().subpass(0);
        if (subpass.colorAttachments().size() != 1 || subpass.depthStencilAttachment() < 0)
            throw new IllegalArgumentException("World frame requires a main color and depth attachment");
        frameStart = frames.position();
        drawStart = draws.position();
        instanceStart = instances.position();
        itemStart = items.position();
        terrainStart = terrain.position();
        payloadStart = payload.position();
        var descriptor = frame = frames.append(FRAME_BYTES);
        descriptor.fill((byte)0);
        descriptor.set(JAVA_INT, 0, FRAME_BYTES);
        descriptor.set(JAVA_INT, 4, flags);
        var area = main.renderArea();
        rectangle(descriptor, 8, area.x(), area.y(), area.width(), area.height());
        writeTarget(tape, descriptor, 24, main.attachments().get(subpass.colorAttachments().getByte(0)).textureView());
        writeTarget(tape, descriptor, 40, main.attachments().get(subpass.depthStencilAttachment()).textureView());
        for (var entry : attachments.entrySet()) {
            if (!(entry.getValue() instanceof NativeTexture texture) || (texture.flags() & NativeTexture.ATTACHMENT) == 0 ||
                texture.arrayLayers() != 1 || texture.getFormat().hasDepthAspect() != entry.getKey().depth())
                throw new IllegalArgumentException("Invalid world attachment " + entry.getKey());
            tape.validateTexture(texture);
            tape.retain(texture);
            descriptor.set(JAVA_LONG, 56 + 16L * entry.getKey().ordinal(), texture.handle());
        }
        if (view != null) {
            encodeOffset(descriptor, VIEW, payload.position());
            view.writeTo(payload.append(WorldFrameData.BYTES));
        }
        viewIndex = -1;
    }

    void cancel() {
        if (frame == null)
            return;
        frame = null;
        frames.truncate(frameStart);
        draws.truncate(drawStart);
        instances.truncate(instanceStart);
        items.truncate(itemStart);
        terrain.truncate(terrainStart);
        payload.truncate(payloadStart);
    }

    int finish() {
        setTable(frame, DRAWS, COUNTS, drawStart, draws.position(), DRAW_BYTES);
        setTable(frame, INSTANCES, COUNTS + 4, instanceStart, instances.position(), INSTANCE_BYTES);
        setTable(frame, ITEMS, COUNTS + 8, itemStart, items.position(), ITEM_BYTES);
        frame = null;
        return Math.toIntExact(frames.position() / FRAME_BYTES - 1);
    }

    boolean active() {
        return frame != null;
    }
    private int viewportX, viewportY, viewportWidth, viewportHeight;

    void viewport(int x, int y, int width, int height) {
        viewportX = x;
        viewportY = y;
        viewportWidth = width;
        viewportHeight = height;
    }

    private void writeViewport(MemorySegment entry, long offset) {
        rectangle(entry, offset, viewportX, viewportY, viewportWidth, viewportHeight);
    }

    void beginStage() {
        viewport(0, 0, 0, 0);
        queue = 210;
    }
    void queue(int value) {
        queue = value;
    }

    void checkpoint() {
        savedPayload = payload.position();
        savedDraws = draws.position();
        savedInstances = instances.position();
        savedItems = items.position();
        savedHelper = -1;
    }

    void rollback() {
        payload.truncate(savedPayload);
        draws.truncate(savedDraws);
        instances.truncate(savedInstances);
        items.truncate(savedItems);
        if (savedHelper >= 0)
            frame.asSlice(HELPER + 64L * savedHelper, 64).fill((byte)0);
    }

    MemorySegment draw(LucioraPipeline pipeline, int kind, int count, int instanceCount, int first, int firstInstance, int baseVertex,
                       int x, int y, int width, int height, int bindings, byte[] push, int pushBytes) {
        if (pipeline.worldHelper >= 0) {
            if (kind != 0 || count != 3 || instanceCount != 1 || first != 0 || firstInstance != 0)
                throw new IllegalArgumentException("Invalid world fullscreen draw");
            var descriptor = frame.asSlice(HELPER + 64L * pipeline.worldHelper, 64);
            if (descriptor.get(JAVA_LONG, 0) != 0)
                throw new IllegalStateException("A world fullscreen helper was captured twice");
            savedHelper = pipeline.worldHelper;
            writeViewport(descriptor, 32);
            rectangle(descriptor, 48, x, y, width, height);
            descriptor.set(JAVA_LONG, 0, pipeline.handle);
            return allocateBindings(descriptor, 8, bindings, 0, push, pushBytes);
        }
        int index = Math.toIntExact((draws.position() - drawStart) / DRAW_BYTES);
        var descriptor = draws.append(DRAW_BYTES);
        descriptor.set(JAVA_LONG, 0, pipeline.handle);
        rectangle(descriptor, 32, x, y, width, height);
        descriptor.set(JAVA_INT, 48, kind);
        descriptor.set(JAVA_INT, 52, count);
        descriptor.set(JAVA_INT, 56, instanceCount);
        descriptor.set(JAVA_INT, 60, first);
        descriptor.set(JAVA_INT, 64, firstInstance);
        descriptor.set(JAVA_INT, 68, baseVertex);
        addItem(0, index, pipeline.origin);
        return allocateBindings(descriptor, 8, bindings, 0, push, pushBytes);
    }

    MemorySegment instances(LucioraPipeline pipeline, long uploadOffset, int instanceCount, int stride, int runs,
                            int x, int y, int width, int height, int bindings, byte[] push, int pushBytes) {
        int index = Math.toIntExact((instances.position() - instanceStart) / INSTANCE_BYTES);
        var descriptor = instances.append(INSTANCE_BYTES);
        descriptor.set(JAVA_LONG, 0, pipeline.instancedHandle);
        rectangle(descriptor, 32, x, y, width, height);
        encodeOffset(descriptor, 48, payload.position() + BINDING_BYTES * (long)bindings);
        descriptor.set(JAVA_LONG, 56, uploadOffset);
        descriptor.set(JAVA_INT, 64, runs);
        descriptor.set(JAVA_INT, 68, instanceCount);
        descriptor.set(JAVA_INT, 72, stride);
        descriptor.set(JAVA_INT, 76, switch (pipeline.instancedMode) {
            case "particle" -> 1;
            case "shadow" -> 2;
            default -> 0;
        });
        descriptor.set(JAVA_INT, 80, queue >= 400 && queue < 700 ? 1 << ((queue - 400) / 100) : 0);
        descriptor.set(JAVA_INT, 84, 0);
        addItem(1, index, pipeline.origin);
        return allocateBindings(descriptor, 8, bindings, 16L * runs, push, pushBytes);
    }

    MemorySegment terrain(CommandTape tape, int view, int stage, int x, int y, int width, int height,
                          TextureViewAndSampler atlas, TextureViewAndSampler light, LucioraPipeline pipeline, byte[] push, int pushBytes) {
        if (stage < 0 || stage >= 6)
            throw new IllegalArgumentException("Invalid world terrain stage " + stage);
        if (viewIndex == -1) {
            encodeOffset(frame, TERRAIN, terrain.position());
            var descriptor = terrain.append(TERRAIN_BYTES);
            descriptor.fill((byte)0);
            writeSampler(tape, descriptor, 0, atlas);
            writeSampler(tape, descriptor, 32, light);
            descriptor.set(JAVA_INT, 256, view);
            viewIndex = view;
        } else if (view != viewIndex) {
            throw new IllegalArgumentException("A world frame can have one retained terrain view");
        }
        var world = terrain.slice(terrain.position() - TERRAIN_BYTES, TERRAIN_BYTES);
        rectangle(world, 264L + 16L * stage, x, y, width, height);
        writeViewport(world, 360L + 16L * stage);
        world.set(JAVA_INT, 260, world.get(JAVA_INT, 260) | 1 << stage);
        if (pipeline == null)
            return MemorySegment.NULL;
        var descriptor = world.asSlice(64L + 32L * stage, 32);
        descriptor.set(JAVA_LONG, 0, pipeline.instancedHandle);
        return allocateBindings(descriptor, 8, pipeline.instancedRoutes.size(), 0, push, pushBytes);
    }

    private void addItem(int kind, int index, ShaderOrigins.Kind origin) {
        var entry = items.append(ITEM_BYTES);
        writeViewport(entry, 16);
        entry.set(JAVA_INT, 0, kind);
        entry.set(JAVA_INT, 4, index);
        entry.set(JAVA_INT, 8, queue);
        entry.set(JAVA_INT, 12, switch (origin) {
            case VANILLA -> 1;
            case OVERRIDDEN_VANILLA -> 2;
            case CUSTOM -> 3;
        });
    }

    private MemorySegment allocateBindings(MemorySegment desc, long at, int count, long runBytes, byte[] push, int pushBytes) {
        long start = payload.position();
        long bindingsBytes = BINDING_BYTES * (long)count;
        long extra = bindingsBytes + runBytes;
        long total = (extra + pushBytes + 7L) & ~7L;
        desc.set(JAVA_LONG, at, count == 0 ? 0 : start + 1);
        desc.set(JAVA_LONG, at + 8, pushBytes == 0 ? 0 : start + extra + 1);
        desc.set(JAVA_INT, at + 16, count);
        desc.set(JAVA_INT, at + 20, pushBytes);
        var result = total == 0 ? MemorySegment.NULL : payload.append(total);
        if (pushBytes != 0)
            MemorySegment.copy(push, 0, result, JAVA_BYTE, extra, pushBytes);
        return result;
    }

    MemorySegment freeze() {
        var data = payload.contents();
        var drawTable = draws.contents();
        var instanceTable = instances.contents();
        var terrainTable = terrain.contents();
        var itemTable = items.contents();
        var worlds = frames.contents();
        for (long at = 0; at < drawTable.byteSize(); at += DRAW_BYTES)
            fixBindings(drawTable, at + 8, data);
        for (long at = 0; at < instanceTable.byteSize(); at += INSTANCE_BYTES) {
            fixBindings(instanceTable, at + 8, data);
            address(instanceTable, at + 48, data);
        }
        for (long at = 0; at < terrainTable.byteSize(); at += TERRAIN_BYTES) {
            for (int stage = 0; stage < 6; ++stage)
                fixBindings(terrainTable, at + 72L + 32L * stage, data);
        }
        for (long at = 0; at < worlds.byteSize(); at += FRAME_BYTES) {
            for (int i = 0; i < HELPER_COUNT; ++i)
                fixBindings(worlds, at + HELPER + 8L + 64L * i, data);
            address(worlds, at + VIEW, data);
            address(worlds, at + TERRAIN, terrainTable);
            address(worlds, at + DRAWS, drawTable);
            address(worlds, at + INSTANCES, instanceTable);
            address(worlds, at + ITEMS, itemTable);
        }
        return worlds;
    }

    private static void fixBindings(MemorySegment table, long at, MemorySegment data) {
        address(table, at, data);
        address(table, at + 8, data);
    }

    private static void setTable(MemorySegment descriptor, int pointer, int count, long start, long end, int stride) {
        if (end != start)
            encodeOffset(descriptor, pointer, start);
        descriptor.set(JAVA_INT, count, Math.toIntExact((end - start) / stride));
    }

    private static void encodeOffset(MemorySegment descriptor, long offset, long value) {
        descriptor.set(JAVA_LONG, offset, value + 1);
    }

    private static void address(MemorySegment table, long at, MemorySegment source) {
        long encoded = table.get(JAVA_LONG, at);
        if (encoded != 0) {
            long offset = encoded - 1;
            if (offset < 0 || offset > source.byteSize())
                throw new IllegalStateException("World descriptor offset outside its recording stream");
            table.set(JAVA_LONG, at, source.address() + offset);
        }
    }

    private static void rectangle(MemorySegment desc, long at, int x, int y, int width, int height) {
        desc.set(JAVA_INT, at, x);
        desc.set(JAVA_INT, at + 4, y);
        desc.set(JAVA_INT, at + 8, width);
        desc.set(JAVA_INT, at + 12, height);
    }

    private static void writeTarget(CommandTape tape, MemorySegment desc, int at, GpuTextureView view) {
        if (view == null || view.isClosed() || !(view.texture() instanceof NativeTexture texture))
            throw new IllegalArgumentException("Invalid world target");
        tape.validateTexture(texture);
        tape.retain(texture);
        desc.set(JAVA_LONG, at, texture.handle());
        desc.set(JAVA_INT, at + 8, view.baseMipLevel());
    }

    private static void writeSampler(CommandTape tape, MemorySegment descriptor, int at, TextureViewAndSampler pair) {
        var image = (NativeTexture)pair.view().texture();
        tape.retain(image);
        descriptor.set(JAVA_LONG, at, image.handle());
        descriptor.set(JAVA_INT, at + 8, pair.view().baseMipLevel());
        descriptor.set(JAVA_INT, at + 12, pair.view().mipLevels());
        descriptor.set(JAVA_FLOAT, at + 16, (float)pair.sampler().getMaxLod().orElse(1000));
        descriptor.set(JAVA_INT, at + 20, pair.sampler().getMaxAnisotropy());
        descriptor.set(JAVA_INT, at + 24, LucioraSampler.flags(pair.sampler()));
    }

    long byteCapacity() {
        return frames.capacity() + draws.capacity() + instances.capacity() + items.capacity() + payload.capacity() + terrain.capacity();
    }

    void reset() {
        frame = null;
        frames.reset();
        draws.reset();
        instances.reset();
        items.reset();
        payload.reset();
        terrain.reset();
    }

    @Override
    public void close() {
        try (frames; draws; instances; items; payload; terrain) {
        }
    }
}
