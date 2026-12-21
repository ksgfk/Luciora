package dev.luciora.harness.mixin;

import net.caffeinemc.mods.sodium.client.render.chunk.data.SectionRenderDataStorage;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(SectionRenderDataStorage.class)
public interface SodiumStorageAccessor {
    @Accessor("sharedIndexUsage")
    int[] lucioraHarness$shared();
}
