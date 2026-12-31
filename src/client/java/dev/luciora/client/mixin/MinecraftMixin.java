package dev.luciora.client.mixin;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import com.llamalad7.mixinextras.injector.v2.WrapWithCondition;
import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.mojang.renderpearl.api.device.GpuBackend;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.backend.vulkan.VulkanBackend;
import dev.luciora.client.LucioraClientMod;
import net.minecraft.client.Minecraft;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Minecraft.class)
abstract class MinecraftMixin {
    @Shadow @Final private GpuSurface windowSurface;

    @ModifyExpressionValue(method = "<init>", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/PreferredGraphicsApi;getBackendsToTry()[Lcom/mojang/renderpearl/api/device/GpuBackend;"))
    private GpuBackend[] luciora$vulkan(GpuBackend[] choices) {
        for (GpuBackend choice : choices) if (choice instanceof VulkanBackend) return new GpuBackend[]{choice};
        return choices;
    }

    @Inject(method = "run", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/systems/RenderSystem;pollEvents(Lcom/mojang/blaze3d/platform/SDLEventHandler;)V"))
    private void luciora$input(CallbackInfo ci) {
        LucioraClientMod.client().reflex().poll((Minecraft) (Object) this, true);
    }

    @Inject(method = {"doWorldLoad", "disconnect(Lnet/minecraft/client/gui/screens/Screen;ZZ)V"}, at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/systems/RenderSystem;pumpEvents(Lcom/mojang/blaze3d/platform/SDLEventHandler;)V"))
    private void luciora$modal(CallbackInfo ci) {
        LucioraClientMod.client().reflex().poll((Minecraft) (Object) this, false);
    }

    @Inject(method = "showWindow", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/platform/SDLEventHandler;pumpEvents()V"))
    private void luciora$initial(CallbackInfo ci) {
        LucioraClientMod.client().reflex().poll((Minecraft) (Object) this, false);
    }

    @WrapMethod(method = "renderFrame")
    private void luciora$renderFrame(boolean advance, Operation<Void> original) {
        var reflex = LucioraClientMod.client().reflex();
        boolean frame = !windowSurface.isAcquired() && reflex.frames() != null;
        try {
            if (frame) reflex.begin((Minecraft) (Object) this, false);
            original.call(advance);
        } finally {
            var frames = reflex.frames();
            if (frame && frames != null) frames.cancel();
        }
    }

    @Inject(method = "renderFrame", at = @At(value = "INVOKE", target = "Lcom/mojang/blaze3d/systems/RenderSystem;executePendingTasks()V"))
    private void luciora$render(CallbackInfo ci) {
        var frames = LucioraClientMod.client().reflex().frames();
        if (frames != null) frames.render(windowSurface.isAcquired());
    }

    @WrapWithCondition(method = "renderFrame", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/FramerateLimiter;limitDisplayFPS(I)V"))
    private boolean luciora$limit(int fps) {
        var frames = LucioraClientMod.client().reflex().frames();
        return frames == null || !frames.skipLimiter(fps);
    }
}
