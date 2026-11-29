package dev.raynium.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.raynium.client.renderpearl.CommandTape;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.terrain.RetainedTerrain;
import dev.raynium.client.terrain.WorldTerrainCollector;
import net.minecraft.client.renderer.LevelRenderer;
import net.minecraft.client.renderer.chunk.ChunkSectionLayerGroup;
import net.minecraft.client.renderer.chunk.ChunkSectionsToRender;
import net.minecraft.client.renderer.oit.OitRenderPassProvider;
import net.minecraft.client.renderer.oit.OitStage;
import org.joml.Matrix4fc;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;

@Mixin(ChunkSectionsToRender.class)
abstract class ChunkSectionsViewOwnerMixin implements RetainedTerrain.ViewOwner {
    @Unique
    private CommandTape.TerrainView raynium$view;
    @Unique
    private LevelRenderer raynium$level;
    @Unique
    private Matrix4fc raynium$modelView;

    @Override
    public void raynium$setViewSource(LevelRenderer level, Matrix4fc modelView) {
        raynium$level = level;
        raynium$modelView = modelView;
    }
    @Override
    public CommandTape.TerrainView raynium$view() {
        var device = (RayniumGpuDevice)RenderSystem.getDevice();
        if (raynium$view == null || raynium$view.batch() != device.currentBatch())
            raynium$view = device.captureTerrain(raynium$level);
        return raynium$view;
    }
    @Override
    public Matrix4fc raynium$modelView() {
        return raynium$modelView;
    }

    @WrapMethod(method = "renderGroup")
    private void raynium$recordGroup(ChunkSectionLayerGroup group, RenderPass pass, GpuSampler sampler, GpuTextureView atlas, boolean wire, Operation<Void> original) {
        if (raynium$level == null)
            original.call(group, pass, sampler, atlas, wire);
        else
            WorldTerrainCollector.group((ChunkSectionsToRender)(Object)this, group, pass, sampler, atlas, wire);
    }

    @WrapMethod(method = "renderOit")
    private void raynium$recordOit(GpuSampler sampler, OitStage stage, OitRenderPassProvider.Parameters params, GpuTextureView atlas, GpuTextureView light,
                                   Operation<Void> original) {
        if (raynium$level == null)
            original.call(sampler, stage, params, atlas, light);
        else
            WorldTerrainCollector.oit((ChunkSectionsToRender)(Object)this, sampler, stage, params, atlas, light);
    }
}
