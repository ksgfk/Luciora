package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.VertexFormat;
import net.minecraft.client.renderer.StagedVertexBuffer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(StagedVertexBuffer.Draw.class)
public interface StagedDrawAccessor {
    @Accessor("format")
    VertexFormat luciora$format();

    @Accessor("vertexCount")
    int luciora$vertexCount();
}
