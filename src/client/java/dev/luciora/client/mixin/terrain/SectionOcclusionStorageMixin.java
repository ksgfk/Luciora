package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.SectionOcclusionFix;
import net.minecraft.client.renderer.SectionOcclusionGraph;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;

@Mixin(SectionOcclusionGraph.GraphStorage.class)
abstract class SectionOcclusionStorageMixin implements SectionOcclusionFix.Storage<SectionOcclusionGraph.Node> {
    @Unique
    private final SectionOcclusionFix.Dependencies<SectionOcclusionGraph.Node> luciora$dependencies =
        new SectionOcclusionFix.Dependencies<>();

    @Override
    public SectionOcclusionFix.Dependencies<SectionOcclusionGraph.Node> luciora$dependencies() {
        return luciora$dependencies;
    }
}
