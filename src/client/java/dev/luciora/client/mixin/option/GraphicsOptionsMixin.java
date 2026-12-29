package dev.luciora.client.mixin.option;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.config.GraphicsApiSelection;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.renderpearl.LucioraGpuDevice;

import java.io.IOException;
import java.util.Arrays;
import java.util.Locale;

import net.minecraft.client.Minecraft;
import net.minecraft.client.OptionInstance;
import net.minecraft.client.Options;
import net.minecraft.client.PreferredGraphicsApi;
import net.minecraft.nbt.CompoundTag;
import org.slf4j.LoggerFactory;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(Options.class)
abstract class GraphicsOptionsMixin {
    @Shadow
    protected Minecraft minecraft;
    @Shadow
    @Final
    private OptionInstance<PreferredGraphicsApi> preferredGraphicsBackend;
    @Shadow
    private PreferredGraphicsApi preferredGraphicsBackendFromStartup;
    @Shadow
    @Final
    private OptionInstance<Boolean> improvedTransparency;

    @ModifyReturnValue(method = "dataFix", at = @At("RETURN"))
    private CompoundTag luciora$useVanillaDefault(CompoundTag options) {
        var saved = options.getString("preferredGraphicsBackend");
        var backend = saved.map(GraphicsApiSelection::decodeOption).orElse(null);
        if (backend != null && Arrays.stream(PreferredGraphicsApi.values()).noneMatch(api -> api.name().equals("LUCIORA_" + backend.name()))) {
            options.putString("preferredGraphicsBackend", "\"default\"");
        }
        return options;
    }

    @Inject(method = "load", at = @At("RETURN"))
    private void luciora$syncLegacyBackendOption(CallbackInfo ci) {
        if (!LucioraConfig.usesLegacyBackend()) {
            return;
        }
        String active = LucioraConfig.current().backend();
        String expectedName = "LUCIORA_" + active.toUpperCase(Locale.ROOT);
        for (var api : PreferredGraphicsApi.values()) {
            if (api.name().equals(expectedName)) {
                if (preferredGraphicsBackend.get() != api) {
                    preferredGraphicsBackend.set(api);
                    preferredGraphicsBackendFromStartup = api;
                }
                return;
            }
        }
    }

    @ModifyReturnValue(method = "isRestartRequiredToApplyVideoSettings", at = @At("RETURN"))
    private boolean luciora$restartRequired(boolean original) {
        if (original || LucioraConfig.isWorldPipelineRestartRequired()) {
            return true;
        }
        return RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device
            && improvedTransparency.get() != device.lockedImprovedTransparency();
    }

    @Inject(method = "save", at = @At("TAIL"))
    private void luciora$clearLegacyBackend(CallbackInfo ci) {
        if (minecraft != null && preferredGraphicsBackend.get() != preferredGraphicsBackendFromStartup) {
            try {
                LucioraConfig.clearLegacyBackend(minecraft.gameDirectory.toPath());
            } catch (IOException | RuntimeException failure) {
                LoggerFactory.getLogger("luciora").warn("Cannot clear legacy backend field in config/luciora.json", failure);
            }
        }
    }
}
