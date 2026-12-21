package dev.luciora.harness.mixin;

import dev.luciora.harness.SodiumTerrainAudit;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.ChunkBuildContext;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.ChunkBuildOutput;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.tasks.ChunkBuilderMeshingTask;
import net.caffeinemc.mods.sodium.client.util.task.CancellationToken;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(ChunkBuilderMeshingTask.class)
abstract class SodiumTerrainAuditMixin {
    @Inject(method = "execute(Lnet/caffeinemc/mods/sodium/client/render/chunk/compile/ChunkBuildContext;"
            + "Lnet/caffeinemc/mods/sodium/client/util/task/CancellationToken;)Lnet/caffeinemc/mods/sodium/client/render/chunk/compile/ChunkBuildOutput;",
            at = @At("RETURN"), require = 1)
    private void lucioraHarness$mesh(ChunkBuildContext context, CancellationToken token, CallbackInfoReturnable<ChunkBuildOutput> result) {
        var output = result.getReturnValue();
        if (Boolean.getBoolean("luciora.harness.scene") && System.getProperty("luciora.native.dir") != null && output != null
                && output.section.getOriginX() == 0 && output.section.getOriginY() == 128 && output.section.getOriginZ() == 0) {
            SodiumTerrainAudit.inspect(context.cache.getWorldSlice(), output);
        }
    }
}
