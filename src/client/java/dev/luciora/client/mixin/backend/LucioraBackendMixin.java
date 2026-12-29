package dev.luciora.client.mixin.backend;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.renderpearl.api.device.GpuBackend;
import dev.luciora.client.config.GraphicsApiSelection;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.client.renderpearl.LucioraGpuBackend;
import dev.luciora.client.rhi.NativeEnvironment;

import java.util.Locale;

import net.minecraft.client.Minecraft;
import net.minecraft.client.PreferredGraphicsApi;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(Minecraft.class)
abstract class LucioraBackendMixin {
    @WrapOperation(method = "<init>", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/PreferredGraphicsApi;getBackendsToTry()[Lcom/mojang/renderpearl/api/device/GpuBackend;"))
    private GpuBackend[] luciora$backends(PreferredGraphicsApi preference, Operation<GpuBackend[]> original) {
        String selected = LucioraConfig.current().backend();
        if ("mojang".equals(selected)) {
            PreferredGraphicsApi vanilla = GraphicsApiSelection.decode(preference.getSerializedName()) != null
                ? PreferredGraphicsApi.DEFAULT
                : preference;
            return original.call(vanilla);
        }
        var backend = NativeEnvironment.Backend.valueOf(selected.toUpperCase(Locale.ROOT));
        boolean improvedTransparency = ((Minecraft) (Object) this).options.improvedTransparency().get();
        return new GpuBackend[]{new LucioraGpuBackend(backend, improvedTransparency)};
    }
}
