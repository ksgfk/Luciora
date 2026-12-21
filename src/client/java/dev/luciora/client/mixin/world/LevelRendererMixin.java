package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.resource.GraphicsResourceAllocator;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import dev.luciora.client.SceneResources;
import dev.luciora.client.WorldScene;
import dev.luciora.client.world.DrawCapture;
import dev.luciora.client.world.DrawPolicy;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.resources.model.sprite.AtlasManager;
import net.minecraft.data.AtlasIds;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(LevelRenderer.class)
abstract class LevelRendererMixin {
    @Shadow @Final private AtlasManager atlasManager;
    @Shadow @Final private GameRenderer gameRenderer;
    @Unique private CameraRenderState luciora$camera;
    @Unique private boolean luciora$active;

    @Inject(method = "render", at = @At("HEAD"))
    private void luciora$begin(GraphicsResourceAllocator allocator, boolean outline, CameraRenderState camera,
                               GpuBufferSlice fog, boolean depth, CallbackInfo ci) {
        luciora$active = WorldScene.begin(camera, gameRenderer.mainCamera().getFov());
        luciora$camera = luciora$active ? camera : null;
    }

    @Inject(method = "extractSectionDrawGroups", at = @At(value = "FIELD", ordinal = 0,
            target = "Lnet/minecraft/client/renderer/LevelRenderer;visibleSections:Lit/unimi/dsi/fastutil/objects/ObjectArrayList;"))
    private void luciora$world(CallbackInfoReturnable<Integer> ci) {
        if (luciora$camera != null) {
            WorldScene.extract((LevelRenderer) (Object) this, luciora$camera, gameRenderer.useImprovedTransparency(),
                    SceneResources.id(atlasManager.getAtlasOrThrow(AtlasIds.BLOCKS).getTexture().texture()),
                    SceneResources.id(gameRenderer.lightmap().texture()));
            luciora$camera = null;
        }
    }

    @Inject(method = "render", at = @At(value = "INVOKE",
            target = "Lnet/minecraft/client/renderer/LevelRenderer;compileSections(Lnet/minecraft/client/renderer/state/level/CameraRenderState;)V"))
    private void luciora$worldEnded(CallbackInfo ci) {
        if (luciora$active) {
            DrawCapture.pop();
            SceneResources.GUARD.worldEnded();
            luciora$active = false;
        }
    }

    @Inject(method = "executeOutline", at = @At("HEAD"))
    private void luciora$outline(CallbackInfo ci) {
        DrawCapture.push(DrawPolicy.Scope.OUTLINE);
    }

    @Inject(method = "executeSeeThrough", at = @At("HEAD"))
    private void luciora$through(CallbackInfo ci) {
        DrawCapture.push(DrawPolicy.Scope.SEE_THROUGH);
    }

    @Inject(method = "executeAlwaysOnTop", at = @At("HEAD"))
    private void luciora$debug(CallbackInfo ci) {
        DrawCapture.push(DrawPolicy.Scope.ALWAYS_ON_TOP);
    }

    @Inject(method = {"executeOutline", "executeSeeThrough", "executeAlwaysOnTop"}, at = @At("RETURN"))
    private void luciora$restore(CallbackInfo ci) {
        DrawCapture.pop();
    }

    @Inject(method = "resetLevelRenderData", at = @At("HEAD"))
    private void luciora$reset(CallbackInfo ci) {
        WorldScene.reset();
    }
}
