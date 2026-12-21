package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.sodium.TagArena;
import net.caffeinemc.mods.sodium.client.render.chunk.RenderSection;
import net.caffeinemc.mods.sodium.client.render.chunk.region.RenderRegion;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(RenderRegion.class)
abstract class SodiumRegionMixin implements TagArena.Region {
    @Unique private final long[] luciora$times = new long[RenderRegion.REGION_SIZE];

    @Override
    public long[] luciora$fadeStarts() {
        return luciora$times;
    }

    @Inject(method = "removeSection", at = @At("RETURN"))
    private void luciora$reset(RenderSection section, CallbackInfo ci) {
        luciora$times[section.getSectionIndex()] = 0;
    }
}
