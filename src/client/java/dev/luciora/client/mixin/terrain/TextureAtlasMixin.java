package dev.luciora.client.mixin.terrain;

import dev.luciora.client.material.PbrAtlases;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.SpriteLoader;
import net.minecraft.client.renderer.texture.TextureAtlas;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(TextureAtlas.class)
abstract class TextureAtlasMixin {
    @Unique
    private boolean luciora$blocks;

    @SuppressWarnings("deprecation")
    @Inject(method = "upload", at = @At("RETURN"))
    private void luciora$upload(SpriteLoader.Preparations layout, CallbackInfo ci) {
        TextureAtlas atlas = (TextureAtlas) (Object) this;
        if (TextureAtlas.LOCATION_BLOCKS.equals(atlas.location())) {
            PbrAtlases.upload(atlas.getTexture().texture(), layout, Minecraft.getInstance().getResourceManager());
            luciora$blocks = true;
        }
    }

    @Inject(method = "cycleAnimationFrames", at = @At("RETURN"))
    private void luciora$cycle(CallbackInfo ci) {
        if (luciora$blocks) {
            PbrAtlases.cycle();
        }
    }

    @Inject(method = "clearTextureData", at = @At("HEAD"))
    private void luciora$clear(CallbackInfo ci) {
        if (luciora$blocks) {
            luciora$blocks = false;
            PbrAtlases.clear();
        }
    }
}
