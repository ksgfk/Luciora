package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.sodium.TagArena;
import net.caffeinemc.mods.sodium.client.gpu.arena.BufferSegment;
import net.caffeinemc.mods.sodium.client.render.chunk.data.SectionRenderDataStorage;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SectionRenderDataStorage.class)
abstract class SodiumStorageMixin implements TagArena.Storage {
    @Shadow @Final private BufferSegment[] elementAllocations;
    @Shadow @Final private int[] sharedIndexUsage;
    @Unique private final TagArena luciora$arena = new TagArena();

    @Override
    public TagArena luciora$arena() {
        return luciora$arena;
    }

    @Override
    public int luciora$indices(int section, boolean local) {
        return local ? Math.toIntExact(elementAllocations[section].getLength()) : sharedIndexUsage[section] * 6;
    }

    @Inject(method = "removeData(IZZ)V", at = @At("HEAD"))
    private void luciora$remove(int section, boolean vertices, boolean indices, CallbackInfo ci) {
        if (vertices) {
            luciora$arena.remove(section);
        }
    }

    @Inject(method = "delete", at = @At("HEAD"))
    private void luciora$close(CallbackInfo ci) {
        luciora$arena.close();
    }
}
