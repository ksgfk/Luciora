package dev.luciora.client.renderpearl;

import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.IndexType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.bridge.NativeTexture;
import dev.luciora.bridge.TextureReadbacks;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.List;
import java.util.Optional;
import java.util.OptionalDouble;
import net.minecraft.client.renderer.RenderPassLayouts;
import org.joml.Matrix4f;
import org.joml.Vector4f;

/** Captures pixels from the game's currently compiled pipeline and the batch's named output pass. */
final class ShadowReloadProbe {
    private static final TextureReadbacks readbacks = new TextureReadbacks();
    private static final int USAGE = GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST | GpuTexture.USAGE_TEXTURE_BINDING;

    private static ByteBuffer bytes(int size) {
        return ByteBuffer.allocateDirect(size).order(ByteOrder.nativeOrder());
    }

    private static ByteBuffer vertices() {
        int stride = DefaultVertexFormat.ENTITY.getVertexSize();
        var data = bytes(4 * stride);
        int[][] corners = {{-1, 1}, {-1, -1}, {1, -1}, {1, 1}};
        for (int i = 0; i < 4; ++i) {
            data.position(i * stride);
            data.putFloat(corners[i][0]).putFloat(corners[i][1]).putFloat(0.5f).putInt(-1).putFloat(0).putFloat(0);
        }
        return data.clear();
    }

    static void record(LucioraGpuDevice device, CompiledRenderPipeline pipeline, long shadowId, long outputId) {
        var identity = new Matrix4f();
        var matrix = bytes(64);
        identity.get(0, matrix);
        var transforms = bytes(192);
        identity.get(0, transforms);
        identity.get(64, transforms);
        for (int i = 0; i < 4; ++i)
            transforms.putFloat(128 + i * 4, 1);
        try (var projection = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM, matrix);
             var dynamic = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM, transforms);
             var fog = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM, bytes(48));
             var vb = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, vertices());
             var ib = device.createBuffer(null, GpuBuffer.USAGE_INDEX, bytes(12).putShort((short)0).putShort((short)1).putShort((short)2).putShort((short)2).putShort((short)3).putShort((short)0).flip());
             var red = (NativeTexture)device.createTexture("reload source", USAGE, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1);
             var image = (NativeTexture)device.createTexture("reload shadow", USAGE, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1);
             var output = (NativeTexture)device.createTexture("reload output", USAGE, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1);
             var depth = device.createTexture("reload depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 1, 1, 1, 1);
             var redView = device.createTextureView(red); var imageView = device.createTextureView(image); var depthView = device.createTextureView(depth);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST, FilterMode.NEAREST, 1, OptionalDouble.empty())) {
            var encoder = device.createCommandEncoder();
            encoder.clearColorTexture(red, new Vector4f(1, 0, 0, 1));
            try (var pass = encoder.createRenderPass(() -> "reload shadow", RenderPassLayouts.COLOR_DEPTH, imageView, Optional.of(new Vector4f(0)), depthView, OptionalDouble.of(0))) {
                pass.setPipeline(pipeline);
                pass.setVertexBuffer(0, vb.slice());
                pass.setIndexBuffer(ib, IndexType.SHORT);
                pass.setUniform("Projection", projection.slice());
                pass.setUniform("DynamicTransforms", dynamic.slice());
                pass.setUniform("Fog", fog.slice());
                pass.setUniform("Sampler0", redView, sampler);
                pass.drawIndexed(6, 1, 0, 0, 0);
            }
            var tape = device.currentBatch();
            readbacks.copy(device.nativeRenderer(), tape, new CommandTape.Region(image, 0, 0, 0, 0, 1, 1), shadowId);
            tape.blitMaterial(output, "luciora:output", "luciora:immediate", 0, "Default", List.of(new CommandTape.BlitTexture("SceneColor", red)),
                              List.of(new CommandTape.BlitConstants("OutputParameters", new byte[3 * 4 * Integer.BYTES])));
            readbacks.copy(device.nativeRenderer(), tape, new CommandTape.Region(output, 0, 0, 0, 0, 1, 1), outputId);
        }
    }

    static void check(LucioraGpuDevice device, long id, int rgb) {
        byte[] actual = readbacks.take(device.nativeRenderer(), id).orElseThrow().rgba();
        int pixel = (Byte.toUnsignedInt(actual[0]) << 16) | (Byte.toUnsignedInt(actual[1]) << 8) | Byte.toUnsignedInt(actual[2]);
        if (pixel != rgb || Byte.toUnsignedInt(actual[3]) != 255)
            throw new AssertionError("capture " + id + ": expected RGB " + Integer.toHexString(rgb) + ", got " + Integer.toHexString(pixel));
    }
}
