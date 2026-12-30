package dev.luciora.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static java.lang.foreign.ValueLayout.JAVA_SHORT;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.GpuQueryPool;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.UniformType;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import com.mojang.renderpearl.backend.api.BackendRenderPipeline;
import com.mojang.renderpearl.backend.api.RenderPassBackend;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.luciora.bridge.DrawWriter;
import dev.luciora.client.WorldScene;
import dev.luciora.client.rhi.NativeBuffer;
import dev.luciora.client.rhi.NativeTexture;
import java.lang.foreign.MemorySegment;
import java.nio.BufferUnderflowException;
import java.nio.ByteBuffer;
import java.nio.IntBuffer;
import java.util.Arrays;
import java.util.List;
import java.util.Objects;
import java.util.function.Supplier;
import org.lwjgl.PointerBuffer;

final class LucioraRenderPassBackend implements RenderPassBackend {
    private static final int INITIAL_UNIFORMS = 16;
    private CommandTape tape;
    private int areaX, areaY, areaW, areaH, scissorX, scissorY, scissorW, scissorH;
    private LucioraPipeline pipeline;
    private RenderPassDescriptor descriptor;
    private int subpass;
    private Object[] uniforms = new Object[INITIAL_UNIFORMS];
    private int uniformCount;
    private final GpuBufferSlice[] vertices = new GpuBufferSlice[16];
    private GpuBuffer indexBuffer;
    private IndexType indexType;
    private byte[] push = new byte[0];
    private int pushLength;
    private int vertexMask;
    boolean isOpen() {
        return tape != null;
    }
    void close() {
        Arrays.fill(uniforms, 0, uniformCount, null);
        for (int mask = vertexMask; mask != 0; mask &= mask - 1)
            vertices[Integer.numberOfTrailingZeros(mask)] = null;
        if (uniforms.length > 128)
            uniforms = new Object[INITIAL_UNIFORMS];
        if (push.length > 1024)
            push = new byte[0];
        uniformCount = vertexMask = pushLength = 0;
        pipeline = null;
        indexBuffer = null;
        indexType = null;
        tape = null;
        descriptor = null;
    }
    LucioraRenderPassBackend open(CommandTape tape, RenderPassDescriptor descriptor) {
        if (isOpen())
            throw new IllegalStateException("Render pass already open");
        this.tape = tape;
        this.descriptor = descriptor;
        subpass = 0;
        var area = descriptor.renderArea();
        areaX = area.x();
        areaY = area.y();
        areaW = area.width();
        areaH = area.height();
        disableScissor();
        return this;
    }
    @Override
    public void nextSubpass() {
        int next = subpass + 1;
        if (next >= descriptor.layout().subpasses().size())
            throw new IllegalStateException("No remaining render subpass");
        tape.nextRasterSubpass();
        subpass = next;
        pipeline = null;
    }

    @Override
    public void setPipeline(BackendRenderPipeline value) {
        if (!(value instanceof LucioraPipeline selected) || selected.isClosed())
            throw new IllegalArgumentException("Invalid render pipeline");
        pipeline = selected;
        int count = selected.uniformCount;
        if (uniformCount > 0)
            Arrays.fill(uniforms, 0, uniformCount, null);
        if (uniforms.length < count)
            uniforms = new Object[Math.max(count, uniforms.length * 2)];
        uniformCount = count;
        pushLength = 0;
    }
    @Override
    public void setUniform(int index, Object value) {
        Objects.checkIndex(index, uniformCount);
        uniforms[index] = value;
    }
    @Override
    public void pushConstants(ByteBuffer value) {
        int size = pipeline.pushBytes;
        if (value.remaining() < size)
            throw new BufferUnderflowException();
        if (push.length < size)
            push = new byte[size];
        if (size > 0)
            value.get(value.position(), push, 0, size);
        pushLength = size;
    }
    @Override
    public void pushDebugGroup(Supplier<String> label) {}
    @Override
    public void popDebugGroup() {}
    @Override
    public void setViewport(int x, int y, int width, int height) {
        tape.viewport(x, y, width, height);
    }

