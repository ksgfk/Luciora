package dev.luciora.harness.mixin;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.mojang.blaze3d.vertex.VertexSorting;
import dev.luciora.harness.benchmark.BenchmarkCounters;
import net.minecraft.client.renderer.SectionBufferBuilderPack;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.core.SectionPos;
import org.spongepowered.asm.mixin.Mixin;

@Mixin(value = SectionCompiler.class, priority = 800)
abstract class VanillaBenchmarkMeshMixin {
    @WrapMethod(method = "compile")
    private SectionCompiler.Results lucioraHarness$mesh(SectionPos pos, RenderSectionRegion region, VertexSorting sorting,
                                                       SectionBufferBuilderPack buffers, Operation<SectionCompiler.Results> original) {
        long start = BenchmarkCounters.begin();
        var result = original.call(pos, region, sorting, buffers);
        long cpu = BenchmarkCounters.elapsed(start);
        int faces = 0;
        for (var mesh : result.renderedLayers.values()) {
            faces += mesh.drawState().vertexCount() / 4;
        }
        BenchmarkCounters.end(cpu, faces);
        return result;
    }
}
