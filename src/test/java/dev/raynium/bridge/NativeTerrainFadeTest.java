package dev.raynium.bridge;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.util.TextureViewAndSampler;
import dev.raynium.client.renderpearl.CommandTape;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.renderpearl.TerrainTestPass;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.OptionalDouble;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.EnumSource;

@Tag("native")
class NativeTerrainFadeTest {
    @TempDir
    Path directory;
    private static final int SIZE = 8, START = 0x7fff_ff80;
    private static final int[] INDICES = {0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4};

    @ParameterizedTest
    @EnumSource(NativeEnvironment.Backend.class)
    void sectionFadeMatchesCpuColorsAcrossTerrainStages(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var device = new RayniumGpuDevice(runtime, renderer, true, directory);
             var oit = new OffscreenOitWorld(device, false);
             var sampler = device.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.CLAMP_TO_EDGE, FilterMode.NEAREST,
                                                FilterMode.NEAREST, 1, OptionalDouble.empty());
             var atlas = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8);
             var light = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8)) {
            atlas.upload(0, 0, 0, 1, 1, new byte[] {-1, -1, -1, (byte)192});
            light.upload(0, 0, 0, 1, 1, new byte[] {-1, -1, -1, -1});
            for (int stage = 0; stage < 4; stage++) {
                byte[] full = pixels(device, oit, sampler, renderer, atlas, light, stage, 40, 200, START, START, 0);
                byte[] half = pixels(device, oit, sampler, renderer, atlas, light, stage, 40, 100, 0, START, 0);
                byte[] dark = pixels(device, oit, sampler, renderer, atlas, light, stage, 40, 0, 0, START, 0);
                String label = backend + " stage " + stage;
                assertFalse(Arrays.equals(full, half), label + " requires visible colored geometry");
                assertFalse(Arrays.equals(dark, half), label + " requires a distinguishable midpoint");
                assertArrayEquals(half, pixels(device, oit, sampler, renderer, atlas, light, stage, 40, 200, START, START + 375, 750), label + " midpoint");
                assertArrayEquals(dark, pixels(device, oit, sampler, renderer, atlas, light, stage, 40, 200, START, START - 1, 750), label + " future upload");
                assertArrayEquals(full, pixels(device, oit, sampler, renderer, atlas, light, stage, 40, 200, START, START + 750, 750), label + " complete");
                assertArrayEquals(full, pixels(device, oit, sampler, renderer, atlas, light, stage, 40, 200, START, 0, 750), label + " clock horizon");
                assertArrayEquals(full, pixels(device, oit, sampler, renderer, atlas, light, stage, 40, 200, 0, START, 750), label + " zero start");
                assertArrayEquals(full, pixels(device, oit, sampler, renderer, atlas, light, stage, 0, 200, START, START, 750), label + " near exemption");
            }
        }
    }

    private static byte[] pixels(RayniumGpuDevice device, OffscreenOitWorld oit, GpuSampler sampler, NativeRenderer renderer, NativeTexture atlas, NativeTexture light, int stage, int origin,
                                 int red, int start, int now, int duration) {
        int layer = Math.min(stage, 2);
        var frame = NativeTestSupport.solidFrame(NativeRenderer.nextFrameId());
        frame.epoch = frame.outputSequence;
        frame.fadeNowMs = now;
        frame.fadeDurationMs = duration;
        frame.fogColor = new float[] {0, 0, 0, 1};
        frame.view = new Matrix4f().translation(-origin, 0, 0).get(new float[16]);
        frame.flags = stage == 3 ? NativeRenderer.IMPROVED_TRANSPARENCY : 0;
        frame.terrainAlbedoTexture = atlas.handle();
        frame.terrainLightTexture = light.handle();
        frame.meshes = List.of(new TerrainFixture.Mesh(1, NativeRenderPearlTest.terrainQuad(red), 8, layer));
        if (layer == 2)
            frame.indices = List.of(new TerrainFixture.Index(1, INDICES));
        frame.instances = List.of(new TerrainFixture.Instance(origin, 0, 0, start));
        frame.visible = List.of(new TerrainFixture.Visible(1, -1, 0, 0, 1));
        int flags = NativeTexture.ATTACHMENT | NativeTexture.READBACK;
        var tape = device.currentBatch();
        try (var storage = new NativeFrameBuffer();
             var depth = renderer.createTexture(SIZE, SIZE, 1, 1, NativeTexture.Format.DEPTH32F, NativeTexture.ATTACHMENT);
             var color = renderer.createTexture(SIZE, SIZE, 1, 1, stage == 3 ? NativeTexture.Format.RGBA16F : NativeTexture.Format.RGBA8, flags);
             var bounds = stage == 3 ? renderer.createTexture(SIZE, SIZE, 1, 1, NativeTexture.Format.RGBA32F, flags) : null;
             var first = stage == 3 ? renderer.createTexture(SIZE, SIZE, 1, 1, NativeTexture.Format.RGBA16F, flags) : null;
             var second = stage == 3 ? renderer.createTexture(SIZE, SIZE, 1, 1, NativeTexture.Format.RGBA16F, flags) : null;
             var main = stage == 3 ? renderer.createTexture(SIZE, SIZE, 1, 1, NativeTexture.Format.RGBA8, flags) : null;
             var culled = stage == 3 ? renderer.createTexture(SIZE, SIZE, 1, 1, NativeTexture.Format.RGBA32F, flags) : null) {
            var view = tape.addView(storage, frame.marshal(storage), atlas, light);
            if (stage == 3)
                recordOit(device, oit, sampler, view, depth, atlas, light, bounds, first, second, color, main, culled);
            else
                TerrainTestPass.record(tape, view, color, depth, atlas, light);
            var targets = stage == 3 ? List.of(bounds, first, second, color) : List.of(color);
            int bytes = SIZE * SIZE * (stage == 3 ? 40 : 4);
            try (var read = renderer.createBuffer(GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, bytes, null, tape::writeBuffer);
                 var mapped = read.map(true, false); var fence = tape.createFence()) {
                int offset = 0;
                for (var target : targets) {
                    tape.textureToBuffer(new CommandTape.Region(target, 0, 0, 0, 0, SIZE, SIZE), read, offset, null);
                    offset += SIZE * SIZE * target.format().bytesPerPixel();
                }
                device.createCommandEncoder().submit();
                assertTrue(fence.awaitCompletion(5_000_000_000L));
                byte[] result = new byte[bytes];
                mapped.data().get(0, result);
                return result;
            }
        }
    }
    private static void recordOit(RayniumGpuDevice device, OffscreenOitWorld oit, GpuSampler sampler,
                                  CommandTape.TerrainView view, NativeTexture depth, NativeTexture atlas, NativeTexture light,
                                  NativeTexture bounds, NativeTexture first, NativeTexture second, NativeTexture accumulation,
                                  NativeTexture main, NativeTexture culled) {
        var encoder = device.createCommandEncoder();
        encoder.clearDepthTexture(depth, 0);
        for (var target : List.of(bounds, first, second, accumulation))
            encoder.clearColorTexture(target, new Vector4f());
        try (var color = device.createTextureView(main); var z = device.createTextureView(depth);
             var blocks = device.createTextureView(atlas); var lighting = device.createTextureView(light);
             var raw = device.createTextureView(bounds); var clipped = device.createTextureView(culled);
             var a = device.createTextureView(first); var b = device.createTextureView(second)) {
            var descriptor = RenderPassDescriptor.builder(() -> "terrain fade OIT").withColorAttachment(color).withDepthAttachment(z).build();
            var blockSampler = new TextureViewAndSampler(blocks, sampler);
            var lightSampler = new TextureViewAndSampler(lighting, sampler);
            oit.record(descriptor, raw, clipped, first, second, accumulation, sampler, () -> {
                try (var pass = device.openWorldStage(descriptor)) {
                    RayniumGpuDevice.recordTerrain(pass, view, 3, blockSampler, lightSampler);
                    RayniumGpuDevice.recordTerrain(pass, view, 4, blockSampler, lightSampler, clipped);
                    RayniumGpuDevice.recordTerrain(pass, view, 5, blockSampler, lightSampler, clipped, a, b);
                }
            });
        }
    }
}