    @Override
    public void enableScissor(int x, int y, int width, int height) {
        if (width <= 0 || height <= 0 || x < areaX || y < areaY || (long)x + width > (long)areaX + areaW || (long)y + height > (long)areaY + areaH)
            throw new IllegalArgumentException("Invalid scissor");
        scissorX = x;
        scissorY = y;
        scissorW = width;
        scissorH = height;
    }
    @Override
    public void disableScissor() {
        scissorX = areaX;
        scissorY = areaY;
        scissorW = areaW;
        scissorH = areaH;
    }
    @Override
    public void setVertexBuffer(int slot, GpuBufferSlice buffer) {
        vertices[slot] = buffer;
        if (buffer == null)
            vertexMask &= ~(1 << slot);
        else
            vertexMask |= 1 << slot;
    }
    @Override
    public void setIndexBuffer(GpuBuffer buffer, IndexType type) {
        indexBuffer = buffer;
        indexType = type;
    }
    @Override
    public void writeTimestamp(GpuQueryPool pool, int index) {
        tape.writeTimestamp((LucioraQueryPool)pool, index);
    }

    CommandTape tape() {
        if (!isOpen())
            throw new IllegalStateException("Render pass is closed");
        return tape;
    }

    private static void binding(MemorySegment entry, long at, long handle, int kind, int slot, int format, long offset, long size) {
        entry.set(JAVA_LONG, at, handle);
        entry.set(JAVA_LONG, at + 8, offset);
        entry.set(JAVA_LONG, at + 16, size);
        entry.set(JAVA_BYTE, at + 24, (byte)kind);
        entry.set(JAVA_BYTE, at + 25, (byte)format);
        entry.set(JAVA_SHORT, at + 26, (short)slot);
        entry.set(JAVA_INT, at + 28, 0);
    }
    private void writeBuffer(MemorySegment entry, long at, int kind, int slot, GpuBuffer buffer, long offset, long size, int format, int usage) {
        if (!(buffer instanceof NativeBuffer resource))
            throw new IllegalArgumentException("Invalid GPU buffer");
        tape.validateBuffer(resource, offset, size, usage);
        if (pipeline.crumblingOverlay) {
            tape.trackCrumblingBuffer(resource, offset, size);
        }
        tape.retain(resource);
        binding(entry, at, resource.handle(), kind, slot, format, offset, size);
        entry.set(JAVA_LONG, at + 32, 0);
        entry.set(JAVA_LONG, at + 40, 0);
    }
    private void writeSlice(MemorySegment entry, long at, int kind, int slot, GpuBufferSlice slice, int format, int usage) {
        if (kind == 3)
            tape.uniform(slice, entry, at);
        writeBuffer(entry, at, kind, slot, slice.buffer(), slice.offset(), slice.length(), format, usage);
    }
    private void writeUniforms(MemorySegment entry, long at, List<LucioraPrograms.Route> routes, int[] map) {
        for (int i = 0; i < routes.size(); ++i, at += 48) {
            var route = routes.get(i);
            var value = uniforms[map == null ? i : map[i]];
            if (value == null)
                throw new IllegalStateException("Unbound shader resource " + i);
            switch (route.type()) {
                case UNIFORM_BUFFER -> writeSlice(entry, at, 3, route.binding(), (GpuBufferSlice)value, 0, GpuBuffer.USAGE_UNIFORM);
                case TEXEL_BUFFER -> writeSlice(entry, at, 4, route.binding(), (GpuBufferSlice)value, route.formatIndex(), GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER);
                case INPUT_ATTACHMENT -> {
                    var view = (GpuTextureView)value;
                    int slot = descriptor.layout().subpass(subpass).inputAttachments().getByte(route.inputAttachment());
                    if (view.isClosed() || slot < 0 || view.texture() != descriptor.attachments().get(slot).textureView().texture())
                        throw new IllegalArgumentException("Invalid input attachment");
                    if (!(view.texture() instanceof NativeTexture image))
                        throw new IllegalArgumentException("Invalid input texture");
                    tape.validateTexture(image, pipeline.location);
                    if (pipeline.crumblingOverlay) {
                        tape.trackCrumblingTexture(image);
                    }
                    tape.retain(image);
                    binding(entry, at, 0, 6, route.binding(), route.inputAttachment(), 0, 0);
                    entry.set(JAVA_INT, at + 32, view.baseMipLevel());
                    entry.set(JAVA_INT, at + 36, view.mipLevels());
                    entry.set(JAVA_FLOAT, at + 40, 0f);
                    entry.set(JAVA_INT, at + 44, 1);
                }
                case COMBINED_IMAGE_SAMPLER -> {
                    var pair = (TextureViewAndSampler)value;
                    var view = pair.view();
                    var sampler = pair.sampler();
                    if (view.isClosed() || sampler.isClosed() || !(view.texture() instanceof NativeTexture image) || ((route.dimension() & 2) != 0) != ((image.flags() & NativeTexture.CUBE) != 0) || (route.dimension() & 1) == 0 && image.arrayLayers() != (route.dimension() == 2 ? 6 : 1))
                        throw new IllegalArgumentException("Invalid sampled texture " + view.texture().getLabel() + " format=" + view.texture().getFormat() + " layers=" + view.texture().getDepthOrLayers() + " closed=" + view.isClosed() + " samplerClosed=" + sampler.isClosed() + " route=" + route);
                    tape.validateTexture(image, pipeline.location);
                    if (pipeline.crumblingOverlay) {
                        tape.trackCrumblingTexture(image);
                    }
                    tape.retain(image);
                    int flags = LucioraSampler.flags(sampler);
                    char sampleType = image.format().sampleType();
                    if (route.sampleType() != sampleType || sampleType != 's' && ((flags & 12) != 0 || sampler.getMaxAnisotropy() != 1))
                        throw new IllegalArgumentException("Incompatible sampled texture format or filter for " + image.format());
                    if (sampleType != 's')
                        flags &= ~16;
                    binding(entry, at, image.viewHandle(), 5, route.binding(), flags | route.dimension() << 6, 0, 0);
                    entry.set(JAVA_INT, at + 32, view.baseMipLevel());
                    entry.set(JAVA_INT, at + 36, view.mipLevels());
                    entry.set(JAVA_FLOAT, at + 40, (float)sampler.getMaxLod().orElse(1000));
                    entry.set(JAVA_INT, at + 44, sampler.getMaxAnisotropy());
                }
            }
            entry.set(JAVA_INT, at + 28, route.group() | ((route.sampler() + 1) << 16));
        }
    }
    private void drawCommand(int kind, int count, int instances, int first, int baseVertex, int firstInstance, GpuBufferSlice indirect) {
        if (pipeline == null || pipeline.isClosed())
            throw new IllegalStateException("Missing render pipeline");
        if (count < 0 || instances < 0 || first < 0 || firstInstance < 0)
            throw new IllegalArgumentException("Invalid draw arguments");
        if (count == 0 || instances == 0)
            return;
        if (pipeline.topology == PrimitiveTopology.POINTS && (indirect != null || count > Integer.MAX_VALUE / 6))
            throw new IllegalArgumentException("Unsupported indirect or oversized point draw");
        if (indirect == null && pipeline.topology == PrimitiveTopology.TRIANGLE_FAN) {
            if (count < 3)
                return;
            baseVertex = Math.addExact(baseVertex, first);
            kind = 4;
            first = 0;
        }
        boolean indexed = kind == 1 || kind == 3;
        if (indexed && indexBuffer == null)
            throw new IllegalStateException("Index buffer required");
        int layer = pipeline.managedLayer(kind);
        boolean fullScissor = scissorX == areaX && scissorY == areaY && scissorW == areaW && scissorH == areaH;
        if (layer != 0 && !fullScissor) {
            if ((WorldScene.elidedTerrainLayers() & (1 << (layer - 1))) == 0 && !WorldScene.customTerrainLayout()) {
                layer = 0;
            }
            WorldScene.vetoTerrain(pipeline.location + " partial scissor");
        }
        int terrainPassGen = layer != 0 ? WorldScene.terrainPassGeneration() : 0;
        if (layer != 0 && tape.recordedLayerDraw(layer, terrainPassGen, scissorX, scissorY, scissorW, scissorH)) {
            return;
        }
        if (layer == 0 && WorldScene.customTerrainLayout() && usesPrivateTerrainBuffer(pipeline.routes)) {
            WorldScene.vetoTerrain(pipeline.location + " reads private terrain buffer");
            return;
        }
        long checkpoint = tape.drawCheckpoint();
        try {
            if (WorldScene.MANAGED && kind == 1 && instances == 1 && first == 0 && firstInstance == 0 && pipeline.instancedHandle != 0 && recordInstances(count, baseVertex)) {
                return;
            }
            if (kind == 1 && (vertexMask & pipeline.vertexMask & 1) != 0) {
                WorldScene.restoreVertices(tape, vertices[0], baseVertex);
            }
            recordDraw(pipeline, layer, kind, count, instances, first, baseVertex, firstInstance, indirect, indexed);
            if (layer != 0) {
                tape.recordedTerrain(layer, terrainPassGen, scissorX, scissorY, scissorW, scissorH);
            } else if (pipeline.terrainLayer() != 0 && WorldScene.inTerrainScope()) {
                WorldScene.unmanagedTerrainLayer(pipeline.terrainLayer(), kind == 3 ? count : 1);
            }
        } catch (RuntimeException | Error failure) {
            tape.discardDrawGroup(checkpoint, pipeline.location);
            throw failure;
        }
    }

