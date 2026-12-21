package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.sodium.CompactTags;
import dev.luciora.client.terrain.sodium.SodiumBuild;
import net.caffeinemc.mods.sodium.client.render.chunk.translucent_sorting.quad.FullTQuad;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(FullTQuad.class)
abstract class SodiumSplitMixin implements CompactTags.Split {
    @Shadow private int writeToIndex;
    @Unique private long luciora$tag;

    @Override
    public long luciora$tag() {
        return luciora$tag;
    }

    @Override
    public void luciora$tag(long tag) {
        luciora$tag = tag;
    }

    @Override
    public int luciora$writeToIndex() {
        return writeToIndex;
    }

    @Inject(method = "fromVertices", at = @At("RETURN"))
    private static void luciora$original(CallbackInfoReturnable<FullTQuad> result) {
        if (result.getReturnValue() != null) {
            ((CompactTags.Split) result.getReturnValue()).luciora$tag(SodiumBuild.CURRENT.get().tag());
        }
    }

    @Inject(method = "splittingCopy", at = @At("RETURN"))
    private static void luciora$inherit(FullTQuad parent, CallbackInfoReturnable<FullTQuad> result) {
        ((CompactTags.Split) result.getReturnValue()).luciora$tag(((CompactTags.Split) parent).luciora$tag());
    }
}
