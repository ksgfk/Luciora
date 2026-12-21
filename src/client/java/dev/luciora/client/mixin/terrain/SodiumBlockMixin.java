package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.sugar.Local;
import dev.luciora.client.terrain.sodium.SodiumBuild;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.pipeline.BlockRenderer;
import net.caffeinemc.mods.sodium.client.render.model.MutableQuadViewImpl;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.world.level.block.state.BlockState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(BlockRenderer.class)
abstract class SodiumBlockMixin {
    @Inject(method = "renderModel", at = @At("HEAD"))
    private void luciora$block(CallbackInfo ci, @Local(argsOnly = true) BlockState state) {
        SodiumBuild.CURRENT.get().block(state);
    }

    @Inject(method = "renderModel", at = @At("RETURN"))
    private void luciora$leave(CallbackInfo ci) {
        SodiumBuild.CURRENT.get().block(null);
    }

    @Inject(method = "processQuad", at = @At("HEAD"))
    private void luciora$flat(CallbackInfo ci) {
        SodiumBuild.CURRENT.get().resetLight();
    }

    @ModifyExpressionValue(method = "bufferQuad", at = @At(value = "INVOKE",
            target = "Lnet/caffeinemc/mods/sodium/client/render/model/MutableQuadViewImpl;sprite("
                    + "Lnet/caffeinemc/mods/sodium/client/render/texture/SodiumSpriteFinder;)Lnet/minecraft/client/renderer/texture/TextureAtlasSprite;"))
    private TextureAtlasSprite luciora$model(TextureAtlasSprite sprite, @Local(argsOnly = true) MutableQuadViewImpl quad) {
        SodiumBuild.CURRENT.get().model(sprite, quad.emissive());
        return sprite;
    }
}
