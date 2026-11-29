package dev.raynium.client.renderpearl;

import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.raynium.bridge.NativeTexture;
import dev.raynium.client.pipeline.WorldFrameGraph;
import java.util.Map;
import java.util.Optional;
import java.util.OptionalDouble;
import org.joml.Vector4f;

public final class TerrainTestPass {
    private TerrainTestPass() {}
    public static long submitMeasured(CommandTape tape) {
        return tape.submitSequence(true);
    }
    public static long queryPoolHandle(RayniumQueryPool pool) {
        return pool.handle();
    }
    public static CommandTape batch(RayniumGpuDevice device) {
        return device.currentBatch();
    }
    public static void loadAttachments(CommandTape tape, NativeTexture color, NativeTexture depth) {
        try (var target = new RayniumTextureView(color, 0, 1); var z = new RayniumTextureView(depth, 0, 1)) {
            var pass = RenderPassDescriptor.builder(() -> "load cleared attachments").withColorAttachment(target, Optional.empty()).withDepthAttachment(z, OptionalDouble.empty()).build();
            tape.beginRaster(pass);
            tape.endRaster();
        }
    }
    public static void record(CommandTape tape, CommandTape.TerrainView view, NativeTexture color, NativeTexture depth,
                              NativeTexture atlas, NativeTexture light) {
        try (var target = new RayniumTextureView(color, 0, 1); var z = new RayniumTextureView(depth, 0, 1);
             var block = new RayniumTextureView(atlas, 0, atlas.mipLevels()); var lighting = new RayniumTextureView(light, 0, light.mipLevels());
             var sampler = new RayniumSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.LINEAR, FilterMode.LINEAR, 1, OptionalDouble.empty())) {
            var pass = RenderPassDescriptor.builder(() -> "retained view").withColorAttachment(target, Optional.of(new Vector4f(0, 0, 0, 1))).withDepthAttachment(z, OptionalDouble.of(0)).build();
            tape.clearColor(new CommandTape.Region(color, 0, 0, 0, 0, color.getWidth(0), color.getHeight(0)), 0, 0, 0, 1);
            tape.clearDepth(new CommandTape.Region(depth, 0, 0, 0, 0, depth.getWidth(0), depth.getHeight(0)), 0);
            tape.beginWorldNode(pass, Map.of(), null, WorldFrameGraph.MAIN);
            tape.beginWorldNodeStage();
            var area = pass.renderArea();
            for (int layer = 0; layer < 3; ++layer)
                tape.terrain(view, layer, area.x(), area.y(), area.width(), area.height(), new TextureViewAndSampler(block, sampler),
                             new TextureViewAndSampler(lighting, sampler), null, null, null);
            tape.finishWorldNodeStage();
            tape.finishWorldNode();
        }
    }
}
