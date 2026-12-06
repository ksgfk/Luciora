package dev.luciora.bridge;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import dev.luciora.client.renderpearl.CommandTape;
import java.util.HashMap;
import java.util.Optional;

/** Records standard texture-to-host transfers and snapshots the tightly packed rows at completion. */
public final class TextureReadbacks {
    public record Pixels(int width, int height, byte[] rgba) {}
    private final HashMap<Long, Pixels> ready = new HashMap<>();

    public void copy(NativeRenderer renderer, CommandTape tape, CommandTape.Region region, long id) {
        int size = Math.multiplyExact(Math.multiplyExact(region.width(), region.height()), 4);
        var buffer = renderer.createBuffer(GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, size, null, null);
        tape.textureToBuffer(region, buffer, 0, () -> {
            try (buffer; var mapped = buffer.map(true, false)) {
                byte[] pixels = new byte[size];
                mapped.data().get(pixels);
                ready.put(id, new Pixels(region.width(), region.height(), pixels));
            }
        });
    }

    public Optional<Pixels> take(NativeRenderer renderer, long id) {
        if (!ready.containsKey(id)) {
            renderer.checkOpen();
            renderer.pollCompleted();
        }
        return Optional.ofNullable(ready.remove(id));
    }
}