    private boolean usesPrivateTerrainBuffer(List<LucioraPrograms.Route> routes) {
        for (int i = 0; i < routes.size(); ++i) {
            if (routes.get(i).type() == UniformType.TEXEL_BUFFER && uniforms[i] instanceof GpuBufferSlice slice && WorldScene.blocksForeignTerrainBuffer(slice.buffer())) {
                return true;
            }
        }
        int active = vertexMask & pipeline.vertexMask;
        for (int mask = active; mask != 0; mask &= mask - 1) {
            var slice = vertices[Integer.numberOfTrailingZeros(mask)];
            if (slice != null && WorldScene.blocksForeignTerrainBuffer(slice.buffer())) {
                return true;
            }
        }
        return false;
    }

    private boolean recordInstances(int count, int base) {
        boolean rigid = "entity".equals(pipeline.instancedMode);
        int stride = rigid ? DrawWriter.RIGID_SIZE : DrawWriter.PARTICLE_SIZE;
        var data = WorldScene.instances(rigid ? DrawWriter.RIGID_INSTANCES : DrawWriter.PARTICLE_INSTANCES, count, base);
        if (data.byteSize() == 0) {
            return false;
        }
        long indices = 0;
        for (long at = 0; at < data.byteSize(); at += stride) {
            int size = rigid ? WorldScene.meshIndices(data.get(JAVA_INT, at)) : 6;
            if (size == 0) {
                return false;
            }
            indices += size;
        }
        if (indices != count) {
            return false;
        }
        long upload = tape.appendInstances(data);
        for (long at = 0; at < data.byteSize();) {
            int id = rigid ? data.get(JAVA_INT, at) : 0;
            long end = at + stride;
            while (end < data.byteSize() && (!rigid || data.get(JAVA_INT, end) == id)) {
                end += stride;
            }
            var routes = pipeline.instancedRoutes;
            int meshIndices = rigid ? WorldScene.meshIndices(id) : 6;
            var entry = tape.beginDraw(pipeline, true, 0, 1, meshIndices, Math.toIntExact((end - at) / stride), 0, 0, 0, scissorX, scissorY, scissorW, scissorH, 3 + routes.size(), push, pushLength, null);
            binding(entry, 0, rigid ? id + 16 : 1, 8, 0, 0, 0, 0);
            binding(entry, 48, 0, 9, 1, 0, upload + at, end - at);
            writeBuffer(entry, 96, 1, 0, indexBuffer, 0, indexBuffer.size(), indexType.bytes, GpuBuffer.USAGE_INDEX);
            writeUniforms(entry, 144, routes, pipeline.instancedUniformMap);
            at = end;
        }
        return true;
    }

