package dev.raynium.client.mixin.world;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.framegraph.FramePass;
import dev.raynium.client.pipeline.IsolatedWorldGraph;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(FrameGraphBuilder.Pass.class)
abstract class WorldPassDependencyMixin {
    @Inject(method = "requires", at = @At("HEAD"), cancellable = true)
    private void raynium$orderThroughOmittedPass(FramePass predecessor, CallbackInfo ci) {
        if (predecessor instanceof IsolatedWorldGraph.OmittedPass omitted) {
            omitted.orderBefore((FramePass)(Object)this);
            ci.cancel();
        }
    }
}
