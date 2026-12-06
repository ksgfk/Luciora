package dev.luciora.client.mixin.backend;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.renderpearl.api.device.GpuBackend;
import dev.luciora.client.config.GraphicsApiSelection;
import dev.luciora.client.renderpearl.LucioraGpuBackend;
import dev.luciora.client.world.WorldResources;
import net.minecraft.client.Minecraft;
import net.minecraft.client.PreferredGraphicsApi;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;

@Mixin(Minecraft.class)
abstract class LucioraBackendMixin {
    @WrapOperation(method = "<init>", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/PreferredGraphicsApi;getBackendsToTry()[Lcom/mojang/renderpearl/api/device/GpuBackend;"))
    private GpuBackend[] luciora$backends(PreferredGraphicsApi preference, Operation<GpuBackend[]> original) {
        var backend = GraphicsApiSelection.decode(preference.getSerializedName());
        if (backend == null)
            throw new IllegalStateException("Graphics backend preference changed during startup: " + preference);
        return new GpuBackend[] {new LucioraGpuBackend(backend, WorldResources::new)};
    }
}