    private void recordDraw(LucioraPipeline selected, int managedLayer, int kind, int count, int instances, int first, int baseVertex, int firstInstance, GpuBufferSlice indirect, boolean indexed) {
        // A new subpass can reuse a vertex binding but fullscreen pipelines must not see it.
        int active = vertexMask & selected.vertexMask;
        int bindings = Integer.bitCount(active) + (indexed ? 1 : 0) + (indirect != null ? 1 : 0) + selected.routes.size();
        var entry = tape.beginDraw(selected, false, managedLayer, kind, count, instances, first, firstInstance, baseVertex, scissorX, scissorY, scissorW, scissorH, bindings, push, pushLength, indirect);
        long at = 0;
        for (int mask = active; mask != 0; mask &= mask - 1) {
            int slot = Integer.numberOfTrailingZeros(mask);
            writeSlice(entry, at, 0, slot, vertices[slot], 0, GpuBuffer.USAGE_VERTEX);
            at += 48;
        }
        if (indexed) {
            writeBuffer(entry, at, 1, 0, indexBuffer, 0, indexBuffer.size(), indexType.bytes, GpuBuffer.USAGE_INDEX);
            at += 48;
        }
        if (indirect != null) {
            writeSlice(entry, at, 2, 0, indirect, 0, GpuBuffer.USAGE_INDIRECT_PARAMETERS);
            at += 48;
        }
        writeUniforms(entry, at, selected.routes, null);
    }
    @Override
    public void draw(int count, int instances, int first, int firstInstance) {
        drawCommand(0, count, instances, first, 0, firstInstance, null);
    }
    @Override
    public void drawIndexed(int count, int instances, int first, int base, int firstInstance) {
        drawCommand(1, count, instances, first, base, firstInstance, null);
    }
    @Override
    public void drawIndirect(GpuBufferSlice commands, int count) {
        drawCommand(2, count, 1, 0, 0, 0, commands);
    }
    @Override
    public void drawIndexedIndirect(GpuBufferSlice commands, int count) {
        drawCommand(3, count, 1, 0, 0, 0, commands);
    }
    @Override
    public void multiDraw(IntBuffer args, int instances, int firstInstance, int count) {
        Objects.checkFromIndexSize(0, Math.multiplyExact(2, count), args.remaining());
        for (int i = 0; i < count; ++i) {
            int p = args.position() + 2 * i;
            draw(args.get(p + 1), instances, args.get(p), firstInstance);
        }
    }
    @Override
    public void multiDrawIndexed(IntBuffer args, int instances, int firstInstance, int count) {
        Objects.checkFromIndexSize(0, Math.multiplyExact(3, count), args.remaining());
        for (int i = 0; i < count; ++i) {
            int p = args.position() + 3 * i;
            drawIndexed(args.get(p + 1), instances, args.get(p), args.get(p + 2), firstInstance);
        }
    }
    @Override
    public void multiDraw(IntBuffer first, IntBuffer counts, int count) {
        Objects.checkFromIndexSize(0, count, Math.min(first.remaining(), counts.remaining()));
        for (int i = 0; i < count; ++i)
            draw(counts.get(counts.position() + i), 1, first.get(first.position() + i), 0);
    }
    @Override
    public void multiDrawIndexed(PointerBuffer offsets, IntBuffer counts, IntBuffer bases, int count) {
        Objects.checkFromIndexSize(0, count, Math.min(offsets.remaining(), Math.min(counts.remaining(), bases.remaining())));
        for (int i = 0; i < count; ++i)
            drawIndexed(counts.get(counts.position() + i), 1, Math.toIntExact(offsets.get(offsets.position() + i) / indexType.bytes), bases.get(bases.position() + i), 0);
    }
}
