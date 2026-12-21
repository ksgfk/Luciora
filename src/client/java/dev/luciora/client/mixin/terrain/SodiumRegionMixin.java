package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.sodium.RegionSections;
import net.caffeinemc.mods.sodium.client.render.chunk.data.SectionRenderDataStorage;
import net.caffeinemc.mods.sodium.client.render.chunk.RenderSection;
import net.caffeinemc.mods.sodium.client.render.chunk.region.RenderRegion;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(RenderRegion.class)
abstract class SodiumRegionMixin implements RegionSections.Region {
    @Unique private final RegionSections luciora$sections = new RegionSections((RenderRegion) (Object) this);

    @Override
    public RegionSections luciora$sections() {
        return luciora$sections;
    }

    @Inject(method = "createStorage", at = @At("RETURN"))
    private void luciora$attach(CallbackInfoReturnable<SectionRenderDataStorage> result) {
        ((RegionSections.Storage) result.getReturnValue()).luciora$owner(luciora$sections);
    }

    @Inject(method = "clearSectionRenderState", at = @At("RETURN"))
    private void luciora$clear(int section, CallbackInfo ci) {
        luciora$sections.release(section);
    }

    @Inject(method = "removeSection", at = @At("RETURN"))
    private void luciora$reset(RenderSection section, CallbackInfo ci) {
        int index = section.getSectionIndex();
        luciora$sections.release(index);
        luciora$sections.fade(index, 0);
    }

    @Inject(method = "delete", at = @At("HEAD"))
    private void luciora$delete(CallbackInfo ci) {
        for (int i = 0; i < RenderRegion.REGION_SIZE; i++) {
            luciora$sections.release(i);
        }
    }
}
