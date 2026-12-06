package dev.luciora.harness.mixin.validation;

import net.minecraft.world.level.block.entity.TheEndGatewayBlockEntity;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(TheEndGatewayBlockEntity.class)
public interface VisualValidationGatewayAccessor {
    @Accessor("age")
    void lucioraHarness$age(long value);
    @Accessor("teleportCooldown")
    void lucioraHarness$cooldown(int value);
}
