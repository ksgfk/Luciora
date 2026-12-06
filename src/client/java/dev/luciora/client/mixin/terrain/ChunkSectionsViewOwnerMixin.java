package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.terrain.RetainedTerrain;
import dev.luciora.client.terrain.WorldTerrainCollector;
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
    private CommandTape.TerrainView luciora$view;
    @Unique
    private LevelRenderer luciora$level;
    @Unique
    private Matrix4fc luciora$modelView;

    @Override
    public void luciora$setViewSource(LevelRenderer level, Matrix4fc modelView) {
        luciora$level = level;
        luciora$modelView = modelView;
    }
    @Override
    public CommandTape.TerrainView luciora$view() {
        var device = (LucioraGpuDevice)RenderSystem.getDevice();
        if (luciora$view == null || luciora$view.batch() != device.currentBatch())
            luciora$view = device.captureTerrain(luciora$level);
        return luciora$view;
    }
    @Override
    public Matrix4fc luciora$modelView() {
        return luciora$modelView;
    }

    @WrapMethod(method = "renderGroup")
    private void luciora$recordGroup(ChunkSectionLayerGroup group, RenderPass pass, GpuSampler sampler, GpuTextureView atlas, boolean wire, Operation<Void> original) {
        if (luciora$level == null)
            original.call(group, pass, sampler, atlas, wire);
        else
            WorldTerrainCollector.group((ChunkSectionsToRender)(Object)this, group, pass, sampler, atlas, wire);
    }

    @WrapMethod(method = "renderOit")
    private void luciora$recordOit(GpuSampler sampler, OitStage stage, OitRenderPassProvider.Parameters params, GpuTextureView atlas, GpuTextureView light,
                                   Operation<Void> original) {
        if (luciora$level == null)
            original.call(sampler, stage, params, atlas, light);
        else
            WorldTerrainCollector.oit((ChunkSectionsToRender)(Object)this, sampler, stage, params, atlas, light);
    }
}
