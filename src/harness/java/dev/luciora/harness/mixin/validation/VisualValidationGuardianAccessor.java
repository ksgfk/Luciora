package dev.luciora.harness.mixin.validation;

import net.minecraft.world.entity.monster.Guardian;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;
import org.spongepowered.asm.mixin.gen.Invoker;

@Mixin(Guardian.class)
public interface VisualValidationGuardianAccessor {
    @Invoker("setActiveAttackTarget")
    void lucioraHarness$setTarget(int id);
    @Accessor("clientSideAttackTime")
    void lucioraHarness$setAttackTime(int ticks);
}
