package dev.luciora.mixin;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.device.GpuDevice;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.bootstrap.LucioraMod;
import java.util.List;
import java.util.function.Supplier;
import net.minecraft.client.renderer.texture.SpriteContents;
import net.minecraft.client.renderer.texture.TextureAtlas;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.renderer.texture.TextureResources;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(TextureAtlas.class)
abstract class TextureAtlasMixin {
    @Shadow private List<TextureAtlasSprite> sprites;
    @Shadow private List<SpriteContents.AnimationState> animatedTexturesStates;
    @Shadow private TextureResources texture;

    @WrapOperation(method = "createTexture", at = @At(value = "INVOKE", target = "Lcom/mojang/renderpearl/api/device/GpuDevice;createTexture(Ljava/util/function/Supplier;ILcom/mojang/renderpearl/api/GpuFormat;IIII)Lcom/mojang/renderpearl/api/textures/GpuTexture;"))
    private GpuTexture luciora$atlas(GpuDevice device, Supplier<String> name, int usage, GpuFormat format, int w, int h, int layers, int mips, Operation<GpuTexture> original) {
        return LucioraMod.session().atlas().create(device, name, usage, w, h, mips, () -> original.call(device, name, usage, format, w, h, layers, mips));
    }

    @WrapOperation(method = "upload", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/texture/TextureAtlasSprite;createAnimationState(Lcom/mojang/renderpearl/api/buffers/GpuBufferSlice;I)Lnet/minecraft/client/renderer/texture/SpriteContents$AnimationState;"))
    private SpriteContents.AnimationState luciora$clock(TextureAtlasSprite sprite, GpuBufferSlice ubo, int size, Operation<SpriteContents.AnimationState> original) {
        return LucioraMod.session().atlas().clock(texture, sprite, () -> original.call(sprite, ubo, size));
    }

    @WrapMethod(method = "uploadInitialContents")
    private void luciora$initial(Operation<Void> original) {
        LucioraMod.session().atlas().initial((TextureAtlas) (Object) this, texture, sprites, animatedTexturesStates, () -> original.call());
    }

    @WrapMethod(method = "uploadAnimationFrames")
    private void luciora$animate(Operation<Void> original) {
        LucioraMod.session().atlas().animate((TextureAtlas) (Object) this, texture, animatedTexturesStates, () -> original.call());
    }

    @Inject(method = "clearTextureData", at = @At("HEAD"))
    private void luciora$clear(CallbackInfo ci) {
        LucioraMod.session().atlas().clear((TextureAtlas) (Object) this);
    }
}
