package dev.luciora.client.mixin.terrain;

import java.util.Collection;

import dev.luciora.client.terrain.sodium.RegionSections;
import dev.luciora.client.terrain.sodium.TagHeap;
import net.caffeinemc.mods.sodium.client.render.chunk.UniformBufferManager;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.BuilderTaskOutput;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.ChunkBuildOutput;
import net.caffeinemc.mods.sodium.client.render.chunk.region.RenderRegion;
import net.caffeinemc.mods.sodium.client.render.chunk.region.RenderRegionManager;
import net.caffeinemc.mods.sodium.client.render.chunk.terrain.DefaultTerrainRenderPasses;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.ModifyArgs;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.invoke.arg.Args;

@Mixin(RenderRegionManager.class)
abstract class SodiumUploadMixin {
    @Unique private final TagHeap luciora$heap = new TagHeap();
    private static final String LUCIORA_UPLOAD = "uploadResults(Lnet/caffeinemc/mods/sodium/client/render/chunk/region/RenderRegion;Ljava/util/Collection;"
            + "Lnet/caffeinemc/mods/sodium/client/render/chunk/UniformBufferManager;)V";

    @ModifyArgs(method = LUCIORA_UPLOAD, at = @At(value = "INVOKE",
            target = "Lnet/caffeinemc/mods/sodium/client/render/chunk/UniformBufferManager;writeMeshTimes(III)V"))
    private void luciora$fade(Args args, RenderRegion region, Collection<BuilderTaskOutput> results, UniformBufferManager uniforms) {
        int section = args.get(1);
        int relative = args.get(2);
        ((RegionSections.Region) region).luciora$sections().fade(section, relative < 0 ? 0 : region.getCreationTime() + relative);
    }

    @Inject(method = "uploadResults(Ljava/util/Collection;Lnet/caffeinemc/mods/sodium/client/render/chunk/UniformBufferManager;)V",
            at = @At("RETURN"))
    private void luciora$upload(Collection<BuilderTaskOutput> results, UniformBufferManager uniforms, CallbackInfo ci) {
        var batch = luciora$heap.new Batch();
        for (var result : results) {
            if (result instanceof ChunkBuildOutput build) {
                for (var pass : DefaultTerrainRenderPasses.ALL) {
                    var mesh = build.getMesh(pass);
                    if (mesh != null) {
                        var storage = (TagHeap.Storage) result.section.getRegion().getStorage(pass);
                        batch.add(storage.luciora$slots(), result.section.getSectionIndex(), (TagHeap.Mesh) mesh);
                    }
                }
            }
        }
        batch.upload();
    }

    @Inject(method = "update", at = @At("RETURN"))
    private void luciora$trim(CallbackInfo ci) {
        luciora$heap.trim();
    }

    @Inject(method = "delete", at = @At("RETURN"))
    private void luciora$close(CallbackInfo ci) {
        luciora$heap.close();
    }
}
