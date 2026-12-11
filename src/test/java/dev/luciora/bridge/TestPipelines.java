package dev.luciora.bridge;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executor;
import net.minecraft.client.renderer.RenderPassLayouts;
import net.minecraft.client.renderer.pipeline.RenderPipelines;

public final class TestPipelines {
    private TestPipelines() {}

    public static RenderPipeline.Builder copy(RenderPipeline source) {
        var builder = RenderPipeline.builder().withLocation(source.getLocation()).withPrimitiveTopology(source.getPrimitiveTopology())
            .withVertexShader(source.getShaders().get(ShaderType.VERTEX)).withFragmentShader(source.getShaders().get(ShaderType.FRAGMENT))
            .withCull(source.isCull()).withPolygonMode(source.getPolygonMode()).withPushConstantSize(source.pushConstantSize());
        source.getBindGroupLayouts().forEach(builder::withBindGroupLayout);
        for (int i = 0; i < source.getVertexFormatBindings().size(); ++i)
            builder.withVertexBinding(i, source.getVertexFormatBinding(i));
        for (int i = 0; i < source.getColorTargetStates().size(); ++i)
            builder.withColorTargetState(i, source.getColorTargetStates().get(i));
        if (source.getDepthStencilState() != null)
            builder.withDepthStencilState(source.getDepthStencilState());
        source.getShaderDefines().flags().forEach(builder::withShaderDefine);
        source.getShaderDefines().values().forEach((name, value) -> {
            try {
                builder.withShaderDefine(name, Integer.parseInt(value));
            } catch (NumberFormatException fractional) {
                builder.withShaderDefine(name, Float.parseFloat(value));
            }
        });
        return builder;
    }

    public static RenderPassLayout.Subpass subpass(RenderPipeline pipeline) {
        if (pipeline == RenderPipelines.INTEGRATE_DEPTH)
            return RenderPassLayouts.DEPTH_ONLY.subpass(0);
        if (pipeline == RenderPipelines.WATER_MASK)
            return RenderPassLayouts.WATER_MASK.subpass(0);
        if (pipeline == RenderPipelines.OIT_COMPOSITE)
            return RenderPassLayouts.OIT_COMPOSITE_SUBPASS;
        if (pipeline == RenderPipelines.BLIT_DEPTH_BOUNDS || pipeline == RenderPipelines.OIT_DEPTH_BOUNDS_CULL)
            return RenderPassLayouts.OIT_DEPTH_BOUNDS_CULL_SUBPASS;
        var flags = pipeline.getShaderDefines().flags();
        if (flags.contains("OIT_DEPTH_BOUNDS"))
            return RenderPassLayouts.OIT_DEPTH_BOUNDS_SUBPASS;
        if (flags.contains("OIT_TRANSMITTANCE"))
            return RenderPassLayouts.OIT_TRANSMITTANCE_SUBPASS;
        if (flags.contains("OIT_ACCUMULATE"))
            return RenderPassLayouts.OIT_ACCUMULATE_SUBPASS;
        return (pipeline.getDepthStencilState() == null ? RenderPassLayouts.COLOR_ONLY : RenderPassLayouts.COLOR_DEPTH).subpass(0);
    }

    public static CompletableFuture<CompiledRenderPipeline.Pending> compile(LucioraGpuDevice device, RenderPipeline pipeline,
                                                                          ShaderSource source, Executor executor) {
        return device.compilePipeline(pipeline, subpass(pipeline), source, executor);
    }
}
