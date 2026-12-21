package dev.luciora.client.mixin.world;

import dev.luciora.client.material.MaterialTable;
import net.minecraft.client.Minecraft;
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
    }
}
