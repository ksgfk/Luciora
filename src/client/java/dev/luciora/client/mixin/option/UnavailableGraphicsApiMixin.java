package dev.luciora.client.mixin.option;

import com.llamalad7.mixinextras.injector.ModifyReturnValue;
import dev.luciora.client.config.GraphicsApiSelection;
import java.util.Arrays;
import net.minecraft.client.Options;
import net.minecraft.client.PreferredGraphicsApi;
import net.minecraft.nbt.CompoundTag;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(Options.class)
abstract class UnavailableGraphicsApiMixin {
    @ModifyReturnValue(method = "dataFix", at = @At("RETURN"))
    private CompoundTag luciora$useVanillaDefault(CompoundTag options) {
        var saved = options.getString("preferredGraphicsBackend");
        var backend = saved.map(GraphicsApiSelection::decodeOption).orElse(null);
        if (backend != null && Arrays.stream(PreferredGraphicsApi.values()).noneMatch(api -> api.name().equals("LUCIORA_" + backend.name())))
            options.putString("preferredGraphicsBackend", "\"default\"");
        return options;
    }
}
