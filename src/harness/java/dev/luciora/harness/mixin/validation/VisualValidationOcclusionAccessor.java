package dev.luciora.harness.mixin.validation;

import it.unimi.dsi.fastutil.longs.LongOpenHashSet;
import java.util.concurrent.Future;
import java.util.concurrent.atomic.AtomicBoolean;
import net.minecraft.client.renderer.SectionOcclusionGraph;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(SectionOcclusionGraph.class)
public interface VisualValidationOcclusionAccessor {
    @Accessor("needsFullUpdate")
    boolean lucioraHarness$needsFullUpdate();

    @Accessor("fullUpdateTask")
    Future<?> lucioraHarness$fullUpdateTask();

    @Accessor("needsFrustumUpdate")
    AtomicBoolean lucioraHarness$needsFrustumUpdate();

    @Accessor("loadedChunks")
    LongOpenHashSet lucioraHarness$loadedChunks();
}
