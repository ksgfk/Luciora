package dev.raynium.worldprobe.mixin;

import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.raynium.client.pipeline.WorldAttachment;
import dev.raynium.client.pipeline.WorldViewState;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.renderpearl.WorldFrameData;
import dev.raynium.worldprobe.WorldIntegrationProbe;
import java.lang.foreign.MemorySegment;
import java.util.Map;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.gen.Accessor;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Coerce;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(value = RayniumGpuDevice.class, remap = false)
abstract class WorldNodeProbeMixin {
    @Inject(method = "recordWorldNode", at = @At("HEAD"))
    private void rayniumProbe$inspect(RenderPassDescriptor main, Map<WorldAttachment, GpuTexture> attachments,
                                      WorldFrameData view, int flags, Runnable stages, CallbackInfo ci) {
        WorldIntegrationProbe.world(main, attachments, (WorldViewState)view, flags);
    }
}

@Mixin(targets = "dev.raynium.client.renderpearl.WorldFrameRecording", remap = false)
abstract class CapturedWorldDrawProbeMixin {
    @Shadow
    private int queue;

    @Inject(method = "addItem", at = @At("TAIL"))
    private void rayniumProbe$draw(int kind, int index, @Coerce Object origin, CallbackInfo ci) {
        WorldIntegrationProbe.capturedDraw(queue, kind);
    }

    @Inject(method = "instances", at = @At("TAIL"))
    private void rayniumProbe$instance(@Coerce Object pipeline, long uploadOffset, int count, int stride, int runs,
                                       int x, int y, int width, int height, int bindings, byte[] push, int pushBytes,
                                       CallbackInfoReturnable<MemorySegment> cir) {
        WorldIntegrationProbe.capturedInstance(queue, ((ProbePipelineAccessor)pipeline).rayniumProbe$instancedMode());
    }
}

@Mixin(targets = "dev.raynium.client.renderpearl.RayniumPipeline", remap = false)
interface ProbePipelineAccessor {
    @Accessor("instancedMode")
    String rayniumProbe$instancedMode();
}
