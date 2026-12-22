package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.BufferBuilder;
import com.mojang.blaze3d.vertex.ByteBufferBuilder;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(BufferBuilder.class)
public interface BufferBuilderAccessor {
    @Accessor("vertices")
    int luciora$vertices();

    @Accessor("vertices")
    void luciora$vertices(int count);

    @Accessor("buffer")
    ByteBufferBuilder luciora$buffer();
}
