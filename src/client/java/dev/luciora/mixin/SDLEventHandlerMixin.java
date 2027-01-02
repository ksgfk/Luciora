package dev.luciora.mixin;

import com.mojang.blaze3d.platform.SDLEventHandler;
import dev.luciora.bootstrap.LucioraMod;
import org.lwjgl.sdl.SDL_Event;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SDLEventHandler.class)
abstract class SDLEventHandlerMixin {
    @Inject(method = "handleMouseButtonEvent", at = @At("HEAD"))
    private void luciora$click(SDL_Event event, CallbackInfo ci) {
        LucioraMod.session().mouseButton(event);
    }
}
