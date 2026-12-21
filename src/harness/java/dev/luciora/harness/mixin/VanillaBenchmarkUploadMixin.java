package dev.luciora.harness.mixin;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import dev.luciora.harness.benchmark.BenchmarkCounters;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Mixin;

@Mixin(value = SectionRenderDispatcher.class, priority = 800)
abstract class VanillaBenchmarkUploadMixin {
    @WrapMethod(method = "uploadTerrainBuffersToGpu")
    private void lucioraHarness$upload(Operation<Void> original) {
        long start = System.nanoTime();
        original.call();
        BenchmarkCounters.uploaded(start);
    }
}
