package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.SectionGeometry;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(SectionCompiler.class)
abstract class SectionCompilerMixin {
    @Inject(method = "compile", at = @At("RETURN"))
    private void luciora$compile(CallbackInfoReturnable<SectionCompiler.Results> callback) {
        var result = callback.getReturnValue();
        if (!result.renderedLayers.isEmpty()) {
            ((SectionGeometry.Result) (Object) result).luciora$setGeometry(SectionGeometry.compile(result));
        }
    }
}
