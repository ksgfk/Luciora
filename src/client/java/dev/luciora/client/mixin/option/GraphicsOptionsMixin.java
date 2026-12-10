package dev.luciora.client.mixin.option;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.config.GraphicsApiSelection;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.util.Arrays;
import net.minecraft.client.Options;
import net.minecraft.client.PreferredGraphicsApi;
import net.minecraft.nbt.CompoundTag;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(Options.class)
abstract class GraphicsOptionsMixin {
    @ModifyReturnValue(method = "isRestartRequiredToApplyVideoSettings", at = @At("RETURN"))
    private boolean luciora$includeRenderPipelineChange(boolean original) {
        return original || (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device && device.isRenderPipelineRestartRequired());
    }

    @ModifyReturnValue(method = "dataFix", at = @At("RETURN"))
    private CompoundTag luciora$useVanillaDefault(CompoundTag options) {
        var saved = options.getString("preferredGraphicsBackend");
        var backend = saved.map(GraphicsApiSelection::decodeOption).orElse(null);
        if (backend != null && Arrays.stream(PreferredGraphicsApi.values()).noneMatch(api -> api.name().equals("LUCIORA_" + backend.name())))
            options.putString("preferredGraphicsBackend", "\"default\"");
        return options;
    }
}
