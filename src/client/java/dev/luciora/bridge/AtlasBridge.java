package dev.luciora.bridge;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;

import static dev.luciora.bridge.NativeRuntime.bind;
import static dev.luciora.bridge.NativeRuntime.check;
import static dev.luciora.bridge.NativeRuntime.downcallFailure;
import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;

public final class AtlasBridge {
    private final MethodHandle blitAtlas;
    private final NativeRuntime owner;

    AtlasBridge(NativeRuntime owner, SymbolLookup lib) {
        this.owner = owner;
        blitAtlas = bind(lib, "texture_blit_atlas", ADDRESS, ADDRESS, JAVA_INT, JAVA_INT, ADDRESS, JAVA_INT);
    }

    public void blitAtlas(long atlas, int mip, boolean clear, MemorySegment sprites, int size) {
        owner.requireDevice();
        if (!sprites.isNative() || size < 0 || size * AtlasLayouts.ATLAS_SPRITE.byteSize() > sprites.byteSize()) throw new IllegalArgumentException("Invalid sprite stream");
        try {
            check("texture_blit_atlas", (int) blitAtlas.invokeExact(owner.handle(), MemorySegment.ofAddress(atlas), mip, clear ? 1 : 0, sprites, size));
        } catch (Throwable failure) { throw downcallFailure(failure); }
    }
}
