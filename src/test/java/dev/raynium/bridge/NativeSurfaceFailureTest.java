package dev.raynium.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertDoesNotThrow;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.device.GpuDeviceLossException;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.raynium.client.renderpearl.CommandTape;
import dev.raynium.client.renderpearl.RayniumGpuDevice;
import dev.raynium.client.renderpearl.TerrainTestPass;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.atomic.AtomicInteger;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
import org.lwjgl.sdl.SDLVideo;
@Tag("native")
class NativeSurfaceFailureTest {
    @TempDir
    Path directory;
    private static final GpuSurface.Configuration CONFIG = new GpuSurface.Configuration(64, 32, GpuSurface.PresentMode.IMMEDIATE);

    /** Inject faults at the C boundary while using the staged library for device work and destruction. */
    private static final class Driver {
        final NativeBindings bindings;
        private final MethodHandle createSwapchain, resizeSwapchain, submit, wait;
        int outcome = -1, status, flags, submits, waits;
        boolean failBeforeSubmit, loseOnWait;
        int creates, resizes;
        Runnable configurationFailure;
        long lastSequence;
        boolean targetedSurface;
        Driver(Arena arena, Path dll) throws ReflectiveOperationException {
            var symbols = SymbolLookup.libraryLookup(NativePlatform.current().libraryLookupPath(dll), arena);
            var linker = Linker.nativeLinker();
            var create = FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, ADDRESS);
            var resize = FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS);
            var sub = FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, ADDRESS);
            var await = FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG, JAVA_LONG, ADDRESS);
            createSwapchain = linker.downcallHandle(symbols.find("rn_create_swapchain").orElseThrow(), create);
            resizeSwapchain = linker.downcallHandle(symbols.find("rn_resize_swapchain").orElseThrow(), resize);
            submit = linker.downcallHandle(symbols.find("rn_submit_frame").orElseThrow(), sub);
            wait = linker.downcallHandle(symbols.find("rn_wait_submit").orElseThrow(), await);
            var lookup = MethodHandles.lookup();
            var createStub = linker.upcallStub(lookup.findVirtual(Driver.class, "createSwapchain", create.toMethodType()).bindTo(this), create, arena);
            var resizeStub = linker.upcallStub(lookup.findVirtual(Driver.class, "resizeSwapchain", resize.toMethodType()).bindTo(this), resize, arena);
            var subStub = linker.upcallStub(lookup.findVirtual(Driver.class, "submit", sub.toMethodType()).bindTo(this), sub, arena);
            var waitStub = linker.upcallStub(lookup.findVirtual(Driver.class, "waitSubmit", await.toMethodType()).bindTo(this), await, arena);
            bindings = new NativeBindings(name -> switch (name) {
                case "rn_create_swapchain" -> Optional.of(createStub);
                case "rn_resize_swapchain" -> Optional.of(resizeStub);
                case "rn_submit_frame" -> Optional.of(subStub);
                case "rn_wait_submit" -> Optional.of(waitStub);
                default -> symbols.find(name);
            });
        }
        private int createSwapchain(MemorySegment renderer, MemorySegment descriptor, MemorySegment output) throws Throwable {
            ++creates;
            if (configurationFailure == null)
                return (int)createSwapchain.invokeExact(renderer, descriptor, output);
            output.reinterpret(ADDRESS.byteSize()).set(ADDRESS, 0, MemorySegment.NULL);
            configurationFailure.run();
            return 1;
        }
        private int resizeSwapchain(MemorySegment chain, MemorySegment descriptor) throws Throwable {
            ++resizes;
            if (configurationFailure == null)
                return (int)resizeSwapchain.invokeExact(chain, descriptor);
            configurationFailure.run();
            return 1;
        }
        private int submit(MemorySegment renderer, MemorySegment batch, MemorySegment output) throws Throwable {
            ++submits;
            targetedSurface = batch.reinterpret(96).get(ADDRESS, 8).address() != 0;
            var result = output.reinterpret(NativeBindings.SUBMIT_BYTES);
            if (failBeforeSubmit)
                result.fill((byte)0);
            else if ((int)submit.invokeExact(renderer, batch, output) != 0)
                return 1;
            lastSequence = result.get(JAVA_LONG, 0);
            if (status != 0 && lastSequence != 0) {
                var progress = result.asSlice(8);
                if ((int)wait.invokeExact(renderer, lastSequence, -1L, progress) != 0)
                    return 1;
            }
            apply(result.asSlice(8));
            if (status != 0)
                result.set(JAVA_INT, 52, flags | 2);
            return status;
        }
        private void apply(MemorySegment progress) {
            if (outcome < 0 || !targetedSurface)
                return;
            progress.set(JAVA_INT, 36, outcome == 0 ? 0 : outcome);
            progress.set(JAVA_INT, 40, outcome);
        }
        private int waitSubmit(MemorySegment renderer, long sequence, long timeout, MemorySegment output) throws Throwable {
            ++waits;
            int status = (int)wait.invokeExact(renderer, sequence, timeout, output);
            var progress = output.reinterpret(NativeBindings.WAIT_BYTES);
            apply(progress);
            if (loseOnWait) {
                progress.set(JAVA_INT, 44, 3);
                return 1;
            }
            return status;
        }
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void transientConfigurationFailureRetriesOncePerFrameAndPreservesOffscreenWork(NativeEnvironment.Backend api) throws Exception {
        var payload = NativeTestSupport.locate(directory);
        try (var env = new NativeEnvironment(payload, api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var scratch = Arena.ofConfined(); var window = new NativeSwapchainTest.Window()) {
            var d = new Driver(scratch, payload.libraryPath());
            try (var runtime = env.createRuntime(d.bindings); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                 var device = new RayniumGpuDevice(runtime, renderer, true);
                 var surface = device.createSurface(window.handle, () -> false);
                 var texture = device.createTexture("display", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 8, 4, 1, 1);
                 var view = device.createTextureView(texture)) {
                var encoder = device.createCommandEncoder();
                var region = new CommandTape.Region((NativeTexture)texture, 0, 0, 0, 0, 8, 4);
                for (int capture = 1; capture <= 2; ++capture) {
                    int configurationCalls = d.creates + d.resizes;
                    int waits = d.waits;
                    d.configurationFailure = () -> {};
                    surface.configure(CONFIG);
                    assertEquals(configurationCalls + 1, d.creates + d.resizes);
                    assertEquals(waits + 1, d.waits);
                    assertTrue(surface.isSuboptimal());
                    surface.acquireNextTexture();
                    assertFalse(surface.isAcquired());
                    assertEquals(configurationCalls + 1, d.creates + d.resizes);

                    var batch = TerrainTestPass.batch(device);
                    batch.clearColor(region, 0, 1, 0, 1);
                    batch.captureColor(region, capture);
                    encoder.submit();
                    assertFalse(d.targetedSurface);
                    renderer.flush();
                    assertEquals(255, Byte.toUnsignedInt(renderer.pollCapture(capture).orElseThrow().rgba()[1]));

                    d.configurationFailure = null;
                    surface.acquireNextTexture();
                    assertTrue(surface.isAcquired());
                    assertEquals(configurationCalls + 2, d.creates + d.resizes);
                    surface.blitFromTexture(encoder, view);
                    encoder.submit();
                    surface.present();
                    assertEquals(0, renderer.flush());
                }
                assertEquals(2, d.creates);
                assertEquals(2, d.resizes);
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void failedConfigurationReportsDeviceLossEvenIfWindowBecameHidden(NativeEnvironment.Backend api) throws Exception {
        var payload = NativeTestSupport.locate(directory);
        try (var env = new NativeEnvironment(payload, api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var scratch = Arena.ofConfined()) {
            for (boolean resize : new boolean[] {false, true}) {
                for (boolean hideDuringFailure : new boolean[] {false, true}) {
                    try (var window = new NativeSwapchainTest.Window()) {
                        var d = new Driver(scratch, payload.libraryPath());
                        try (var runtime = env.createRuntime(d.bindings); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                             var device = new RayniumGpuDevice(runtime, renderer, true);
                             var surface = device.createSurface(window.handle, () -> false)) {
                            if (resize)
                                surface.configure(CONFIG);
                            if (hideDuringFailure) {
                                window.hide(renderer);
                                surface.configure(CONFIG);
                                window.show(renderer);
                            }
                            int configurationCalls = d.creates + d.resizes;
                            d.configurationFailure = () -> {
                                if (hideDuringFailure) {
                                    SDLVideo.SDL_HideWindow(window.handle);
                                    window.pump();
                                }
                                d.loseOnWait = true;
                            };
                            if (hideDuringFailure) {
                                assertThrows(GpuDeviceLossException.class, surface::acquireNextTexture);
                                assertFalse(window.surface.presentable().getAsBoolean());
                            } else {
                                assertThrows(GpuDeviceLossException.class, () -> surface.configure(CONFIG));
                            }
                            assertEquals(configurationCalls + 1, d.creates + d.resizes);
                            assertTrue(renderer.isPoisoned());
                            assertFalse(surface.isAcquired());
                        }
                    }
                }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void drainSurfaceIsSafeAfterDeviceClose(NativeEnvironment.Backend api) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var window = new NativeSwapchainTest.Window()) {
            var device = new RayniumGpuDevice(runtime, renderer, true);
            try (device; var chain = window.createSwapchain(renderer, NativeSwapchain.PresentMode.IMMEDIATE);
                 var texture = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
                 var tape = new CommandTape(renderer)) {
                tape.clearColor(new CommandTape.Region(texture, 0, 0, 0, 0, 8, 4), 1, 0, 0, 1);
                tape.blitToSurface(texture, 0, chain);
                try (var fence = tape.createFence()) {
                    tape.submit();
                    assertTrue(fence.awaitCompletion(-1));
                }
            }
            assertTrue(renderer.isClosed());
            assertDoesNotThrow(device::drainSurface);
        }
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void unavailableSurfaceDefersConfigurationAndPreservesOffscreenWork(NativeEnvironment.Backend api) throws Exception {
        var payload = NativeTestSupport.locate(directory);
        try (var env = new NativeEnvironment(payload, api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var scratch = Arena.ofConfined(); var window = new NativeSwapchainTest.Window()) {
            var d = new Driver(scratch, payload.libraryPath());
            try (var runtime = env.createRuntime(d.bindings); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                 var device = new RayniumGpuDevice(runtime, renderer, true);
                 var surface = device.createSurface(window.handle, () -> false);
                 var texture = device.createTexture("display", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 8, 4, 1, 1);
                 var view = device.createTextureView(texture);
                 var depth = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.DEPTH32F, NativeTexture.ATTACHMENT);
                 var atlas = renderer.createTexture(1, 1, 1, NativeTexture.Format.RGBA8);
                 var light = renderer.createTexture(1, 1, 1, NativeTexture.Format.RGBA8);
                 var queries = device.createTimestampQueryPool(1);
                 var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 8 * 4 * 4)) {
                byte[] white = {-1, -1, -1, -1};
                atlas.upload(0, 0, 0, 1, 1, white);
                light.upload(0, 0, 0, 1, 1, white);
                var encoder = device.createCommandEncoder();
                window.hide(renderer);
                surface.configure(new GpuSurface.Configuration(1, 1, GpuSurface.PresentMode.FIFO));
                assertNull(renderer.swapchain);
                assertFalse(surface.isSuboptimal());
                surface.acquireNextTexture();
                assertFalse(surface.isAcquired());
                encoder.submit();
                assertFalse(d.targetedSurface);
                window.show(renderer);
                assertTrue(surface.isSuboptimal());
                surface.configure(CONFIG);
                device.beforeWindowModeChange(window.handle);
                assertTrue(SDLVideo.SDL_SetWindowSize(window.handle, 800, 480));
                window.sync();
                assertTrue(surface.isSuboptimal());
                for (int outcome : new int[] {4, 2, 5, 0}) {
                    surface.acquireNextTexture();
                    encoder.submit();
                    assertTrue(surface.isAcquired());
                    assertFalse(d.targetedSurface);
                    d.outcome = outcome;
                    if (outcome == 5)
                        window.hide(renderer);
                    var batch = TerrainTestPass.batch(device);
                    var image = (NativeTexture)texture;
                    var area = new CommandTape.Region(image, 0, 0, 0, 0, 8, 4);
                    batch.clearColor(area, 1, 0, 0, 1);
                    boolean terrain = outcome == 5 || outcome == 0;
                    if (terrain) {
                        var frame = NativeTestSupport.solidFrame(outcome == 5 ? 1 : 2);
                        frame.instances = List.of(new TerrainFixture.Instance(0, 0, 0, 0));
                        frame.visible = List.of(new TerrainFixture.Visible(9, -1, 0, 0, 1));
                        if (outcome == 5)
                            frame.meshes = List.of(new TerrainFixture.Mesh(9, NativeRenderPearlTest.terrainQuad(128), 8, 0));
                        var storage = batch.acquireViewStorage();
                        var snapshot = batch.addView(storage, frame.marshal(storage));
                        TerrainTestPass.record(batch, snapshot, image, depth, atlas, light);
                        encoder.writeTimestamp(queries, 0);
                        encoder.copyTextureToBuffer(texture, read, 0, () -> {}, 0);
                    }
                    batch.captureColor(area, 100 + outcome);
                    surface.blitFromTexture(encoder, view);
                    try (var fence = encoder.createFence()) {
                        encoder.submit();
                        assertTrue(d.targetedSurface);
                        assertTrue(fence.awaitCompletion(-1));
                        assertEquals((byte)(terrain ? 128 : 255), renderer.pollCapture(100 + outcome).orElseThrow().rgba()[0]);
                        if (terrain) {
                            assertTrue(queries.getValue(0).isPresent());
                            try (var mapped = read.slice().map(true, false)) {
                                for (int i = 0; i < 32; ++i)
                                    assertEquals(0xff000080, mapped.data().getInt(4 * i));
                            }
                        }
                    }
                    d.outcome = -1;
                    encoder.submit();
                    assertFalse(d.targetedSurface);
                    surface.present();
                    assertFalse(surface.isAcquired());
                    assertEquals(outcome == 2 || outcome == 4, surface.isSuboptimal());
                    if (outcome == 5) {
                        surface.acquireNextTexture();
                        assertFalse(surface.isAcquired());
                        window.show(renderer);
                        assertTrue(surface.isSuboptimal());
                    }
                    surface.configure(CONFIG);
                    assertFalse(surface.isSuboptimal());
                }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.raynium.bridge.NativeTestSupport#supportedBackends")
    void terminalSubmitAndOldFenceReleaseAcquiredSurfaceBeforeRealNativeClose(NativeEnvironment.Backend api) throws Exception {
        var payload = NativeTestSupport.locate(directory);
        try (var env = new NativeEnvironment(payload, api, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var scratch = Arena.ofConfined(); var window = new NativeSwapchainTest.Window()) {
            var d = new Driver(scratch, payload.libraryPath());
            for (int fault = 0; fault < 4; ++fault) {
                d.status = d.flags = 0;
                d.failBeforeSubmit = d.loseOnWait = false;
                try (var runtime = env.createRuntime(d.bindings); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                     var device = new RayniumGpuDevice(runtime, renderer, true);
                     var surface = device.createSurface(window.handle, () -> false);
                     var texture = device.createTexture("display", GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_COPY_SRC, GpuFormat.RGBA8_UNORM, 8, 4, 1, 1);
                     var view = device.createTextureView(texture)) {
                    surface.configure(CONFIG);
                    var encoder = device.createCommandEncoder();
                    try (var oldBatch = new CommandTape(renderer); var old = oldBatch.createFence()) {
                        oldBatch.submit(); // Keep the result unpublished until the explicit wait below.
                        surface.acquireNextTexture();
                        // An unconfigured frontend shares the device without owning its native swapchain.
                        try (var unused = device.createSurface(window.handle, () -> false)) {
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
