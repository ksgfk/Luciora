package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import java.lang.foreign.MemorySegment;

public interface WorldFrameData {
    int BYTES = 624;
    int CLEAR = 1, SKY = 2, MAIN = 4, HAS_VIEW_MODEL = 8;
    int VIEW_MODEL_QUEUE = 730;
    void writeTo(MemorySegment destination);
    default MemorySegment parts() {
        return MemorySegment.NULL;
    }
    default MemorySegment volume() {
        return MemorySegment.NULL;
    }
    default MemorySegment lights() {
        return MemorySegment.NULL;
    }

    /** RenderPearl validates the layout and input identity during collection. These views own no storage or native handles. */
    record StageView(String getLabel, GpuFormat getFormat, int width, int height) implements GpuTextureView, GpuTexture {
        @Override
        public int getWidth(int mip) { return width; }
        @Override
        public int getHeight(int mip) { return height; }
        @Override
        public int getDepthOrLayers() { return 1; }
        @Override
        public int getMipLevels() { return 1; }
        @Override
        public int usage() { return USAGE_TEXTURE_BINDING | USAGE_RENDER_ATTACHMENT; }
        @Override
        public boolean isClosed() { return false; }
        @Override
        public GpuTexture texture() { return this; }
        @Override
        public int baseMipLevel() { return 0; }
        @Override
        public int mipLevels() { return 1; }
        @Override
        public void close() {}
    }
}
