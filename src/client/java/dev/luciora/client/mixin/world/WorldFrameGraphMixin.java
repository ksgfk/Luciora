package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import dev.luciora.client.pipeline.WorldFrameGraph;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(FrameGraphBuilder.class)
abstract class WorldFrameGraphMixin implements WorldFrameGraph.Owner {
    @Unique
    private WorldFrameGraph luciora$world;

    @Override
    public WorldFrameGraph luciora$worldGraph() {
        if (luciora$world == null)
            luciora$world = new WorldFrameGraph((FrameGraphBuilder)(Object)this);
        return luciora$world;
    }

    @Inject(method = "assignResourceLifetimes", at = @At("RETURN"))
    private void luciora$assignWorldTargets(CallbackInfo ci) {
        if (luciora$world != null)
            luciora$world.bindLocalAttachments();
    }
}
