package dev.raynium.harness.mixin.validation;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import dev.raynium.harness.validation.VisualValidation;
import java.util.concurrent.atomic.AtomicInteger;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;

@Mixin(SectionRenderDispatcher.class)
abstract class VisualValidationTerrainTasksMixin implements VisualValidation.TerrainTasks {
    @Unique
    private final AtomicInteger rayniumHarness$activeTerrainTasks = new AtomicInteger();

    @Override
    public boolean rayniumHarness$hasActiveTerrainTasks() {
        return rayniumHarness$activeTerrainTasks.get() != 0;
    }

    @WrapMethod(method = "runTask")
    private void rayniumHarness$trackTerrainTask(Operation<Void> original) {
        rayniumHarness$activeTerrainTasks.incrementAndGet();
        try {
            original.call();
        } finally {
            rayniumHarness$activeTerrainTasks.decrementAndGet();
        }
    }
}
