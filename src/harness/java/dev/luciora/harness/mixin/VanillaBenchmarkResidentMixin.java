package dev.luciora.harness.mixin;

import dev.luciora.harness.benchmark.BenchmarkCounters;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SectionRenderDispatcher.RenderSection.class)
abstract class VanillaBenchmarkResidentMixin {
    @Inject(method = {"vertexBufferUploadCallback", "indexBufferUploadCallback"}, at = @At("RETURN"), require = 2)
    private void lucioraHarness$resident(CallbackInfo ci) {
        BenchmarkCounters.geometryUploaded();
    }
}
