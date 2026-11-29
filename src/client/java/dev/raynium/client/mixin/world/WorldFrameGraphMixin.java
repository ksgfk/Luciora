package dev.raynium.client.mixin.world;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import dev.raynium.client.pipeline.WorldFrameGraph;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(FrameGraphBuilder.class)
abstract class WorldFrameGraphMixin implements WorldFrameGraph.Owner {
    @Unique
    private WorldFrameGraph raynium$world;

    @Override
    public WorldFrameGraph raynium$worldGraph() {
        if (raynium$world == null)
            raynium$world = new WorldFrameGraph((FrameGraphBuilder)(Object)this);
        return raynium$world;
    }

    @Inject(method = "assignResourceLifetimes", at = @At("RETURN"))
    private void raynium$assignWorldTargets(CallbackInfo ci) {
        if (raynium$world != null)
            raynium$world.bindLocalAttachments();
    }
}
