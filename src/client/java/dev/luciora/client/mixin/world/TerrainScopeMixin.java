package dev.luciora.client.mixin.world;

import dev.luciora.client.world.DrawCapture;
import dev.luciora.client.world.DrawPolicy;
import net.minecraft.client.renderer.chunk.ChunkSectionsToRender;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ChunkSectionsToRender.class)
abstract class TerrainScopeMixin {
    @Inject(method = "renderLayers", at = @At("HEAD"))
    private void luciora$terrain(CallbackInfo ci) {
        DrawCapture.push(DrawPolicy.Scope.TERRAIN);
    }

    @Inject(method = "renderLayers", at = @At("RETURN"))
    private void luciora$restore(CallbackInfo ci) {
        DrawCapture.pop();
    }
}
