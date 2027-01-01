package dev.luciora.client.mixin;

import dev.luciora.client.LucioraClientMod;
import dev.luciora.client.gui.ReflexVideoOptions;
import net.minecraft.client.OptionInstance;
import net.minecraft.client.Options;
import net.minecraft.client.gui.screens.Screen;
import net.minecraft.client.gui.screens.options.OptionsSubScreen;
import net.minecraft.client.gui.screens.options.VideoSettingsScreen;
import net.minecraft.network.chat.Component;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.ModifyArg;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(VideoSettingsScreen.class)
abstract class VideoSettingsScreenMixin extends OptionsSubScreen {
    @Unique private ReflexVideoOptions luciora$video;

    protected VideoSettingsScreenMixin(Screen parent, Options options, Component title) {
        super(parent, options, title);
    }

    @ModifyArg(method = "addOptions", index = 0, at = @At(value = "INVOKE", ordinal = 0,
            target = "Lnet/minecraft/client/gui/components/OptionsList;addSmall([Lnet/minecraft/client/OptionInstance;)V"))
    private OptionInstance<?>[] luciora$displayOptions(OptionInstance<?>[] vanilla) {
        luciora$video = new ReflexVideoOptions(minecraft, list, LucioraClientMod.client());
        return luciora$video.displayOptions(vanilla);
    }

    @Inject(method = "addOptions", at = @At(value = "INVOKE", ordinal = 1,
            target = "Lnet/minecraft/client/gui/components/OptionsList;addHeader(Lnet/minecraft/network/chat/Component;)V"))
    private void luciora$addTelemetry(CallbackInfo ci) {
        luciora$video.addTelemetry();
    }

    @Inject(method = "tick", at = @At("HEAD"))
    private void luciora$tick(CallbackInfo ci) {
        if (luciora$video != null) luciora$video.tick();
    }
}
