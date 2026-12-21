package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.sodium.CompactTags;
import dev.luciora.client.terrain.sodium.SodiumBuild;
import net.caffeinemc.mods.sodium.client.render.chunk.vertex.builder.ChunkMeshBufferBuilder;
import net.caffeinemc.mods.sodium.client.render.chunk.vertex.format.ChunkVertexEncoder;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(ChunkMeshBufferBuilder.class)
abstract class SodiumBuilderMixin implements CompactTags.Builder {
    @Unique private final CompactTags luciora$tags = new CompactTags();

    @Override
    public CompactTags luciora$tags() {
        return luciora$tags;
    }

    @Inject(method = "start", at = @At("HEAD"))
    private void luciora$reset(CallbackInfo ci) {
        luciora$tags.reset();
    }

    @Inject(method = "push([Lnet/caffeinemc/mods/sodium/client/render/chunk/vertex/format/ChunkVertexEncoder$Vertex;I)V", at = @At("RETURN"))
    private void luciora$push(ChunkVertexEncoder.Vertex[] vertices, int materialBits, CallbackInfo ci) {
        SodiumBuild.CURRENT.get().push(luciora$tags, vertices);
    }
}
