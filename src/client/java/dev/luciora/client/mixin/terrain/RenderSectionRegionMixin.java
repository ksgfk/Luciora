package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.ModifyExpressionValue;
import dev.luciora.client.terrain.SectionClimate;
import dev.luciora.client.terrain.TerrainMaterials;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.chunk.SectionCopy;
import net.minecraft.world.level.CardinalLighting;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(RenderSectionRegion.class)
abstract class RenderSectionRegionMixin implements TerrainMaterials.Region {
    @Unique
    private static final CardinalLighting LUCIORA_NEUTRAL = new CardinalLighting(1, 1, 1, 1, 1, 1);
    @Unique
    private TerrainMaterials luciora$materials;

    @Unique
    private SectionClimate luciora$climate;

    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$snapshot(ClientLevel level, int x, int y, int z, SectionCopy[] sections, CallbackInfo ci) {
        if (luciora$materials != null) {
            int radius = RenderSectionRegion.RADIUS;
            luciora$climate = new SectionClimate(level, x + radius, y + radius, z + radius);
        }
    }

    @Override
    public SectionClimate luciora$climate() {
        return luciora$climate;
    }

    @ModifyExpressionValue(method = "<init>", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/multiplayer/ClientLevel;cardinalLighting()Lnet/minecraft/world/level/CardinalLighting;"))
    private CardinalLighting luciora$directionalLight(CardinalLighting original) {
        luciora$materials = TerrainMaterials.current();
        return luciora$materials == null ? original : LUCIORA_NEUTRAL;
    }

    @Override
    public TerrainMaterials luciora$materials() {
        return luciora$materials;
    }
}
