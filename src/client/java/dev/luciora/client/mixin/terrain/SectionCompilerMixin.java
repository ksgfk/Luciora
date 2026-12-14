package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.sugar.Local;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import dev.luciora.client.terrain.MeshPayload;
import dev.luciora.client.terrain.PayloadOwner;
import dev.luciora.client.terrain.SectionPayload;
import dev.luciora.client.terrain.TerrainCapture;
import dev.luciora.client.terrain.TerrainMaterials;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.core.SectionPos;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(SectionCompiler.class)
abstract class SectionCompilerMixin {
    @Unique
    private long luciora$epoch;
    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$generation(CallbackInfo ci) {
        luciora$epoch = TerrainCapture.epoch();
    }
    @Inject(method = "compile", at = @At("RETURN"))
    private void luciora$capture(CallbackInfoReturnable<SectionCompiler.Results> cir, @Local(argsOnly = true) SectionPos pos,
                                 @Local(argsOnly = true) RenderSectionRegion region) {
        if (!TerrainCapture.active() || luciora$epoch != TerrainCapture.epoch())
            return;
        var result = cir.getReturnValue();
        var materials = ((TerrainMaterials.Region)region).luciora$materials();
        var layers = new MeshPayload[3];
        for (var entry : result.renderedLayers.entrySet()) {
            var mesh = entry.getValue();
            int mode = entry.getKey().ordinal();
            var draw = mesh.drawState();
            if (draw.primitiveTopology() != PrimitiveTopology.QUADS)
                throw new IllegalArgumentException("Section mesh must contain quads");
            var layer = entry.getKey();
            var source = mesh.vertexBuffer();
            int optics = materials == null ? 0 : materials.encode(source, draw.vertexCount(), pos, region, mode);
            layers[mode] = MeshPayload.fromSection(luciora$epoch, source, draw.vertexCount(), layer.vertexBufferFaceSize(), layer.vertexBufferBakedFaceSize(), mode, optics);
        }
        ((PayloadOwner)(Object)result).luciora$payload(SectionPayload.adopt(luciora$epoch, layers));
    }
}
