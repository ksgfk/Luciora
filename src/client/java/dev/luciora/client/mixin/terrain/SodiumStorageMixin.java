package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.sodium.TagHeap;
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
abstract class SodiumStorageMixin implements TagHeap.Storage {
    @Shadow @Final private BufferSegment[] elementAllocations;
    @Unique private final TagHeap.Slots luciora$slots = new TagHeap.Slots();

    @Override
    public TagHeap.Slots luciora$slots() {
        return luciora$slots;
    }

    @Override
    public Object luciora$tagBuffer(int section) {
        return luciora$slots.buffer(section);
    }

    @Override
    public int luciora$indices(int section) {
        return Math.toIntExact(elementAllocations[section].getLength());
    }

    @Inject(method = "removeData(IZZ)V", at = @At("HEAD"))
    private void luciora$remove(int section, boolean vertices, boolean indices, CallbackInfo ci) {
        if (vertices) {
            luciora$slots.remove(section);
        }
    }

    @Inject(method = "delete", at = @At("HEAD"))
    private void luciora$close(CallbackInfo ci) {
        luciora$slots.close();
    }
}
