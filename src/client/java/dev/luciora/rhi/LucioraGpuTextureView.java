package dev.luciora.rhi;

import com.mojang.renderpearl.api.textures.GpuTextureView;
import java.nio.ByteBuffer;
import java.util.Objects;

public final class LucioraGpuTextureView implements GpuTextureView {
    private final LucioraGpuTexture texture;
    private final int base, mips;
    private long handle;
    private boolean closed;

    LucioraGpuTextureView(LucioraGpuTexture texture, int base, int mips, int layer, int layers) {
        if (mips == 0 || layers == 0) throw new IllegalArgumentException("Texture views must be nonempty");
        Objects.checkFromIndexSize(base, mips, texture.getMipLevels());
        Objects.checkFromIndexSize(layer, layers, texture.getDepthOrLayers());
        this.texture = texture;
        this.base = base;
        this.mips = mips;
        if (texture.managed()) handle = texture.device.runtime.resources().createTextureView(texture.handle(), base, mips, layer, layers);
    }

    @Override public LucioraGpuTexture texture() { return texture; }
    @Override public int baseMipLevel() { return base; }
    @Override public int mipLevels() { return mips; }
    @Override public int getWidth(int level) { return texture.getWidth(base + level); }
    @Override public int getHeight(int level) { return texture.getHeight(base + level); }
    @Override public boolean isClosed() { return closed || (handle != 0 && !texture.device.runtime.isOpen()); }
    public long handle() { return isClosed() ? 0 : handle; }

    public void readback(int mip, int layer, int x, int y, int width, int height, ByteBuffer dst) {
        if (handle == 0 || isClosed()) throw new IllegalStateException("View unavailable");
        texture.device.runtime.resources().readTextureView(handle, mip, layer, x, y, width, height, dst);
    }

    @Override public void close() {
        if (handle != 0) texture.device.runtime.resources().releaseTextureView(handle);
        handle = 0;
        closed = true;
    }
}
