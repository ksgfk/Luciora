package dev.luciora.client.mixin.terrain;

import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(RenderSection.class)
public interface RenderSectionAccessor {
    @Accessor("uploadedTime")
    long luciora$uploadedTime();
}
