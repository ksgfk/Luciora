package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import dev.luciora.client.material.PbrAtlases;
import net.minecraft.client.renderer.texture.SpriteLoader;
import net.minecraft.client.renderer.texture.atlas.SpriteResourceLoader;
import net.minecraft.data.AtlasIds;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.ResourceManager;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(SpriteLoader.class)
abstract class SpriteLoaderMixin {
    @ModifyExpressionValue(method = "loadAndStitch", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/texture/atlas/SpriteResourceLoader;create(Ljava/util/Set;)"
                    + "Lnet/minecraft/client/renderer/texture/atlas/SpriteResourceLoader;"))
    private SpriteResourceLoader luciora$colors(SpriteResourceLoader original, ResourceManager resources, Identifier id) {
        return AtlasIds.BLOCKS.equals(id) ? PbrAtlases.colors(original, resources) : original;
    }
}
