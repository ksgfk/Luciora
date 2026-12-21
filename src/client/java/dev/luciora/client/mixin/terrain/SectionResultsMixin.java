package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.SectionGeometry;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;

@Mixin(SectionCompiler.Results.class)
abstract class SectionResultsMixin implements SectionGeometry.Result {
    @Unique
    private SectionGeometry luciora$geometry;

    @Override
    public void luciora$setGeometry(SectionGeometry geometry) {
        luciora$geometry = geometry;
    }

    @Override
    public SectionGeometry luciora$geometry() {
        return luciora$geometry;
    }
}
