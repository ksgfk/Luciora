package dev.luciora.client.mixin.terrain;

import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection.SectionTask;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(SectionTask.class)
public interface SectionTaskAccessor {
    @Accessor("isCancelled")
    boolean luciora$isCancelled();
}
