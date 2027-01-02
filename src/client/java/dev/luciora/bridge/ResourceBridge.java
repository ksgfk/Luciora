package dev.luciora.bridge;

import dev.luciora.bridge.ResourceLayouts.TextureKind;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.nio.ByteBuffer;

import static dev.luciora.bridge.NativeRuntime.bind;
import static dev.luciora.bridge.NativeRuntime.check;
import static dev.luciora.bridge.NativeRuntime.destructor;
import static dev.luciora.bridge.NativeRuntime.downcallFailure;
import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

public final class ResourceBridge {
    private final NativeRuntime owner;
    private final MethodHandle createTexture, createView, releaseTexture, releaseView;
    private final MethodHandle uploadTexture, flushUploads, readback, resourceStats;
    private final MemorySegment textureDesc, viewDesc, region, resourceOut, stats;

    ResourceBridge(NativeRuntime owner, SymbolLookup lib, Arena arena) {
        this.owner = owner;
        createTexture = bind(lib, "texture_create", ADDRESS, ADDRESS, ADDRESS);
        createView = bind(lib, "texture_view_create", ADDRESS, ADDRESS, ADDRESS, ADDRESS);
        releaseTexture = destructor(lib, "texture_release");
        releaseView = destructor(lib, "texture_view_release");
        uploadTexture = bind(lib, "texture_upload", ADDRESS, ADDRESS, ADDRESS, ADDRESS, JAVA_LONG, JAVA_INT);
        flushUploads = bind(lib, "runtime_flush_uploads", ADDRESS);
        readback = bind(lib, "texture_view_readback", ADDRESS, ADDRESS, ADDRESS, ADDRESS, JAVA_LONG);
        resourceStats = bind(lib, "runtime_resource_stats", ADDRESS, ADDRESS);
        textureDesc = arena.allocate(ResourceLayouts.TEXTURE_DESC);
        viewDesc = arena.allocate(ResourceLayouts.VIEW_DESC);
        region = arena.allocate(ResourceLayouts.REGION);
        resourceOut = arena.allocate(ADDRESS);
        stats = arena.allocate(ResourceLayouts.RESOURCE_STATS);
    }

    // Raw handles are confined to the owning device. The RenderPearl objects enforce ownership and single release.
    public long createTexture(int width, int height, int layers, int mips, boolean singleChannel, TextureKind kind) {
        owner.requireDevice();
        ResourceLayouts.writeTexture(textureDesc, width, height, layers, mips, singleChannel, kind);
        try {
            check("texture_create", (int) createTexture.invokeExact(owner.handle(), textureDesc, resourceOut));
            return resourceOut.get(ADDRESS, 0).address();
        } catch (Throwable failure) { throw downcallFailure(failure); }
    }

    public long createTextureView(long texture, int baseMip, int mipCount, int baseLayer, int layerCount) {
        owner.requireDevice();
        ResourceLayouts.writeView(viewDesc, baseMip, mipCount, baseLayer, layerCount);
        try {
            check("texture_view_create", (int) createView.invokeExact(owner.handle(), MemorySegment.ofAddress(texture), viewDesc, resourceOut));
            return resourceOut.get(ADDRESS, 0).address();
        } catch (Throwable failure) { throw downcallFailure(failure); }
    }

    public void releaseTexture(long handle) { release(releaseTexture, handle); }
    public void releaseTextureView(long handle) { release(releaseView, handle); }

    private void release(MethodHandle destructor, long handle) {
        if (!owner.alive() || handle == 0) return; // Runtime destruction already reclaimed all remaining handles.
        owner.requireDevice();
        try {
            destructor.invokeExact(MemorySegment.ofAddress(handle));
        } catch (Throwable failure) { throw downcallFailure(failure); }
    }

    public void uploadTexture(long texture, int mip, int layer, int x, int y, int width, int height, ByteBuffer pixels, int pitch) {
        owner.requireDevice();
        if (pitch <= 0) throw new IllegalArgumentException("Expected positive row pitch");
        var data = MemorySegment.ofBuffer(pixels);
        try (var temp = data.isNative() ? null : Arena.ofConfined()) {
            if (temp != null) data = temp.allocate(data.byteSize()).copyFrom(data);
            ResourceLayouts.writeRegion(region, mip, layer, x, y, width, height);
            check("texture_upload", (int) uploadTexture.invokeExact(owner.handle(), MemorySegment.ofAddress(texture), region, data, data.byteSize(), pitch));
        } catch (Throwable failure) { throw downcallFailure(failure); }
    }

    public void flushUploads() {
        owner.requireDevice();
        try {
            check("runtime_flush_uploads", (int) flushUploads.invokeExact(owner.handle()));
        } catch (Throwable failure) { throw downcallFailure(failure); }
    }

    public ResourceLayouts.ResourceStats resourceStats() {
        owner.requireDevice();
        try {
            check("runtime_resource_stats", (int) resourceStats.invokeExact(owner.handle(), stats));
            return ResourceLayouts.decodeStats(stats);
        } catch (Throwable failure) { throw downcallFailure(failure); }
    }

    public void readTextureView(long view, int mip, int layer, int x, int y, int width, int height, ByteBuffer destination) {
        owner.requireDevice();
        var dst = MemorySegment.ofBuffer(destination);
        if (dst.isReadOnly()) throw new IllegalArgumentException("Expected writable destination");
        ResourceLayouts.writeRegion(region, mip, layer, x, y, width, height);
        try (var temp = dst.isNative() ? null : Arena.ofConfined()) {
            // A view can be R8 or RGBA8. Preserve any bytes after the returned pixels.
            var output = temp == null ? dst : temp.allocate(dst.byteSize()).copyFrom(dst);
            check("texture_view_readback", (int) readback.invokeExact(owner.handle(), MemorySegment.ofAddress(view), region, output, output.byteSize()));
            if (temp != null) dst.copyFrom(output);
        } catch (Throwable failure) { throw downcallFailure(failure); }
    }
}
