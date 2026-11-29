package dev.raynium.harness.mixin.validation;

import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import net.minecraft.client.renderer.StagedVertexBuffer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(StagedVertexBuffer.Draw.class)
public interface VisualValidationStagedDrawAccessor {
    @Accessor("primitiveTopology")
    PrimitiveTopology rayniumHarness$primitiveTopology();
}
