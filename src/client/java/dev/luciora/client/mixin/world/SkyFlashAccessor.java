package dev.luciora.client.mixin.world;

import net.minecraft.client.multiplayer.ClientLevel;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Invoker;

@Mixin(ClientLevel.class)
public interface SkyFlashAccessor {
    @Invoker("getSkyFlashTime")
    int luciora$skyFlashTime();
}
