package dev.luciora.client.mixin.world;

import dev.luciora.client.material.MaterialTable;
import net.minecraft.client.Minecraft;
import dev.luciora.client.terrain.GpuWorldScene;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Minecraft.class)
abstract class LevelMaterialsMixin {
    // The initial resource reload precedes the server's block and fluid tags.
    @Inject(method = "setLevel", at = @At("HEAD"))
    private void luciora$materials(CallbackInfo ci) {
        MaterialTable.reload((Minecraft) (Object) this);
        GpuWorldScene.epoch(true);
    }

    @Inject(method = "lambda$reloadResourcePacks$2", require = 0, at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/extract/LevelExtractor;allChanged()V"))
    private void luciora$relock(CallbackInfo ci) {
        GpuWorldScene.epoch(((Minecraft) (Object) this).level != null);
    }

    @Inject(method = "disconnect(Lnet/minecraft/client/gui/screens/Screen;ZZ)V", at = @At("HEAD"))
    private void luciora$release(CallbackInfo ci) {
        GpuWorldScene.epoch(false);
    }
}
