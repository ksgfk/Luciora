package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.buffers.TransientMemory;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.GpuFence;
import com.mojang.renderpearl.api.commands.GpuQueryPool;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import java.nio.ByteBuffer;
import java.nio.IntBuffer;
import java.util.Collection;
import java.util.function.Supplier;
import org.joml.Vector4fc;
import org.lwjgl.PointerBuffer;

final class LucioraNoopCommandEncoder implements CommandEncoder {
    private final TransientMemory transientMemory = new LucioraTransientMemory();

    @Override public TransientMemory transientMemory() { return transientMemory; }
    @Override public GpuFence createFence() { return LucioraCompletedFence.INSTANCE; }
    @Override public RenderPass createRenderPass(RenderPassDescriptor descriptor) { return new LucioraNoopRenderPass(descriptor.layout()); }
    @Override public void submit() {}
    @Override public void clearColorTexture(GpuTexture texture, Vector4fc color) {}
    @Override public void clearColorAndDepthTextures(GpuTexture texture, Vector4fc color, GpuTexture depth, double value) {}
    @Override public void clearDepthTexture(GpuTexture texture, double value) {}
    @Override public void clearStencilTexture(GpuTexture texture, byte value) {}
    @Override public void writeToBuffer(GpuBufferSlice target, ByteBuffer data) {}
    @Override public void copyToBuffer(GpuBufferSlice source, GpuBufferSlice target) {}
    @Override public void writeToTexture(GpuTexture target, ByteBuffer data, int mip, int layer, int x, int y, int width, int height) {}
    @Override public void copyBufferToTexture(GpuBufferSlice source, int sx, int sy, int sw, int sh, GpuTexture target,
                                              int x, int y, int width, int height, int mip, int layer) {}
    @Override public void copyTextureToBuffer(GpuTexture source, GpuBuffer target, long offset, int mip) {}
    @Override public void copyTextureToBuffer(GpuTexture source, GpuBuffer target, long offset, int mip, int x, int y, int width, int height) {}
    @Override public void copyTextureToTexture(GpuTexture source, GpuTexture target, int mip, int x, int y, int sx, int sy, int width, int height) {}
    @Override public void writeTimestamp(GpuQueryPool pool, int index) {}

    private enum LucioraCompletedFence implements GpuFence {
        INSTANCE;
        @Override public boolean awaitCompletion(long timeoutNs) { return true; }
        @Override public void close() {}
    }

    private static final class LucioraNoopRenderPass implements RenderPass {
        private final RenderPassLayout layout;
        private int subpass;

        LucioraNoopRenderPass(RenderPassLayout layout) { this.layout = layout; }
        @Override public RenderPassLayout layout() { return layout; }
        @Override public RenderPassLayout.Subpass activeSubpass() { return layout.subpasses().get(subpass); }
        @Override public void nextSubpass() { subpass++; }
        @Override public void pushDebugGroup(Supplier<String> label) {}
        @Override public void popDebugGroup() {}
        @Override public void writeTimestamp(GpuQueryPool pool, int index) {}
        @Override public void setPipeline(CompiledRenderPipeline pipeline) {}
        @Override public void setUniform(String name, GpuTextureView view) {}
        @Override public void setUniform(String name, GpuTextureView view, GpuSampler sampler) {}
        @Override public void setUniform(String name, GpuBuffer buffer) {}
        @Override public void setUniform(String name, GpuBufferSlice buffer) {}
        @Override public void pushConstants(ByteBuffer data) {}
        @Override public void setViewport(int x, int y, int width, int height) {}
        @Override public void enableScissor(int x, int y, int width, int height) {}
        @Override public void disableScissor() {}
        @Override public void setVertexBuffer(int slot, GpuBufferSlice buffer) {}
        @Override public void setIndexBuffer(GpuBuffer buffer, IndexType type) {}
        @Override public void drawIndexed(int count, int instances, int first, int offset, int firstInstance) {}
        @Override public void multiDrawIndexed(IntBuffer parameters, int instances, int first, int count) {}
        @Override public void multiDrawIndexed(PointerBuffer first, IntBuffer counts, IntBuffer offsets, int count) {}
        @Override public void drawIndexedIndirect(GpuBufferSlice commands, int count) {}
        @Override public <T> void drawMultipleIndexed(Collection<Draw<T>> draws, Collection<String> uniforms, T argument) {}
        @Override public void draw(int count, int instances, int first, int firstInstance) {}
        @Override public void multiDraw(IntBuffer parameters, int instances, int first, int count) {}
        @Override public void multiDraw(IntBuffer first, IntBuffer counts, int count) {}
        @Override public void drawIndirect(GpuBufferSlice commands, int count) {}
        @Override public void close() {}
    }
}
