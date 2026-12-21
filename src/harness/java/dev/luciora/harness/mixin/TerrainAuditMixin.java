package dev.luciora.harness.mixin;

import com.mojang.blaze3d.vertex.VertexSorting;
import dev.luciora.harness.TerrainAudit;
import net.minecraft.client.renderer.SectionBufferBuilderPack;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.core.SectionPos;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(value = SectionCompiler.class, priority = 900)
abstract class TerrainAuditMixin {
    @Inject(method = "compile", at = @At("RETURN"))
    private void lucioraHarness$faces(SectionPos pos, RenderSectionRegion region, VertexSorting sorting,
                                      SectionBufferBuilderPack buffers, CallbackInfoReturnable<SectionCompiler.Results> result) {
        if (Boolean.getBoolean("luciora.harness.scene") && System.getProperty("luciora.native.dir") != null
                && pos.minBlockX() == 0 && pos.minBlockY() == 128 && pos.minBlockZ() == 0) {
            TerrainAudit.inspect(region, result.getReturnValue());
        }
    }
}
