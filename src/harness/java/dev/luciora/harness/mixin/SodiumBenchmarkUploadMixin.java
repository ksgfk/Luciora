package dev.luciora.harness.mixin;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import dev.luciora.harness.benchmark.BenchmarkCounters;

import java.util.Collection;

import net.caffeinemc.mods.sodium.client.render.chunk.UniformBufferManager;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.BuilderTaskOutput;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.ChunkBuildOutput;
import net.caffeinemc.mods.sodium.client.render.chunk.region.RenderRegionManager;
import org.spongepowered.asm.mixin.Mixin;

@Mixin(value = RenderRegionManager.class, priority = 800)
abstract class SodiumBenchmarkUploadMixin {
    @WrapMethod(method = "uploadResults(Ljava/util/Collection;Lnet/caffeinemc/mods/sodium/client/render/chunk/UniformBufferManager;)V")
    private void lucioraHarness$upload(Collection<BuilderTaskOutput> results, UniformBufferManager uniforms, Operation<Void> original) {
        long start = System.nanoTime();
        original.call(results, uniforms);
        BenchmarkCounters.uploaded(start);
        for (var result : results) {
            if (result instanceof ChunkBuildOutput) {
                BenchmarkCounters.geometryUploaded();
                break;
            }
        }
    }
}
