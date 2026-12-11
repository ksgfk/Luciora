package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertDoesNotThrow;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.resource.GraphicsResourceAllocator;
import com.mojang.blaze3d.resource.RenderTargetDescriptor;
import com.mojang.blaze3d.resource.ResourceHandle;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.device.GpuDeviceLossException;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.backend.api.GpuDeviceBackend;
import dev.luciora.client.config.LucioraConfig.PresentationLatency;
import dev.luciora.client.pipeline.WorldFrameGraph;
import dev.luciora.client.pipeline.WorldOitCollector;
import dev.luciora.client.renderpearl.WorldFrameData;
import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.renderpearl.TerrainTestPass;
import java.lang.foreign.Arena;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;
import org.joml.Matrix4f;
import org.joml.Vector4f;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
import org.lwjgl.sdl.SDLEvents;
@Tag("native")
class NativeSurfaceFailureTest {
    private final TextureReadbacks readbacks = new TextureReadbacks();
    @TempDir
    Path directory;
    private static final GpuSurface.Configuration CONFIG = new GpuSurface.Configuration(64, 32, GpuSurface.PresentMode.IMMEDIATE);

    private static final class Driver {
        final NativeBindings bindings;
        final Map<String, Integer> calls = new HashMap<>();
        private MethodHandle submit, wait;
        int status, flags, submits;
        boolean failBeforeSubmit, loseOnWait;
        long lastSequence;
        Driver(Arena arena, Path dll) {
            var symbols = SymbolLookup.libraryLookup(NativePlatform.current().libraryLookupPath(dll), arena);
            var linker = Linker.nativeLinker();
            var lookup = MethodHandles.lookup();
            bindings = new NativeBindings((name, descriptor) -> {
                var real = linker.downcallHandle(symbols.find(name).orElseThrow(), descriptor);
                try {
                    if (name.equals("lc_submit_frame")) {
                        submit = real;
                        real = lookup.findVirtual(Driver.class, "submit", descriptor.toMethodType()).bindTo(this);
                    } else if (name.equals("lc_wait_submit")) {
                        wait = real;
                        real = lookup.findVirtual(Driver.class, "waitSubmit", descriptor.toMethodType()).bindTo(this);
                    }
                    var count = lookup.findVirtual(Driver.class, "count", MethodType.methodType(void.class, String.class))
                                    .bindTo(this)
                                    .bindTo(name);
                    return MethodHandles.foldArguments(real, count);
                } catch (ReflectiveOperationException failure) {
                    throw new AssertionError(failure);
                }
            });
        }
        private int surfaceFlags, backBufferCount;
        private void count(String name) {
            calls.merge(name, 1, Integer::sum);
        }
        private int submit(MemorySegment renderer, MemorySegment batch, MemorySegment result) throws Throwable {
            ++submits;
            surfaceFlags = batch.get(JAVA_INT, 16);
            backBufferCount = batch.get(JAVA_INT, 20);
            if (failBeforeSubmit) {
                result.fill((byte)0);
                if ((int)wait.invokeExact(renderer, lastSequence, -1L, result.asSlice(8)) != 0)
                    return 1;
            } else if ((int)submit.invokeExact(renderer, batch, result) != 0)
                return 1;
            lastSequence = result.get(JAVA_LONG, 0);
            if (status != 0) {
                if (lastSequence > 0 && (int)wait.invokeExact(renderer, lastSequence, -1L, result.asSlice(8)) != 0)
                    return 1;
                result.set(JAVA_INT, 40, flags | 2);
            }
            return status;
        }
        private int waitSubmit(MemorySegment renderer, long sequence, long timeout, MemorySegment output) throws Throwable {
            if (!loseOnWait)
                return (int)wait.invokeExact(renderer, sequence, timeout, output);
            if ((int)wait.invokeExact(renderer, lastSequence, -1L, output) != 0)
                return 1;
            output.set(JAVA_INT, 32, 3);
            return 1;
        }
    }

