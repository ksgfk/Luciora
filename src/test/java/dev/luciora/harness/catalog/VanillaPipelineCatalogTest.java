package dev.luciora.harness.catalog;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.bridge.TestPipelines;
import net.minecraft.client.gui.GuiPipeline;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.client.renderer.pipeline.variant.ItemRenderPipelineVariant;
import org.junit.jupiter.api.Test;

class VanillaPipelineCatalogTest {
    @Test
    void itemVariantsHaveDifferentProgramIdentities() {
        var catalog = VanillaPipelineCatalog.create();
        var plain = catalog.require(RenderPipelines.item(new RenderPipelines.ItemParameters(ItemRenderPipelineVariant.CUTOUT, null)));
        var glint = catalog.require(RenderPipelines.item(new RenderPipelines.ItemParameters(ItemRenderPipelineVariant.CUTOUT_GLINT, null)));
        var special = catalog.require(RenderPipelines.item(new RenderPipelines.ItemParameters(ItemRenderPipelineVariant.CUTOUT_GLINT_SPECIAL, null)));
        assertNotEquals(plain.pipeline().getLocation(), glint.pipeline().getLocation());
        assertNotEquals(plain.pipeline().getLocation(), special.pipeline().getLocation());
        assertNotEquals(plain.id(), glint.id());
        assertNotEquals(glint.id(), special.id());
        assertNotEquals(plain.identity(), glint.identity());
        assertNotEquals(glint.identity(), special.identity());
    }
    @Test
    void everyRegisteredPipelineAndOitFieldHasStableCatalogEntry() {
        var first = VanillaPipelineCatalog.create();
        var second = VanillaPipelineCatalog.create();
        RenderPipelines.staticPipelinesToPrecompile().forEach(key -> assertFalse(first.require(key.pipeline()).optional()));
        assertTrue(first.entries().stream().anyMatch(entry -> entry.pipeline().getShaderDefines().flags().contains("OIT_ACCUMULATE")));
        assertEquals(first.entries(), second.entries());
    }
    @Test
    void unknownPipelineCannotAliasAnExistingName() {
        var catalog = VanillaPipelineCatalog.create();
        var imitation = TestPipelines.copy(GuiPipeline.DEFAULT.pipeline()).withLocation("pipeline/gui").build();
        assertThrows(IllegalArgumentException.class, () -> catalog.require(imitation));
    }
}
