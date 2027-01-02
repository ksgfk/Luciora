package dev.luciora.rhi;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.textures.GpuTexture;
import java.nio.ByteBuffer;
import java.util.Objects;

public final class LucioraGpuTexture implements GpuTexture {
    final LucioraForwardingGpuDevice device;
    private final String label;
    private final int usage, width, height, layers, mips;
    private final GpuFormat format;
    private long handle;
    private boolean closed;
    private LucioraGpuTextureView[] faces;

    LucioraGpuTexture(LucioraForwardingGpuDevice device, String label, int usage, GpuFormat format, int width, int height, int layers, int mips, long handle) {
        this.device = device;
        this.label = Objects.requireNonNullElse(label, "");
        this.usage = usage;
        this.format = format;
        this.width = width;
        this.height = height;
        this.layers = layers;
        this.mips = mips;
        this.handle = handle;
    }

    @Override public int getWidth(int mip) { return Math.max(1, width >> mip); }
    @Override public int getHeight(int mip) { return Math.max(1, height >> mip); }
    @Override public int getDepthOrLayers() { return layers; }
    @Override public int getMipLevels() { return mips; }
    @Override public GpuFormat getFormat() { return format; }
    @Override public int usage() { return usage; }
    @Override public String getLabel() { return label; }
    @Override public boolean isClosed() { return closed || (handle != 0 && !device.runtime.isOpen()); }
    public long handle() { return isClosed() ? 0 : handle; }
    public boolean managed() { return handle != 0 && !isClosed(); }

    /** Borrowed 2D face. Explicitly created views have independent lifetimes. */
    public LucioraGpuTextureView faceView(int layer) {
        if (!managed() || layers != 6) throw new IllegalStateException("Expected an open cube texture");
        Objects.checkIndex(layer, layers);
        if (faces == null) faces = new LucioraGpuTextureView[layers];
        if (faces[layer] == null || faces[layer].isClosed()) faces[layer] = new LucioraGpuTextureView(this, 0, mips, layer, 1);
        return faces[layer];
    }

    void upload(int mip, int layer, int x, int y, int w, int h, ByteBuffer data, int pitch) {
        if (!managed() || (usage & USAGE_COPY_DST) == 0) throw new IllegalStateException("Invalid texture upload destination");
        device.runtime.resources().uploadTexture(handle, mip, layer, x, y, w, h, data, pitch);
    }

    @Override public void close() {
        if (closed) return;
        if (faces != null) for (var face : faces) if (face != null) face.close();
        if (handle != 0) device.runtime.resources().releaseTexture(handle);
        handle = 0;
        closed = true;
    }
}