    private static void worldAttachments(LucioraGpuDevice device, RenderPassDescriptor main) {
        int width = main.renderArea().width();
        var graph = new FrameGraphBuilder();
        var world = new WorldFrameGraph(graph);
        var before = graph.addPass("before");
        before.disableCulling();
        before.executes(() -> {});
        var stage = world.stage("main", () -> graph.addPass("main"));
        stage.requires(before);
        stage.disableCulling();
        var attachments = new ArrayList<ResourceHandle<RenderTarget>>();
        for (String name : List.of("depth_bounds", "depth_bounds_culled", "transmittance", "transmittance", "accumulate", "cloud_depth", "terrain_depth")) {
            boolean depth = name.endsWith("_depth");
            var properties = new RenderTargetDescriptor.TextureProperties(new Vector4f(), depth ? GpuFormat.D32_FLOAT : GpuFormat.RGBA8_UNORM);
            var desc = new RenderTargetDescriptor(width, 4, depth ? null : properties, depth ? properties : null);
            var handle = graph.createInternal(name, desc);
            world.offerLayout(handle, desc, name);
            attachments.add(stage.readsAndWrites(handle));
        }
        stage.executes(() -> {
            assertTrue(attachments.get(2).get() != attachments.get(3).get());
            for (var handle : attachments) {
                var target = handle.get();
                var color = target.getColorTexture();
                var texture = color == null ? target.getDepthTexture() : color;
                assertTrue(texture instanceof WorldFrameData.StageView);
                assertEquals(width, texture.getWidth(0));
            }
            device.recordWorldNode(main, null, WorldOitCollector.view(new Matrix4f(), 2),
                                   WorldFrameGraph.CLEAR | WorldFrameGraph.MAIN, () -> {});
        });
        graph.execute(GraphicsResourceAllocator.UNPOOLED, new FrameGraphBuilder.Inspector() {
            @Override
            public void beforeExecutePass(String name) {
                if (name.equals("before"))
                    world.bindLocalAttachments();
            }
        });
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void acquiredWindowSurvivesOffscreenSubmitsAndUsesTwoRecordingSlots(NativeEnvironment.Backend api) throws Exception {
        var payload = NativeTestSupport.locate(directory);
        try (var env = new NativeEnvironment(payload, api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var scratch = Arena.ofConfined(); var window = new NativeWindowSurfaceTest.Window()) {
            var d = new Driver(scratch, payload.libraryPath());
            try (var runtime = env.createRuntime(d.bindings); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                 var device = new LucioraGpuDevice(runtime, renderer, true, directory); var surface = device.createSurface(window.handle, () -> window.iconified, device.getDeviceInfo().features().dxgiSurface());
                 var texture = device.createTexture("output", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 8, 4, 1, 1);
                 var view = device.createTextureView(texture);
                 var depth = device.createTexture("depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 8, 4, 1, 1);
                 var depthView = device.createTextureView(depth);
                 var largeColor = device.createTexture("resized", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.RGBA8_UNORM, 12, 4, 1, 1);
                 var largeDepth = device.createTexture("resized depth", GpuTexture.USAGE_RENDER_ATTACHMENT, GpuFormat.D32_FLOAT, 12, 4, 1, 1);
                 var largeView = device.createTextureView(largeColor);
                 var largeDepthView = device.createTextureView(largeDepth)) {
                var main = new TestRenderTarget(() -> "world").withColorAttachment(view).withDepthAttachment(depthView).build();
                var resized = new TestRenderTarget(() -> "resized world").withColorAttachment(largeView).withDepthAttachment(largeDepthView).build();
                var encoder = device.createCommandEncoder();
                var region = new CommandTape.Region((NativeTexture)texture, 0, 0, 0, 0, 8, 4);
                surface.configure(CONFIG);
                window.hide();
                device.onWindowSurfaceEvent(window.handle, SDLEvents.SDL_EVENT_WINDOW_HIDDEN);
                surface.acquireNextTexture();
                assertFalse(surface.isAcquired());
                device.currentBatch().clearColor(region, 1, 0, 0, 1);
                readbacks.copy(renderer, device.currentBatch(), region, 88);
                encoder.submit();
                assertEquals(NativeRenderer.SurfaceState.HIDDEN, d.surfaceFlags);
                renderer.flush();
                assertEquals(255, Byte.toUnsignedInt(readbacks.take(renderer, 88).orElseThrow().rgba()[0]));
                window.show();
                device.onWindowSurfaceEvent(window.handle, SDLEvents.SDL_EVENT_WINDOW_SHOWN);
                surface.acquireNextTexture();
                assertTrue(surface.isAcquired());
                assertThrows(IllegalStateException.class, surface::acquireNextTexture);
                encoder.submit();
                surface.blitFromTexture(encoder, view);
                assertThrows(IllegalStateException.class, surface::present);
                encoder.submit();
                surface.present();
                assertEquals(window.surface.type() == NativeSurface.Type.WAYLAND,
                             (d.surfaceFlags & NativeRenderer.SurfaceState.RECREATE) != 0);
                var slots = Collections.newSetFromMap(new IdentityHashMap<>());
                var storage = CommandTape.class.getDeclaredField("storage");
                storage.setAccessible(true);
                worldAttachments(device, main);
                encoder.submit();
                renderer.flush();
                d.calls.clear();
                for (int i = 0; i < 64; ++i) {
                    worldAttachments(device, main);
                    slots.add(storage.get(device.currentBatch()));
                    surface.configure(CONFIG);
                    surface.acquireNextTexture();
                    device.currentBatch().clearColor(region, 0, 1, 0, 1);
                    surface.blitFromTexture(encoder, view);
                    encoder.submit();
                    surface.present();
                }
                assertEquals(Map.of("lc_submit_frame", 64), d.calls);
                assertTrue(slots.size() <= 2);
                assertEquals(0, d.surfaceFlags & NativeRenderer.SurfaceState.RECREATE);
                long beforeHide = renderer.flush().presented();
                assertTrue(beforeHide > 0);

                var size = window.probe.pixelSize();
                window.hide();
                device.onWindowSurfaceEvent(window.handle, SDLEvents.SDL_EVENT_WINDOW_HIDDEN);
                window.show();
                device.onWindowSurfaceEvent(window.handle, SDLEvents.SDL_EVENT_WINDOW_SHOWN);
                assertEquals(size, window.probe.pixelSize());
                for (int frame = 0; frame < 2; frame++) {
                    surface.acquireNextTexture();
                    surface.blitFromTexture(encoder, view);
                    encoder.submit();
                    surface.present();
                    assertEquals(frame == 0 && window.surface.type() == NativeSurface.Type.WAYLAND,
                                 (d.surfaceFlags & NativeRenderer.SurfaceState.RECREATE) != 0);
                }
                assertTrue(renderer.flush().presented() > beforeHide);
                d.calls.clear();
                device.paceBeforeInput();
                assertTrue(d.calls.isEmpty());
                surface.configure(new GpuSurface.Configuration(64, 32, GpuSurface.PresentMode.FIFO));
                for (int frame = 0; frame < 8; ++frame) {
                    device.paceBeforeInput();
                    worldAttachments(device, main);
                    surface.acquireNextTexture();
                    surface.blitFromTexture(encoder, view);
                    encoder.submit();
                    surface.present();
                }
                assertEquals(Map.of("lc_wait_pacing", 8, "lc_submit_frame", 8), d.calls);
                renderer.flush();

                surface.configure(CONFIG);
                device.setPresentationLatency(PresentationLatency.LOW);
                d.calls.clear();
                device.paceBeforeInput();
                surface.acquireNextTexture();
                surface.blitFromTexture(encoder, view);
                encoder.submit();
                surface.present();
                assertEquals(Map.of("lc_wait_pacing", 1, "lc_submit_frame", 1), d.calls);
                renderer.flush();
                assertEquals(NativeRenderer.SurfaceState.VISIBLE | NativeRenderer.SurfaceState.ALLOW_TEARING | NativeRenderer.SurfaceState.LOW_LATENCY,
                             d.surfaceFlags & ~NativeRenderer.SurfaceState.RECREATE);

                try (var tape = new CommandTape(renderer)) {
                    var state = new NativeRenderer.SurfaceState(64, 32, NativeRenderer.SurfaceState.VISIBLE, 2);
                    tape.clearColor(region, 0, 0, 0, 1);
                    tape.blitToSurface((NativeTexture)texture, 0, state);
                    tape.submit();
                }
                renderer.flush();
                assertEquals(2, d.backBufferCount);

                device.setPresentationLatency(PresentationLatency.OFF);
                surface.configure(new GpuSurface.Configuration(64, 32, GpuSurface.PresentMode.FIFO));
                d.calls.clear();
                device.paceBeforeInput();
                assertTrue(d.calls.isEmpty());
                surface.acquireNextTexture();
                surface.blitFromTexture(encoder, view);
                encoder.submit();
                surface.present();
                renderer.flush();
                assertEquals(NativeRenderer.SurfaceState.VISIBLE | NativeRenderer.SurfaceState.VSYNC | NativeRenderer.SurfaceState.DISABLE_PACING,
                             d.surfaceFlags & ~NativeRenderer.SurfaceState.RECREATE);
                device.setPresentationLatency(PresentationLatency.AUTO);

                d.calls.clear();
                window.iconified = true;
                device.paceBeforeInput();
                window.iconified = false;
                assertTrue(d.calls.isEmpty());
                worldAttachments(device, resized);
                encoder.submit();
                renderer.flush();
                // Even the first frame at a new size owns all transient OIT attachments inside RDG.
                assertEquals(0, d.calls.getOrDefault("lc_create_texture", 0));
                assertEquals(0, d.calls.getOrDefault("lc_destroy_texture", 0));
                d.calls.clear();
                worldAttachments(device, resized);
                encoder.submit();
                assertEquals(Map.of("lc_submit_frame", 1), d.calls);
                renderer.flush();
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void inlineTailQueryAndReentrantEncoderSubmit(NativeEnvironment.Backend api) throws Exception {
        var payload = NativeTestSupport.locate(directory);
        try (var env = new NativeEnvironment(payload, api, NativeTestSupport.validation(), true, NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var image = renderer.createTexture(4, 2, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK)) {
            var backend = LucioraGpuDevice.class.getDeclaredField("backend");
            backend.setAccessible(true);
            ((GpuDeviceBackend)backend.get(device)).getTimestampCalibrationOffset();
            var area = new CommandTape.Region(image, 0, 0, 0, 0, 4, 2);
            var encoder = device.createCommandEncoder();
            var callbacks = new AtomicInteger();
            device.currentBatch().clearColor(area, 1, 0, 0, 1);
            device.currentBatch().onCompleted(() -> {
                device.currentBatch().clearColor(area, 0, 1, 0, 1);
                readbacks.copy(renderer, device.currentBatch(), area, 42);
                encoder.submit();
                callbacks.incrementAndGet();
            });
            encoder.submit();
            renderer.flush();
            renderer.flush();
            assertEquals(1, callbacks.get());
            assertEquals(255, Byte.toUnsignedInt(readbacks.take(renderer, 42).orElseThrow().rgba()[1]));
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void closingWindowCancelsOnlyUnsubmittedBlit(NativeEnvironment.Backend api) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var window = new NativeWindowSurfaceTest.Window(); var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var old = device.createSurface(window.handle, () -> false, device.getDeviceInfo().features().dxgiSurface());
             var replacement = device.createSurface(window.handle, () -> false, device.getDeviceInfo().features().dxgiSurface());
             var source = device.createTexture("source", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 4, 2, 1, 1);
             var view = device.createTextureView(source)) {
            var encoder = device.createCommandEncoder();
            old.configure(CONFIG);
            assertThrows(IllegalStateException.class, () -> replacement.configure(CONFIG));
            old.acquireNextTexture();
            old.blitFromTexture(encoder, view);
            var area = new CommandTape.Region((NativeTexture)source, 0, 0, 0, 0, 4, 2);
            device.currentBatch().clearColor(area, 0, 0, 1, 1);
            readbacks.copy(renderer, device.currentBatch(), area, 17);
            device.windowClosing(window.handle);
            replacement.configure(CONFIG);
            encoder.submit();
            assertEquals(0, renderer.flush().presented());
            assertEquals(255, Byte.toUnsignedInt(readbacks.take(renderer, 17).orElseThrow().rgba()[2]));
            replacement.acquireNextTexture();
            replacement.blitFromTexture(encoder, view);
            encoder.submit();
            replacement.present();
            assertEquals(1, renderer.flush().presented());
            replacement.close();
            assertDoesNotThrow(() -> device.windowClosing(window.handle));
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void terminalSubmitAndOldFenceReleaseAcquiredSurfaceBeforeRealNativeClose(NativeEnvironment.Backend api) throws Exception {
        var payload = NativeTestSupport.locate(directory);
        try (var env = new NativeEnvironment(payload, api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var scratch = Arena.ofConfined(); var window = new NativeWindowSurfaceTest.Window()) {
            var d = new Driver(scratch, payload.libraryPath());
            for (int fault = 0; fault < 4; ++fault) {
                d.status = d.flags = 0;
                d.failBeforeSubmit = d.loseOnWait = false;
                try (var runtime = env.createRuntime(d.bindings); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                     var device = new LucioraGpuDevice(runtime, renderer, true, directory);
                     var surface = device.createSurface(window.handle, () -> false, device.getDeviceInfo().features().dxgiSurface());
                     var texture = device.createTexture("display", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 8, 4, 1, 1);
                     var view = device.createTextureView(texture)) {
                    surface.configure(CONFIG);
                    var encoder = device.createCommandEncoder();
                    try (var oldBatch = new CommandTape(renderer); var old = oldBatch.createFence()) {
                        oldBatch.submit(); // Keep the result unpublished until the explicit wait below.
                        surface.acquireNextTexture();
                        // An unconfigured frontend shares the device without owning its native swapchain.
                        try (var unused = device.createSurface(window.handle, () -> false, device.getDeviceInfo().features().dxgiSurface())) {
                            assertFalse(unused.isAcquired());
                        }
                        if (fault == 3) {
                            d.loseOnWait = true;
                            assertThrows(GpuDeviceLossException.class, renderer::pollCompleted);
                        } else {
                            surface.blitFromTexture(encoder, view);
                            d.status = 1;
                            d.flags = fault == 2 ? 1 : 0;
                            d.failBeforeSubmit = fault == 0;
                            var committed = new AtomicInteger();
                            TerrainTestPass.batch(device).onSubmitted(committed::incrementAndGet);
                            if (fault == 2)
                                assertThrows(GpuDeviceLossException.class, encoder::submit);
                            else
                                assertThrows(IllegalStateException.class, encoder::submit);
                            assertEquals(fault == 0 ? 0 : 1, committed.get());
                            assertEquals(fault != 0, d.lastSequence > 0);
                        }
                        assertFalse(surface.isAcquired());
                        assertThrows(IllegalStateException.class, surface::acquireNextTexture);
                        assertFalse(surface.isAcquired());
                        int submissions = d.submits;
                        assertThrows(IllegalStateException.class, renderer::pollCompleted);
                        assertEquals(submissions, d.submits);
                    }
                }
            }
        }
    }
}
