package dev.luciora.client.mixin.backend;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import dev.luciora.client.renderpearl.ShaderOrigins;
import net.minecraft.client.renderer.PostChain;
import net.minecraft.client.renderer.PostChainConfig;
import net.minecraft.client.renderer.PostPass;
import net.minecraft.client.renderer.texture.TextureManager;
import net.minecraft.resources.Identifier;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(PostChain.class)
abstract class PostChainMixin {
    @WrapOperation(method = "load", at = @At(value = "INVOKE",
                                             target = "Lnet/minecraft/client/renderer/PostChain;createPass(Lnet/minecraft/client/renderer/texture/TextureManager;Lnet/minecraft/client/renderer/PostChainConfig$Pass;Lnet/minecraft/resources/Identifier;)Lnet/minecraft/client/renderer/PostPass;"))
    private static PostPass
    luciora$buildStage(TextureManager textures, PostChainConfig.Pass pass, Identifier location,
                       Operation<PostPass> original, @Local(argsOnly = true) PostChainConfig definition,
                       @Local(argsOnly = true) Identifier chain, @Local int index) {
        return ScopedValue.where(ShaderOrigins.BUILDING_POST_STAGE, new ShaderOrigins.PostStage(chain, definition, index))
            .call(() -> original.call(textures, pass, location));
    }

    @ModifyExpressionValue(method = "createPass", at = @At(value = "INVOKE",
                                                           target = "Lcom/mojang/renderpearl/api/pipeline/RenderPipeline$Builder;build()Lcom/mojang/renderpearl/api/pipeline/RenderPipeline;"))
    private static RenderPipeline
    luciora$identifyStage(RenderPipeline pipeline, @Local(argsOnly = true) PostChainConfig.Pass pass) {
        ShaderOrigins.recordPostPipeline(pipeline, pass);
        return pipeline;
    }
}
