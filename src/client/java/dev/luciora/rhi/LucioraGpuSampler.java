package dev.luciora.rhi;

import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import java.util.OptionalDouble;

public record LucioraGpuSampler(AddressMode getAddressModeU, AddressMode getAddressModeV, FilterMode getMinFilter,
                                FilterMode getMagFilter, int getMaxAnisotropy, OptionalDouble getMaxLod) implements GpuSampler {
    public LucioraGpuSampler {
        double lod = getMaxLod.orElse(0);
        if (lod < 0 || !Float.isFinite((float) lod) || getMaxAnisotropy < 1) throw new IllegalArgumentException("Invalid sampler");
    }

    @Override public boolean isClosed() { return false; }
    @Override public void close() {}
}
