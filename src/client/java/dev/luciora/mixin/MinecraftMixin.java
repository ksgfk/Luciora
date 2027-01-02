package dev.luciora.mixin;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.mojang.renderpearl.api.device.GpuBackend;
import dev.luciora.bootstrap.LucioraMod;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Minecraft.class)
abstract class MinecraftMixin {

    @ModifyExpressionValue(method = "<init>", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/PreferredGraphicsApi;getBackendsToTry()[Lcom/mojang/renderpearl/api/device/GpuBackend;"))
    private GpuBackend[] luciora$backend(GpuBackend[] choices) {
        return LucioraMod.session().backends();
    }

    @Inject(method = "run", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/systems/RenderSystem;pollEvents(Lcom/mojang/blaze3d/platform/SDLEventHandler;)V"))
    private void luciora$input(CallbackInfo ci) {
        LucioraMod.session().poll((Minecraft) (Object) this, true);
    }

    @Inject(method = {"doWorldLoad", "disconnect(Lnet/minecraft/client/gui/screens/Screen;ZZ)V"}, at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/systems/RenderSystem;pumpEvents(Lcom/mojang/blaze3d/platform/SDLEventHandler;)V"))
    private void luciora$modal(CallbackInfo ci) {
        LucioraMod.session().poll((Minecraft) (Object) this, false);
    }

    @Inject(method = "showWindow", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/platform/SDLEventHandler;pumpEvents()V"))
    private void luciora$initial(CallbackInfo ci) {
        LucioraMod.session().poll((Minecraft) (Object) this, false);
    }

    @WrapMethod(method = "renderFrame")
    private void luciora$renderFrame(boolean advance, Operation<Void> original) {
        LucioraMod.session().frames().render((Minecraft) (Object) this, advance);
    }
}
