package dev.raynium.harness.mixin.validation;

import it.unimi.dsi.fastutil.longs.LongOpenHashSet;
import java.util.concurrent.Future;
import java.util.concurrent.atomic.AtomicBoolean;
import net.minecraft.client.renderer.SectionOcclusionGraph;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(SectionOcclusionGraph.class)
public interface VisualValidationOcclusionAccessor {
    @Accessor("needsFullUpdate")
    boolean rayniumHarness$needsFullUpdate();

    @Accessor("fullUpdateTask")
    Future<?> rayniumHarness$fullUpdateTask();

    @Accessor("needsFrustumUpdate")
    AtomicBoolean rayniumHarness$needsFrustumUpdate();

    @Accessor("loadedChunks")
    LongOpenHashSet rayniumHarness$loadedChunks();
}
