package dev.luciora.harness.mixin;

import dev.luciora.harness.HarnessMode;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.vertex.VertexSorting;
import org.spongepowered.asm.mixin.injection.At;
import dev.luciora.harness.TerrainAudit;
import net.minecraft.client.renderer.SectionBufferBuilderPack;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.core.SectionPos;
import org.spongepowered.asm.mixin.Mixin;

@Mixin(targets = "net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection$CompileTask")
abstract class TerrainAuditMixin {
    @WrapOperation(method = "doTask", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/chunk/SectionCompiler;compile(Lnet/minecraft/core/SectionPos;"
                    + "Lnet/minecraft/client/renderer/chunk/RenderSectionRegion;Lcom/mojang/blaze3d/vertex/VertexSorting;"
                    + "Lnet/minecraft/client/renderer/SectionBufferBuilderPack;)Lnet/minecraft/client/renderer/chunk/SectionCompiler$Results;"))
    private SectionCompiler.Results lucioraHarness$mesh(SectionCompiler compiler, SectionPos pos, RenderSectionRegion region,
            VertexSorting sorting, SectionBufferBuilderPack buffers, Operation<SectionCompiler.Results> original) {
        var result = original.call(compiler, pos, region, sorting, buffers);
        if (Boolean.getBoolean("luciora.harness.scene") && HarnessMode.NATIVE
                && pos.minBlockX() == 0 && pos.minBlockY() == 128 && pos.minBlockZ() == 0) {
            TerrainAudit.inspect(region, result);
        }
        return result;
    }
}
