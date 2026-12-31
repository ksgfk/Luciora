package dev.luciora.client.mixin;

import dev.luciora.client.reflex.ReflexClient;
import net.minecraft.client.KeyboardHandler;
import net.minecraft.client.Minecraft;
import net.minecraft.client.input.KeyEvent;
import net.minecraft.network.chat.Component;
import org.lwjgl.sdl.SDLKeycode;
import org.lwjgl.sdl.SDLScancode;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(KeyboardHandler.class)
abstract class KeyboardHandlerMixin {
    @Inject(method = "keyPress", at = @At("HEAD"), cancellable = true)
    private void luciora$controls(long window, int action, KeyEvent key, CallbackInfo ci) {
        Minecraft mc = Minecraft.getInstance();
        if (window != mc.getWindow().handle() || (key.modifiers() & SDLKeycode.SDL_KMOD_CTRL) == 0 || mc.gui.screen() != null) return;
        if (key.key() < SDLScancode.SDL_SCANCODE_F7 || key.key() > SDLScancode.SDL_SCANCODE_F10) return;
        ci.cancel();
        if (action != 1 || key.repeat()) return;
        String message;
        var config = ReflexClient.CONFIG;
        if (key.key() == SDLScancode.SDL_SCANCODE_F9) {
            message = ReflexClient.toggleBenchmark(mc);
        } else if (ReflexClient.benchmark() != null) {
            message = "Benchmark active; Ctrl+F9 to cancel";
        } else {
            message = switch (key.key()) {
                case SDLScancode.SDL_SCANCODE_F7 -> "Latency flash: " + (config.flash = !config.flash);
                case SDLScancode.SDL_SCANCODE_F8 -> "Latency chart: " + (config.chart = !config.chart);
                default -> {
                    config.mode = config.mode.next();
                    yield "Reflex: " + config.mode + (ReflexClient.frames() == null || !ReflexClient.frames().active() ? " (unavailable)" : "");
                }
            };
            config.save();
        }
        mc.gui.hud.setOverlayMessage(Component.literal(message), false);
    }
}
