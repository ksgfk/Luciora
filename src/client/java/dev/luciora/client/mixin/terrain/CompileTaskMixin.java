package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.llamalad7.mixinextras.sugar.Local;
import dev.luciora.client.terrain.SectionTicket;
import net.minecraft.client.renderer.SectionBufferBuilderPack;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.client.renderer.chunk.SectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection.SectionTask.SectionTaskResult;
import net.minecraft.client.renderer.chunk.TranslucencyPointOfView;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(targets = "net.minecraft.client.renderer.chunk.SectionRenderDispatcher$RenderSection$CompileTask")
abstract class CompileTaskMixin {
    @Shadow
    @Final
    private RenderSection this$1;

    @Shadow
    @Final
    private long startTimeNs;

    @Unique
    private SectionTicket luciora$ticket;

    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$captureTicket(RenderSection owner, RenderSectionRegion region, boolean isRecompile, CallbackInfo ci) {
        luciora$ticket = ((SectionTicket.Slot) (Object) owner).luciora$beginCompile();
    }

    @Inject(method = "doTask", at = @At("HEAD"), cancellable = true)
    private void luciora$checkBeforeCompile(SectionBufferBuilderPack buffers, CallbackInfoReturnable<SectionTaskResult> ci) {
        if (luciora$ticket == null) {
            return;
        }
        var slot = (SectionTicket.Slot) (Object) this$1;
        var dispatcher = slot.luciora$dispatcher();
        dispatcher.lock();
        try {
            if (((SectionTaskAccessor) this).luciora$isCancelled() || !slot.luciora$isCurrentCompile(luciora$ticket)) {
                ci.setReturnValue(SectionTaskResult.CANCELLED);
            }
        } finally {
            dispatcher.unlock();
        }
    }

    @WrapOperation(method = "doTask", at = @At(value = "NEW", target = "(Lnet/minecraft/client/renderer/chunk/TranslucencyPointOfView;Lnet/minecraft/client/renderer/chunk/SectionCompiler$Results;J)Lnet/minecraft/client/renderer/chunk/CompiledSectionMesh;"))
    private CompiledSectionMesh luciora$tagMesh(TranslucencyPointOfView pov, SectionCompiler.Results results, long start, Operation<CompiledSectionMesh> original) {
        var mesh = original.call(pov, results, start);
        if (luciora$ticket != null) {
            ((SectionTicket.Carrier) (Object) mesh).luciora$setTicket(luciora$ticket);
        }
        return mesh;
    }

    @Inject(method = "doTask", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/chunk/SectionRenderDispatcher$RenderSection;setSectionMesh(Lnet/minecraft/client/renderer/chunk/SectionMesh;)Lnet/minecraft/client/renderer/chunk/SectionMesh;"), cancellable = true)
    private void luciora$publishEmptyChecked(SectionBufferBuilderPack buffers, CallbackInfoReturnable<SectionTaskResult> ci,
                                             @Local SectionCompiler.Results results,
                                             @Local CompiledSectionMesh compiledSectionMesh) {
        var slot = (SectionTicket.Slot) (Object) this$1;
        var dispatcher = slot.luciora$dispatcher();
        dispatcher.lock();
        try {
            if (((SectionTaskAccessor) this).luciora$isCancelled() || (luciora$ticket != null && !slot.luciora$isCurrentCompile(luciora$ticket))) {
                slot.luciora$rejectMesh(compiledSectionMesh);
                ci.setReturnValue(SectionTaskResult.CANCELLED);
                return;
            }
            SectionMesh next = results.blockEntities.isEmpty() ? CompiledSectionMesh.EMPTY : compiledSectionMesh;
            slot.luciora$publishEmpty(next, luciora$ticket, startTimeNs);
            if (next == CompiledSectionMesh.EMPTY) {
                compiledSectionMesh.close();
            }
            ci.setReturnValue(SectionTaskResult.SUCCESSFUL);
        } finally {
            dispatcher.unlock();
        }
    }
}
