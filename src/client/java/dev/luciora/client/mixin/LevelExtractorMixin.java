package dev.luciora.client.mixin;

import java.util.Deque;
import net.minecraft.client.renderer.extract.LevelExtractor;
import net.minecraft.gizmos.SimpleGizmoCollector;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(LevelExtractor.class)
public interface LevelExtractorMixin {
    @Accessor("transientBlockQueue") Deque<?> luciora$transientBlocks();
    @Accessor("mainThreadGizmos") SimpleGizmoCollector luciora$mainThreadGizmos();
}
