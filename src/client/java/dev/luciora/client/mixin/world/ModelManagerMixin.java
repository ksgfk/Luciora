package dev.luciora.client.mixin.world;

import dev.luciora.client.WorldScene;
import dev.luciora.client.material.MaterialTable;
import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.Minecraft;
import net.minecraft.client.resources.model.ModelManager;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ModelManager.class)
abstract class ModelManagerMixin {
    @Inject(method = "apply", at = @At("RETURN"))
    private void luciora$retire(CallbackInfo ci) {
        ModelCapture.reload();
        WorldScene.reload();
        MaterialTable.reload(Minecraft.getInstance());
    }
}
