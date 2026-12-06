package dev.luciora.harness.mixin.validation;

import net.minecraft.client.SectionUpdateTracker;
import net.minecraft.client.renderer.extract.LevelExtractor;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(LevelExtractor.class)
public interface VisualValidationSectionTrackerAccessor {
    @Accessor("sectionUpdateTracker")
    SectionUpdateTracker lucioraHarness$sectionUpdateTracker();
}
