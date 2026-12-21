package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.sodium.RegionSections;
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
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(SectionRenderDataStorage.class)
abstract class SodiumStorageMixin implements TagHeap.Storage, RegionSections.Storage {
    @Unique private RegionSections luciora$sections;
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

    @Override
    public void luciora$owner(RegionSections sections) {
        luciora$sections = sections;
    }

    @Inject(method = "setVertexData", at = @At("RETURN"))
    private void luciora$vertices(int section, BufferSegment segment, int[] segments, CallbackInfo ci) {
        luciora$slots.vertices(section, segments);
        luciora$sections.dirty(section);
    }

    @Inject(method = "setIndexData", at = @At("RETURN"))
    private void luciora$index(int section, BufferSegment segment, CallbackInfo ci) {
        luciora$sections.dirty(section);
    }

    @Inject(method = "setSharedIndexUsage", at = @At("RETURN"))
    private void luciora$shared(int section, int usage, CallbackInfoReturnable<Boolean> result) {
        luciora$sections.dirty(section);
    }

    @Inject(method = {"onVertexSegmentChanged", "onIndexSegmentChanged"}, at = @At("RETURN"))
    private void luciora$moved(int section, CallbackInfo ci) {
        luciora$sections.dirty(section);
    }

    @Inject(method = {"onBufferResized", "onIndexBufferResized", "onSharedIndexSegmentChanged"}, at = @At("RETURN"))
    private void luciora$resized(CallbackInfo ci) {
        luciora$sections.dirtyAll();
    }

    @Inject(method = "removeData(IZZ)V", at = @At("RETURN"))
    private void luciora$remove(int section, boolean vertices, boolean indices, CallbackInfo ci) {
        if (vertices) {
            luciora$slots.remove(section);
        }
        luciora$sections.removed(section);
    }

    @Inject(method = "delete", at = @At("HEAD"))
    private void luciora$close(CallbackInfo ci) {
        luciora$slots.close();
    }
}
