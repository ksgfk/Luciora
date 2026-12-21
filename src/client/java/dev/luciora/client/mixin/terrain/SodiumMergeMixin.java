package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.sodium.SodiumBuild;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.ChunkBuildBuffers;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.buffers.ChunkModelBuilder;
import net.caffeinemc.mods.sodium.client.render.chunk.data.BuiltSectionMeshParts;
import net.caffeinemc.mods.sodium.client.render.chunk.terrain.DefaultTerrainRenderPasses;
import net.caffeinemc.mods.sodium.client.render.chunk.terrain.TerrainRenderPass;
import net.caffeinemc.mods.sodium.client.render.chunk.translucent_sorting.bsp_tree.UpdatedQuadsList;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(ChunkBuildBuffers.class)
abstract class SodiumMergeMixin {
    @Shadow public abstract ChunkModelBuilder get(TerrainRenderPass pass);

    @Inject(method = "createMesh", at = @At("RETURN"))
    private void luciora$merge(TerrainRenderPass pass, int visible, boolean forceUnassigned, boolean reordered,
                               CallbackInfoReturnable<BuiltSectionMeshParts> result) {
        SodiumBuild.CURRENT.get().attach(get(pass), result.getReturnValue(), forceUnassigned && !reordered, null);
    }

    @Inject(method = "createModifiedTranslucentMesh", at = @At("RETURN"))
    private void luciora$update(UpdatedQuadsList updates, CallbackInfoReturnable<BuiltSectionMeshParts> result) {
        SodiumBuild.CURRENT.get().attach(get(DefaultTerrainRenderPasses.TRANSLUCENT), result.getReturnValue(), true, updates);
    }
}
