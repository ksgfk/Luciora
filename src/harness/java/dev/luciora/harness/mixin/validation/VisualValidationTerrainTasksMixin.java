package dev.luciora.harness.mixin.validation;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import dev.luciora.harness.validation.VisualValidation;
import java.util.concurrent.atomic.AtomicInteger;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;

@Mixin(SectionRenderDispatcher.class)
abstract class VisualValidationTerrainTasksMixin implements VisualValidation.TerrainTasks {
    @Unique
    private final AtomicInteger lucioraHarness$activeTerrainTasks = new AtomicInteger();

    @Override
    public boolean lucioraHarness$hasActiveTerrainTasks() {
        return lucioraHarness$activeTerrainTasks.get() != 0;
    }

    @WrapMethod(method = "runTask")
    private void lucioraHarness$trackTerrainTask(Operation<Void> original) {
        lucioraHarness$activeTerrainTasks.incrementAndGet();
        try {
            original.call();
        } finally {
            lucioraHarness$activeTerrainTasks.decrementAndGet();
        }
    }
}
