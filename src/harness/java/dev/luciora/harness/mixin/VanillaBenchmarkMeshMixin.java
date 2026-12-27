package dev.luciora.harness.mixin;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.mojang.blaze3d.vertex.VertexSorting;
import dev.luciora.harness.benchmark.BenchmarkCounters;
import net.minecraft.client.renderer.SectionBufferBuilderPack;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;
import net.minecraft.core.SectionPos;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(targets = "net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection$CompileTask")
abstract class VanillaBenchmarkMeshMixin {
    @Inject(method = "<init>", at = @At("RETURN"))
    private void lucioraHarness$scheduled(RenderSection owner, RenderSectionRegion region, boolean isRecompile, CallbackInfo ci) {
        BenchmarkCounters.scheduled(owner.getSectionNode());
    }
    @WrapOperation(method = "doTask", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/chunk/SectionCompiler;compile(Lnet/minecraft/core/SectionPos;Lnet/minecraft/client/renderer/chunk/RenderSectionRegion;Lcom/mojang/blaze3d/vertex/VertexSorting;Lnet/minecraft/client/renderer/SectionBufferBuilderPack;)Lnet/minecraft/client/renderer/chunk/SectionCompiler$Results;"))
    private SectionCompiler.Results lucioraHarness$mesh(SectionCompiler compiler, SectionPos pos, RenderSectionRegion region, VertexSorting sorting, SectionBufferBuilderPack buffers, Operation<SectionCompiler.Results> original) {
        long start = BenchmarkCounters.begin();
        var result = original.call(compiler, pos, region, sorting, buffers);
        long cpu = BenchmarkCounters.elapsed(start);
        int faces = 0;
        for (var mesh : result.renderedLayers.values()) {
            faces += mesh.drawState().vertexCount() / 4;
        }
        BenchmarkCounters.end(cpu, faces);
        BenchmarkCounters.completed(pos.asLong());
        return result;
    }
}
