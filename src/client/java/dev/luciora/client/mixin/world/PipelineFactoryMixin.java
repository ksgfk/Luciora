package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import dev.luciora.client.world.Pipelines;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.client.renderer.pipeline.variant.BlockRenderPipelineVariant;
import net.minecraft.client.renderer.pipeline.variant.ItemRenderPipelineVariant;
import net.minecraft.client.renderer.pipeline.variant.ParticleRenderPipelineVariant;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(RenderPipelines.class)
abstract class PipelineFactoryMixin {
    @Inject(method = "terrain", at = @At("RETURN"))
    private static void luciora$terrain(RenderPipelines.TerrainParameters params, CallbackInfoReturnable<RenderPipeline> result) {
        Pipelines.terrain(result.getReturnValue(), params.variant());
    }

    @Inject(method = "entity", at = @At("RETURN"))
    private static void luciora$entity(RenderPipelines.EntityParameters params, CallbackInfoReturnable<RenderPipeline> result) {
        Pipelines.entity(result.getReturnValue(), params.variant());
    }

    @Inject(method = "block", at = @At("RETURN"))
    private static void luciora$block(RenderPipelines.BlockParameters params, CallbackInfoReturnable<RenderPipeline> result) {
        Pipelines.factory(result.getReturnValue(), BlockRenderPipelineVariant.values().stream().anyMatch(v -> v == params.variant()), params.variant().supportsOit(), false, true);
    }

    @Inject(method = "item", at = @At("RETURN"))
    private static void luciora$item(RenderPipelines.ItemParameters params, CallbackInfoReturnable<RenderPipeline> result) {
        Pipelines.factory(result.getReturnValue(), ItemRenderPipelineVariant.values().stream().anyMatch(v -> v == params.variant()), params.variant().supportsOit(), true, true);
    }

    @Inject(method = "particle", at = @At("RETURN"))
    private static void luciora$particle(RenderPipelines.ParticleParameters params, CallbackInfoReturnable<RenderPipeline> result) {
        var variant = params.variant();
        Pipelines.factory(result.getReturnValue(), variant == ParticleRenderPipelineVariant.OPAQUE || variant == ParticleRenderPipelineVariant.TRANSLUCENT, variant.supportsOit(), false, true);
    }

    @Inject(method = "entityShadow", at = @At("RETURN"))
    private static void luciora$shadow(CallbackInfoReturnable<RenderPipeline> result) {
        Pipelines.factory(result.getReturnValue(), true, true, false, false);
    }

    @Inject(method = "crumbling", at = @At("RETURN"))
    private static void luciora$crumbling(OitStage stage, CallbackInfoReturnable<RenderPipeline> result) {
        Pipelines.crumbling(result.getReturnValue(), stage == null);
    }

    @Inject(method = {"beaconBeam", "text", "additiveVisualEffect", "lines", "debugPrimitive", "worldBorder", "blitClouds"}, at = @At("RETURN"))
    private static void luciora$effect(CallbackInfoReturnable<RenderPipeline> result) {
        Pipelines.factory(result.getReturnValue(), false, true, false, false);
    }
}
