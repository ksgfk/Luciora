package dev.luciora.client.mixin;

import com.mojang.blaze3d.platform.SDLEventHandler;
import dev.luciora.client.LucioraClientMod;
import org.lwjgl.sdl.SDLEvents;
import org.lwjgl.sdl.SDLMouse;
import org.lwjgl.sdl.SDL_Event;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SDLEventHandler.class)
abstract class SDLEventHandlerMixin {
    @Inject(method = "handleMouseButtonEvent", at = @At("HEAD"))
    private void luciora$click(SDL_Event event, CallbackInfo ci) {
        if (event.type() == SDLEvents.SDL_EVENT_MOUSE_BUTTON_DOWN && event.button().button() == SDLMouse.SDL_BUTTON_LEFT) {
            LucioraClientMod.client().reflex().click();
        }
    }
}
