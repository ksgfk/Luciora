package dev.raynium.client.mixin.backend;

import com.mojang.blaze3d.platform.Window;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.bridge.NativeRenderer.LatencyMarker;
import org.lwjgl.sdl.SDLEvents;
import org.lwjgl.sdl.SDLMouse;
import org.lwjgl.sdl.SDLVideo;
import org.lwjgl.sdl.SDL_Event;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Window.class)
abstract class WindowMixin {
    @Shadow
    @Final
    private long handle;
    @Unique
    private int raynium$windowId;

    @Inject(method = "setMode", at = @At("HEAD"))
    private void raynium$beforeModeChange(CallbackInfo callback) {
        if (RenderSystem.tryGetDevice() instanceof RayniumGpuDevice device)
            device.beforeWindowModeChange(handle);
    }

    @Inject(method = "handleEvent", at = @At("HEAD"))
    private void raynium$observeWindowEvent(SDL_Event event, CallbackInfo callback) {
        if (raynium$windowId == 0)
            raynium$windowId = SDLVideo.SDL_GetWindowID(handle);
        int type = event.type();
        if (type == SDLEvents.SDL_EVENT_MOUSE_BUTTON_DOWN && event.button().windowID() == raynium$windowId &&
            event.button().button() == SDLMouse.SDL_BUTTON_LEFT && RenderSystem.tryGetDevice() instanceof RayniumGpuDevice device)
            device.markLatency(LatencyMarker.TRIGGER_FLASH);
        if (type >= SDLEvents.SDL_EVENT_WINDOW_FIRST && type <= SDLEvents.SDL_EVENT_WINDOW_LAST &&
            RenderSystem.tryGetDevice() instanceof RayniumGpuDevice device && event.window().windowID() == raynium$windowId) {
            device.onWindowSurfaceEvent(handle, type);
        }
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void raynium$detachBeforeClose(CallbackInfo callback) {
        if (RenderSystem.tryGetDevice() instanceof RayniumGpuDevice device)
            device.windowClosing(handle);
    }
}
