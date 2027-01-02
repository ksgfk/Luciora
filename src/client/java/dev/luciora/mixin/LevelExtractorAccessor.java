package dev.luciora.mixin;

import dev.luciora.render.FrameOrchestrator;
import java.util.Deque;
import net.minecraft.client.renderer.extract.LevelExtractor;
import net.minecraft.gizmos.SimpleGizmoCollector;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(LevelExtractor.class)
public interface LevelExtractorAccessor extends FrameOrchestrator.LevelAccess {
    @Override @Accessor("transientBlockQueue") Deque<?> luciora$transientBlocks();
    @Override @Accessor("mainThreadGizmos") SimpleGizmoCollector luciora$mainThreadGizmos();
}
