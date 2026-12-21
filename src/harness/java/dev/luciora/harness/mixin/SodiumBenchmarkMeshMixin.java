package dev.luciora.harness.mixin;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import dev.luciora.harness.benchmark.BenchmarkCounters;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.ChunkBuildContext;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.ChunkBuildOutput;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.tasks.ChunkBuilderMeshingTask;
import net.caffeinemc.mods.sodium.client.util.task.CancellationToken;
import org.spongepowered.asm.mixin.Mixin;

@Mixin(value = ChunkBuilderMeshingTask.class, priority = 800)
abstract class SodiumBenchmarkMeshMixin {
    @WrapMethod(method = "execute(Lnet/caffeinemc/mods/sodium/client/render/chunk/compile/ChunkBuildContext;"
            + "Lnet/caffeinemc/mods/sodium/client/util/task/CancellationToken;)Lnet/caffeinemc/mods/sodium/client/render/chunk/compile/ChunkBuildOutput;")
    private ChunkBuildOutput lucioraHarness$mesh(ChunkBuildContext context, CancellationToken token, Operation<ChunkBuildOutput> original) {
        long start = BenchmarkCounters.begin();
        var result = original.call(context, token);
        long cpu = BenchmarkCounters.elapsed(start);
        int faces = -1;
        if (result != null) {
            faces = 0;
            for (var mesh : result.meshes.values()) {
                faces += mesh.getVertexData().getLength() / 80;
            }
        }
        BenchmarkCounters.end(cpu, faces);
        return result;
    }
}
