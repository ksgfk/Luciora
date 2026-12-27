package dev.luciora.harness.mixin;

import com.llamalad7.mixinextras.sugar.Local;
import dev.luciora.harness.CompileRaceBarrier;
import net.minecraft.client.renderer.SectionBufferBuilderPack;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection.SectionTask.SectionTaskResult;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(targets = "net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection$CompileTask")
abstract class CompileRaceBarrierMixin {
    @Shadow
    @Final
    private RenderSection this$1;

    @Inject(method = "doTask", at = @At(value = "INVOKE", target = "Ljava/util/Map;isEmpty()Z"))
    private void lucioraHarness$beforeEmptyPublish(SectionBufferBuilderPack buffers,
                                                   CallbackInfoReturnable<SectionTaskResult> ci,
                                                   @Local SectionCompiler.Results results) {
        if (results.renderedLayers.isEmpty()) {
            CompileRaceBarrier.awaitIfArmed(CompileRaceBarrier.Point.BEFORE_EMPTY_PUBLISH, this$1);
        }
    }

    @Inject(method = "doTask", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/chunk/SectionRenderDispatcher$RenderSection;addSectionBuffersToUberBuffer(Lnet/minecraft/client/renderer/chunk/ChunkSectionLayer;Lnet/minecraft/client/renderer/chunk/CompiledSectionMesh;Ljava/nio/ByteBuffer;Ljava/nio/ByteBuffer;)Z"))
    private void lucioraHarness$beforeUpload(SectionBufferBuilderPack buffers,
                                             CallbackInfoReturnable<SectionTaskResult> ci) {
        CompileRaceBarrier.awaitIfArmed(CompileRaceBarrier.Point.BEFORE_UPLOAD, this$1);
    }

    @Inject(method = "doTask", at = @At("RETURN"))
    private void lucioraHarness$afterTask(SectionBufferBuilderPack buffers,
                                          CallbackInfoReturnable<SectionTaskResult> ci) {
        CompileRaceBarrier.markCompleted(this$1);
    }
}
