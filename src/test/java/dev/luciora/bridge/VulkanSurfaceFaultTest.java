package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNotSame;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.device.GpuDeviceLossException;
import com.mojang.renderpearl.api.device.GpuSurface.PresentMode;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.renderpearl.LucioraQueryPool;
import dev.luciora.client.renderpearl.TerrainTestPass;
import dev.luciora.client.terrain.MeshPayload;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.ReadOnlyBufferException;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.locks.LockSupport;
import net.minecraft.client.gui.GuiPipeline;
import net.minecraft.client.renderer.RenderPassLayouts;
import net.minecraft.resources.Identifier;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledOnOs;
import org.junit.jupiter.api.condition.OS;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.EnumSource;
import org.junit.jupiter.params.provider.ValueSource;
import org.lwjgl.sdl.SDLVideo;
@Tag("native")
@Tag("vulkan-surface-fault")
class VulkanSurfaceFaultTest {
    private final TextureReadbacks readbacks = new TextureReadbacks();
    @TempDir
    Path directory;
    private static final int LOST = -4, SUBOPTIMAL = 1000001003, OUT_OF_DATE = -1000001004, SURFACE_LOST = -1000000000;
    private static final GpuSurface.Configuration CONFIG = new GpuSurface.Configuration(640, 360, GpuSurface.PresentMode.IMMEDIATE);
    private static final int TEXTURE_USAGE = GpuTexture.USAGE_RENDER_ATTACHMENT | GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_COPY_SRC | GpuTexture.USAGE_COPY_DST;

    private record Probe(MethodHandle arm, MethodHandle counter) {
        static Probe load(Arena arena) {
            var library = SymbolLookup.libraryLookup(Path.of(System.getProperty("luciora.test.surface-layer")), arena);
            var linker = Linker.nativeLinker();
            return new Probe(linker.downcallHandle(library.find("armSurfaceFault").orElseThrow(),
                                                   FunctionDescriptor.ofVoid(JAVA_INT, JAVA_INT)),
                             linker.downcallHandle(library.find("surfaceFaultCounter").orElseThrow(),
                                                   FunctionDescriptor.of(JAVA_INT, JAVA_INT)));
        }
        void inject(int site, int status) throws Throwable {
            arm.invokeExact(site, status);
        }
        int count(int kind) throws Throwable {
            return (int)counter.invokeExact(kind);
        }
    }

    private static final class WorkerGate implements AutoCloseable {
        private final MethodHandle control;
        WorkerGate(Arena arena, int site) throws Throwable {
            var library = SymbolLookup.libraryLookup(Path.of(System.getProperty("luciora.test.surface-layer")), arena);
            control = Linker.nativeLinker().downcallHandle(library.find("pauseWorker").orElseThrow(), FunctionDescriptor.of(JAVA_INT, JAVA_INT));
            assertEquals(1, (int)control.invokeExact(site));
        }
        void await() throws Throwable {
            assertEquals(1, (int)control.invokeExact(-1));
        }
        @Override
        public void close() {
            try {
                assertEquals(1, (int)control.invokeExact(0), "Worker gate timed out");
            } catch (RuntimeException | Error failure) {
                throw failure;
            } catch (Throwable failure) {
                throw new AssertionError(failure);
            }
        }
        CompletableFuture<Void> releaseDuring(String operation) {
            var owner = Thread.currentThread();
            return CompletableFuture.runAsync(() -> {
                long deadline = System.nanoTime() + 5_000_000_000L;
                while (System.nanoTime() < deadline) {
                    for (var frame : owner.getStackTrace())
                        if (frame.getMethodName().equals(operation)) {
                            close();
                            return;
                        }
                    LockSupport.parkNanos(100_000);
                }
                close();
                throw new AssertionError("Owner did not enter " + operation);
            });
        }
    }

    @Test
    void dequeuedPacketKeepsInputsAndFenceUntilWorkerSubmits() throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofShared();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var window = new NativeWindowSurfaceTest.Window(); var chain = window.attach(renderer, 64, 32, PresentMode.IMMEDIATE);
             var texture = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var pool = new LucioraQueryPool(renderer, 1)) {
            int source = GpuBuffer.USAGE_COPY_SRC | GpuBuffer.USAGE_MAP_WRITE;
            renderer.createBuffer(source, 192, null, null).close();
            renderer.flush();
            var batch = device.currentBatch();
            var storage = batch.acquireViewStorage(true);
            var mesh = new MeshPayload(1, ByteBuffer.allocate(112), 2);
            var order = ByteBuffer.allocate(24).order(ByteOrder.nativeOrder());
            for (int index : new int[] {0, 1, 2, 2, 3, 0})
                order.putInt(index);
            var indices = mesh.copyIndices(order.flip(), 4);
            var verticesView = mesh.directVertices();
            var indicesView = indices.directBuffer();
            verticesView.position(verticesView.limit());
            indicesView.position(indicesView.limit());
            storage.begin(0, 0, 1, 1, 0);
            var layout = mesh.uploadLayout();
            storage.meshPooled(1, mesh.pin(), mesh.vertexCount, mesh.mode, layout.groupQuadCounts, mesh.layoutFlags, layout.minBounds, layout.maxBounds, layout.originalQuadGroups, mesh);
            storage.indexPooled(1, indices.pin(), indices.count, indices);
            batch.addPooledView(storage, NativeTestSupport.solidFrame(1));
            var region = new CommandTape.Region(texture, 0, 0, 0, 0, 8, 4);
            batch.clearColor(region, 1, 0, 0, 1);
            readbacks.copy(renderer, batch, region, 73);
            batch.writeTimestamp(pool, 0);
            batch.blitToSurface(texture, 0, chain.state());
            var encoder = device.createCommandEncoder();
            try (var fence = batch.createFence(); var gate = new WorkerGate(arena, 5)) {
                encoder.submit();
                gate.await();
                assertThrows(ReadOnlyBufferException.class, () -> verticesView.put(0, (byte)1));
                assertThrows(ReadOnlyBufferException.class, () -> indicesView.putInt(0, 3));
                mesh.releaseVertices();
                indices.releaseBuffer();
                assertTrue(mesh.hasVertices());
                assertNotNull(indices.directBuffer());
                // Both pools must return a live allocation while the worker is still inside AcquireNext.
                try (var shadow = renderer.createBuffer(source, 192, null, null);
                     var rotated = renderer.createFenceRotatedBuffer(source, 512 * 1024, null, NativeBuffer.WriteSource.TRANSIENT)) {
                    assertTrue(shadow.handle() > 0);
                    assertTrue(rotated.handle() > 0);
                }
                assertTrue(readbacks.take(renderer, 73).isEmpty());
                assertTrue(pool.getValue(0).isEmpty());
                assertFalse(fence.awaitCompletion(0));
                var next = device.currentBatch();
                assertNotSame(storage, next.acquireViewStorage(true));
                var release = gate.releaseDuring("enqueueFrame");
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
                release.join();
                assertTrue(pool.getValue(0).isPresent());
                assertEquals(255, Byte.toUnsignedInt(readbacks.take(renderer, 73).orElseThrow().rgba()[0]));
                assertSame(storage, device.currentBatch().acquireViewStorage(true));
                assertFalse(mesh.hasVertices());
                assertNull(indices.directBuffer());
            }
        }
    }

    @Test
    void reloadsMaterialsWhilePreviousDrawIsHeldOnGpu() throws Throwable {
        try (var arena = Arena.ofConfined()) {
            new NativeShaderResourcesTest().checkInFlightReload(directory, NativeEnvironment.Backend.VULKAN, NativeShaderResourcesTest.queueGate(arena));
        }
    }

    @ParameterizedTest
    @ValueSource(longs = {0, 50_000_000L})
    void coldResourcesAndEarlierFenceWorkWhileNextAcquireIsPaused(long timeout) throws Throwable {
        try (var arena = Arena.ofShared();
             var env = new NativeEnvironment(NativeTestSupport.locate(directory), NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(),
                                             NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var window = new NativeWindowSurfaceTest.Window(); var chain = window.attach(renderer, 64, 32, PresentMode.IMMEDIATE);
             var output = renderer.createTexture(4, 2, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var first = new CommandTape(renderer); var earlier = first.createFence(); var presenting = new CommandTape(renderer);
             var sources = new NativeRenderPearlTest.Sources()) {
            var library = SymbolLookup.libraryLookup(Path.of(System.getProperty("luciora.test.surface-layer")), arena);
            var atomSize = Linker.nativeLinker().downcallHandle(library.find("surfaceTestAtomSize").orElseThrow(), FunctionDescriptor.of(ValueLayout.JAVA_LONG));
            assertEquals((long)atomSize.invokeExact(), runtime.deviceInfo().transfer().hostCoherentAtomSize());
            var gpuGate = NativeShaderResourcesTest.queueGate(arena);
            var pipeline = TestPipelines.copy(GuiPipeline.DEFAULT.pipeline())
                               .withLocation(Identifier.parse("luciora:test_gui"))
                               .withCull(false)
                               .withPrimitiveTopology(PrimitiveTopology.TRIANGLES)
                               .build();
            var pending = TestPipelines.compile(device, pipeline, sources, Runnable::run).join();
            var encoder = device.createCommandEncoder();
            gpuGate.set(runtime, true);
            boolean held = true;
            try (var gate = new WorkerGate(arena, 5)) {
                var probe = Probe.load(arena);
                var submitted = new AtomicInteger();
                first.clearColor(new CommandTape.Region(output, 0, 0, 0, 0, 4, 2), 0, 0, 0, 1);
                first.onSubmitted(submitted::incrementAndGet);
                first.submit();
                long deadline = System.nanoTime() + 5_000_000_000L;
                while (submitted.get() == 0 && System.nanoTime() < deadline)
                    renderer.pollCompleted();
                assertEquals(1, submitted.get());
                // No frontend polling and no readbacks while this submission is held on the GPU.
                int samples = probe.count(5);
                Thread.sleep(40);
                assertEquals(samples, probe.count(5));
                presenting.clearColor(new CommandTape.Region(output, 0, 0, 0, 0, 4, 2), 1, 0, 0, 1);
                presenting.blitToSurface(output, 0, chain.state());
                presenting.submit();
                gate.await();
                assertFalse(earlier.awaitCompletion(0));
                gpuGate.set(runtime, false);
                held = false;
                assertTrue(earlier.awaitCompletion(timeout));
                try (var shader = pending.finishCompile();
                     var texture = device.createTexture("cold target", TEXTURE_USAGE, GpuFormat.RGBA8_UNORM, 4, 2, 1, 1);
                     var view = device.createTextureView(texture);
                     var cb = device.createBuffer(null, GpuBuffer.USAGE_UNIFORM, NativeRenderPearlTest.constants(true));
                     var vertices = device.createFenceRotatedBuffer(GpuBuffer.USAGE_VERTEX | GpuBuffer.USAGE_MAP_WRITE,
                                                                    (16L << 20) + 48, NativeBuffer.WriteSource.TRANSIENT);
                     var queries = device.createTimestampQueryPool(1)) {
                    byte[] red = new byte[32];
                    for (int i = 0; i < 32; i += 4)
                        red[i] = red[i + 3] = (byte)255;
                    ((NativeTexture)texture).upload(0, 0, 0, 4, 2, red);
                    try (var mapped = vertices.map(0, 48, false, true)) {
                        var bytes = mapped.data();
                        for (float[] xy : new float[][] {{-1, -1}, {3, -1}, {-1, 3}})
                            bytes.putFloat(xy[0]).putFloat(xy[1]).putFloat(0).putInt(-1);
                    }
                    try (var pass = encoder.createRenderPass(() -> "cold resources", RenderPassLayouts.COLOR_ONLY, view, Optional.empty())) {
                        pass.setPipeline(shader);
                        pass.setVertexBuffer(0, vertices.slice(0, 48));
                        pass.setUniform("DynamicTransforms", cb);
                        pass.setUniform("Projection", cb);
                        pass.enableScissor(0, 0, 2, 2);
                        pass.draw(3, 1, 0, 0);
                        pass.writeTimestamp(queries, 0);
                    }
                    readbacks.copy(renderer, device.currentBatch(), new CommandTape.Region((NativeTexture)texture, 0, 0, 0, 0, 4, 2), 99);
                    var release = gate.releaseDuring("enqueueFrame");
                    encoder.submit();
                    release.join();
                    vertices.close();
                    renderer.flush();
                    assertTrue(queries.getValue(0).isPresent());
                    var bytes = readbacks.take(renderer, 99).orElseThrow().rgba();
                    assertEquals(32, bytes.length);
                    var pixels = ByteBuffer.wrap(bytes).order(ByteOrder.nativeOrder());
                    for (int i = 0; i < 8; ++i)
                        assertEquals(i % 4 < 2 ? 0xff00ff00 : 0xff0000ff, pixels.getInt());
                }
            } finally {
                if (held)
                    gpuGate.set(runtime, false);
            }
        }
    }

    @Test
    void publicViewCopiesForeignParametersWhenTheEncoderOwnsTheStorage() throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofShared();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var window = new NativeWindowSurfaceTest.Window();
             var chain = window.attach(renderer, 64, 32, PresentMode.IMMEDIATE);
             var color = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var depth = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.DEPTH32F, NativeTexture.ATTACHMENT);
             var atlas = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8);
             var light = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8);
             var first = new CommandTape(renderer)) {
            byte[] white = {-1, -1, -1, -1};
            atlas.upload(0, 0, 0, 1, 1, white);
            light.upload(0, 0, 0, 1, 1, white);
            var region = new CommandTape.Region(color, 0, 0, 0, 0, 8, 4);
            first.clearColor(region, 0, 0, 0, 1);
            first.blitToSurface(color, 0, chain.state());
            var encoder = device.createCommandEncoder();
            try (var gate = new WorkerGate(arena, 5)) {
                first.submit();
                gate.await();
                var second = device.currentBatch();
                var pooled = second.acquireViewStorage();
                try (var external = new NativeFrameBuffer()) {
                    var frame = NativeTestSupport.solidFrame(2);
                    frame.instances = List.of(new TerrainFixture.Instance(0, 0, 0, 0));
                    frame.visible = List.of(new TerrainFixture.Visible(9, -1, 0, 0, 1));
                    frame.meshes = List.of(new TerrainFixture.Mesh(9, NativeRenderPearlTest.terrainQuad(128), 8, 0));
                    var view = second.addView(pooled, frame.marshal(external));
                    TerrainTestPass.record(second, view, color, depth, atlas, light);
                    readbacks.copy(renderer, second, region, 61);
                    var release = gate.releaseDuring("enqueueFrame");
                    encoder.submit();
                    release.join();
                    // External views are copied by the end of the downcall.
                    external.visibleSegment().fill((byte)0);
                }
            }
            renderer.flush();
            var rgba = readbacks.take(renderer, 61).orElseThrow().rgba();
            var pixels = ByteBuffer.wrap(rgba).order(ByteOrder.nativeOrder()).asIntBuffer();
            assertEquals(32, pixels.remaining());
            while (pixels.hasRemaining())
                assertEquals(0xff000080, pixels.get());
        }
    }

    @Test
    void preflightFailurePreservesPreviousBatchReadbacksInsideAndAfterTerminalCallback() throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofShared();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var window = new NativeWindowSurfaceTest.Window(); var chain = window.attach(renderer, 64, 32, PresentMode.IMMEDIATE);
             var texture = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var pool = new LucioraQueryPool(renderer, 1);
             var read = renderer.createBuffer(GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 4, null, null);
             var tape = new CommandTape(renderer); var gate = new WorkerGate(arena, 4)) {
            var region = new CommandTape.Region(texture, 0, 0, 0, 0, 8, 4);
            var bytes = arena.allocate(JAVA_INT);
            bytes.set(JAVA_INT, 0, 17);
            tape.writeBuffer(read, 0, bytes.asSlice(0, 4));
            tape.clearColor(region, 1, 0, 0, 1);
            readbacks.copy(renderer, tape, region, 19);
            tape.writeTimestamp(pool, 0);
            tape.blitToSurface(texture, 0, chain.state());
            var completed = new AtomicInteger();
            tape.onCompleted(() -> {assertTrue(pool.getValue(0).isPresent()); completed.incrementAndGet(); });
            tape.submit();
            gate.await();
            assertEquals(0, renderer.waitSubmit(1, 0).completedSequence());
            assertTrue(pool.getValue(0).isEmpty());
            assertTrue(readbacks.take(renderer, 19).isEmpty());
            assertEquals(0, completed.get());
            // The worker is still inside Present. Prepare has already returned the
            // borrowed storage and made room for one more packet.
            var queued = renderer.submitFrame(MemorySegment.NULL, MemorySegment.NULL, null);
            assertEquals(1, queued.progress().consumed());
            assertEquals(0, queued.progress().submitted());
            var bad = arena.allocate(8, 8);
            bad.set(JAVA_INT, 0, -1);
            bad.set(JAVA_INT, 4, 8);
            var release = gate.releaseDuring("enqueueFrame");
            assertThrows(IllegalStateException.class, () -> { renderer.submitFrame(bad, MemorySegment.NULL, null); renderer.flush(); });
            release.join();
            assertEquals(1, completed.get());
            assertTrue(pool.getValue(0).isPresent());
            assertEquals(255, Byte.toUnsignedInt(readbacks.take(renderer, 19).orElseThrow().rgba()[0]));
            try (var map = read.slice().map(true, false)) {
                assertEquals(17, map.data().getInt(0));
            }
            assertThrows(IllegalStateException.class, renderer::pollCompleted);
            assertThrows(IllegalStateException.class, () -> renderer.createQueryPool(1));
        }
    }

    enum Failure {
        BEGIN_FRAME(1),
        PREPARE_IMAGE(2),
        QUEUE_SUBMIT(3),
        PRESENT_LOST(4),
        OLD_FENCE(1);
        final int operation;
        Failure(int operation) {
            this.operation = operation;
        }
    }

    @ParameterizedTest
    @EnumSource
    void nativeFailureReleasesSurfaceAndDestroysInflightRenderer(Failure fault) throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofConfined()) {
            var probe = Probe.load(arena);
            try (var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
                 var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                 var window = new NativeWindowSurfaceTest.Window(); var device = new LucioraGpuDevice(runtime, renderer, true, directory);
                 var surface = device.createSurface(window.handle, () -> false, device.getDeviceInfo().features().dxgiSurface());
                 var texture = device.createTexture("source", TEXTURE_USAGE, GpuFormat.RGBA8_UNORM, 8, 4, 1, 1);
                 var view = device.createTextureView(texture); var first = new CommandTape(renderer); var oldFence = first.createFence()) {
                surface.configure(CONFIG);
                var image = (NativeTexture)texture;
                first.clearColor(new CommandTape.Region(image, 0, 0, 0, 0, 8, 4), 1, 0, 0, 1);
                if (fault == Failure.OLD_FENCE)
                    probe.inject(6, 1);
                assertEquals(1, first.submit().sequence());
                if (fault == Failure.BEGIN_FRAME) {
                    try (var second = new CommandTape(renderer)) {
                        assertEquals(2, second.submit().sequence());
                    }
                }
                if (fault != Failure.OLD_FENCE)
                    renderer.flush();
                surface.acquireNextTexture();
                var committed = new AtomicInteger();
                var encoder = device.createCommandEncoder();
                if (fault != Failure.OLD_FENCE) {
                    var batch = TerrainTestPass.batch(device);
                    if (fault == Failure.PREPARE_IMAGE) {
                        batch.copyTexture(new CommandTape.Region(image, 0, 0, 0, 0, 4, 4),
                                          new CommandTape.Region(image, 0, 0, 4, 0, 4, 4));
                    }
                    surface.blitFromTexture(encoder, view);
                    batch.onSubmitted(committed::incrementAndGet);
                }
                probe.inject(fault.operation, LOST);
                if (fault == Failure.OLD_FENCE) {
                    assertThrows(GpuDeviceLossException.class, () -> oldFence.awaitCompletion(-1));
                } else {
                    assertThrows(GpuDeviceLossException.class, () -> { encoder.submit(); renderer.flush(); });
                }
                boolean presented = fault == Failure.PRESENT_LOST;
                boolean acquired = fault != Failure.BEGIN_FRAME && fault != Failure.OLD_FENCE;
                assertEquals(1, probe.count(0));
                assertEquals(acquired ? 1 : 0, probe.count(1));
                assertEquals(presented ? 1 : 0, probe.count(2));
                assertEquals(presented ? 1 : 0, committed.get());
                assertFalse(surface.isAcquired());
                assertThrows(IllegalStateException.class, surface::acquireNextTexture);
                assertThrows(IllegalStateException.class, renderer::pollCompleted);
                if (fault == Failure.OLD_FENCE)
                    probe.inject(6, 0);
            }
            assertEquals(1, probe.count(3));
        }
    }

    @Test
    void hostBytesAndQueriesPublishWhileAdjacentGpuWritesAreStillInFlight() throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofConfined();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var first = new CommandTape(renderer); var second = new CommandTape(renderer);
             var a = first.createFence(); var b = second.createFence();
             var host = renderer.createBuffer(GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 8, null, first::writeBuffer);
             var mapped = host.map(true, false);
             var pool = new LucioraQueryPool(renderer, 2)) {
            var library = SymbolLookup.libraryLookup(Path.of(System.getProperty("luciora.test.surface-layer")), arena);
            var gate = NativeShaderResourcesTest.queueGate(arena);
            var bytes = arena.allocate(JAVA_INT);
            bytes.set(JAVA_INT, 0, 0x44332211);
            first.writeBuffer(host, 0, bytes);
            first.writeTimestamp(pool, 0);
            first.writeTimestamp(pool, 1);
            assertEquals(1, first.submit().sequence());
            assertTrue(a.awaitCompletion(-1));
            assertTrue(pool.getValue(1).isPresent());
            bytes.set(JAVA_INT, 0, 0x12345678);
            second.writeBuffer(host, 4, bytes);
            second.writeTimestamp(pool, 1);
            var callbacks = new AtomicInteger();
            second.onCompleted(() -> {
                assertEquals(0x12345678, mapped.data().getInt(4));
                callbacks.incrementAndGet();
            });
            gate.set(runtime, true);
            try {
                assertEquals(2, second.submit().sequence());
                bytes.fill((byte)0);
                assertTrue(a.awaitCompletion(-1));
                assertEquals(1, renderer.waitSubmit(0, 0).completedSequence());
                assertFalse(b.awaitCompletion(0));
                assertEquals(0x44332211, mapped.data().getInt(0));
                assertEquals(0, mapped.data().getInt(4));
                assertTrue(pool.getValue(0).isPresent());
                var sample = arena.allocate(16, 8);
                var progress = arena.allocate(NativeBindings.WAIT_BYTES, 8);
                assertEquals(0, (int)renderer.bindings.syncQueryPool.invokeExact(NativeTestSupport.handle(renderer),
                                                                                 TerrainTestPass.queryPoolHandle(pool), 1, 1, sample, progress));
                assertEquals(0L, sample.get(ValueLayout.JAVA_LONG, 0));
                assertTrue(pool.getValue(1).isEmpty());
            } finally {
                gate.set(runtime, false);
            }
            assertTrue(b.awaitCompletion(-1));
            assertEquals(1, callbacks.get());
            assertEquals(0x12345678, mapped.data().getInt(4));
            assertTrue(pool.getValue(1).isPresent());
        }
    }

    @Test
    void emptyPacketsExtendOneGpuTicketWhileCaptureAndQueryArePending() throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofConfined();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var image = renderer.createTexture(4, 2, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var pool = new LucioraQueryPool(renderer, 1)) {
            var region = new CommandTape.Region(image, 0, 0, 0, 0, 4, 2);
            try (var warm = new CommandTape(renderer)) {
                warm.clearColor(region, 1, 0, 0, 1);
                assertEquals(1, warm.submit().sequence());
            }
            assertTrue(renderer.awaitSubmission(1, -1));
            for (int seq = 2; seq <= 6; seq++)
                assertEquals(seq, renderer.submitFrame(MemorySegment.NULL, MemorySegment.NULL, null).sequence());
            assertTrue(renderer.awaitSubmission(6, -1));
            var gate = NativeShaderResourcesTest.queueGate(arena);
            gate.set(runtime, true);
            try {
                try (var tape = new CommandTape(renderer)) {
                    readbacks.copy(renderer, tape, region, 211);
                    tape.writeTimestamp(pool, 0);
                    assertEquals(7, tape.submit().sequence());
                }
                for (int seq = 8; seq <= 15; seq++)
                    assertEquals(seq, renderer.submitFrame(MemorySegment.NULL, MemorySegment.NULL, null).sequence());
                var progress = arena.allocate(NativeBindings.WAIT_BYTES, 8);
                var handle = NativeTestSupport.handle(renderer);
                long deadline = System.nanoTime() + 5_000_000_000L;
                do {
                    assertEquals(0, (int)renderer.bindings.waitSubmit.invokeExact(handle, 0L, 0L, progress));
                    if (progress.get(JAVA_LONG, 0) == 15)
                        break;
                    LockSupport.parkNanos(100_000);
                } while (System.nanoTime() < deadline);
                assertEquals(15, progress.get(JAVA_LONG, 0));
                assertEquals(15, progress.get(JAVA_LONG, 8));
                assertEquals(6, progress.get(JAVA_LONG, 16));
                assertTrue(readbacks.take(renderer, 211).isEmpty());
                assertTrue(pool.getValue(0).isEmpty());
            } finally {
                gate.set(runtime, false);
            }
            assertTrue(renderer.awaitSubmission(15, 5_000_000_000L));
            assertTrue(pool.getValue(0).isPresent());
            assertEquals(255, Byte.toUnsignedInt(readbacks.take(renderer, 211).orElseThrow().rgba()[0]));
        }
    }

    @Test
    void reflexMarkersShareSubmitAndPresentIdAcrossRecreationAndDroppedFrames() throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofConfined()) {
            var probe = Probe.load(arena);
            probe.inject(12, 1);
            try (var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
                 var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                 var window = new NativeWindowSurfaceTest.Window(); var output = window.attach(renderer, PresentMode.IMMEDIATE);
                 var texture = renderer.createTexture(16, 16, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK)) {
                assertTrue((runtime.deviceInfo().flags() & 64) != 0);
                var empty = MemorySegment.NULL;
                var blit = arena.allocate(24, 8);
                blit.set(JAVA_INT, 0, 6);
                blit.set(JAVA_INT, 4, 24);
                blit.set(JAVA_LONG, 8, texture.handle());
                var base = output.state();
                int flags = base.flags() | NativeRenderer.SurfaceState.REFLEX_BOOST;
                var state = new NativeRenderer.SurfaceState(base.width(), base.height(), flags, 0, 8334);
                assertFalse(renderer.waitPacing(state, 100_000_000));
                assertTrue(renderer.submitFrame(blit, empty, empty, state, empty, false, false).success());
                renderer.flush();
                assertEquals(0, probe.count(10));
                int initialModes = probe.count(8);
                int initialChains = probe.count(7);
                for (int i = 0; i < 3; ++i) {
                    // Recreate before the second measured frame, after its frontend markers.
                    var frame = i == 1 ? new NativeRenderer.SurfaceState(base.width(), base.height(), flags | NativeRenderer.SurfaceState.RECREATE, 0, 8334) : state;
                    assertTrue(renderer.waitPacing(frame, 100_000_000));
                    renderer.markLatency(NativeRenderer.LatencyMarker.TRIGGER_FLASH);
                    renderer.markLatency(NativeRenderer.LatencyMarker.INPUT_SAMPLE);
                    assertTrue(renderer.submitFrame(blit, empty, empty, frame, empty, true, false).success());
                    renderer.flush();
                }
                assertEquals(3, probe.count(13));
                assertEquals(initialModes + 1, probe.count(8));
                assertEquals(initialChains + 1, probe.count(7));
                assertEquals(8334, probe.count(11));
                assertEquals(1, probe.count(12));
                var samples = new AtomicInteger();
                renderer.drainTelemetry(record -> {
                    assertTrue((record.get(JAVA_INT, 8) & 2) != 0);
                    assertEquals(11_000, record.get(JAVA_LONG, 224));
                    assertEquals(40_000, record.get(JAVA_LONG, 232));
                    samples.incrementAndGet();
                });
                assertEquals(3, samples.get());
                assertTrue(renderer.waitPacing(state, 100_000_000));
                renderer.markLatency(NativeRenderer.LatencyMarker.SIMULATION_END);
                assertEquals(1, probe.count(14));
                int polls = probe.count(10);
                assertTrue(renderer.waitPacing(state, 100_000_000));
                probe.inject(5, 2); // VK_TIMEOUT on acquire.
                assertTrue(renderer.submitFrame(blit, empty, empty, state, empty, false, false).success());
                renderer.flush();
                assertEquals(2, probe.count(14));
                assertEquals(polls, probe.count(10));
            } finally {
                probe.inject(0, 0);
                probe.inject(12, 0);
            }
        }
    }

    @Test
    void windowOutputBatchesBindingsAndSignalsOneCompletionFence() throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofConfined();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var window = new NativeWindowSurfaceTest.Window(); var output = window.attach(renderer, PresentMode.IMMEDIATE)) {
            var probe = Probe.load(arena);
            assertTrue(NativeTestSupport.blit(renderer, output));
            try {
                probe.inject(10, 0);
                assertTrue(NativeTestSupport.blit(renderer, output));
                assertEquals(1, probe.count(0), "SceneColor and OutputParameters must share one descriptor update");
                probe.inject(11, 0);
                assertTrue(NativeTestSupport.blit(renderer, output));
                assertEquals(1, probe.count(6), "Single queue submission");
                assertEquals(1, probe.count(0), "One nonzero timeline signal");
            } finally {
                probe.inject(0, 0);
            }
        }
    }

    @Test
    void thirdVisibleFrameRebuildsAfterResizeWithInterleavedOffscreenWork() throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofConfined();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var window = new NativeWindowSurfaceTest.Window(); var output = window.attach(renderer, PresentMode.IMMEDIATE);
             var image = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK)) {
            assertTrue(NativeTestSupport.blit(renderer, output));
            var probe = Probe.load(arena);
            var state = output.state();
            long presented = renderer.flush().presented();
            for (int width : new int[] {state.width() + 80, state.width() - 80}) {
                probe.inject(0, 0);
                var resized = new NativeRenderer.SurfaceState(width, state.height() + 20, state.flags());
                for (int frame = 1; frame <= 4; frame++) {
                    // Fixed-extent WSI consults the actual client area at reconfiguration.
                    if (frame == 3) {
                        assertTrue(SDLVideo.SDL_SetWindowSize(window.handle, width, resized.height()));
                        assertTrue(window.probe.syncWindow());
                    }
                    try (var offscreen = new CommandTape(renderer); var visible = new CommandTape(renderer)) {
                        offscreen.clearColor(new CommandTape.Region(image, 0, 0, 0, 0, 8, 4), 0, 1, 0, 1);
                        offscreen.submit();
                        visible.blitToSurface(image, 0, resized);
                        visible.submit();
                    }
                    assertEquals(++presented, renderer.flush().presented());
                    assertEquals(frame < 3 ? 0 : 1, probe.count(7));
                }
            }
        }
    }

    @Test
    void repeatedAcquireTimeoutsSkipPureBlitsWithoutSubmittingOrGrowingTheBegunSlot() throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofConfined();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var window = new NativeWindowSurfaceTest.Window(); var output = window.attach(renderer, PresentMode.IMMEDIATE);
             var image = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK)) {
            var state = output.state();
            try (var warm = new CommandTape(renderer)) {
                warm.clearColor(new CommandTape.Region(image, 0, 0, 0, 0, 8, 4), 0, 1, 0, 1);
                warm.blitToSurface(image, 0, state);
                warm.submit();
            }
            assertEquals(1, renderer.flush().presented());
            var probe = Probe.load(arena);
            var blit = arena.allocate(24, 8);
            blit.set(JAVA_INT, 0, 6);
            blit.set(JAVA_INT, 4, 24);
            blit.set(JAVA_LONG, 8, image.handle());
            for (int frame = 0; frame < 512; frame++) {
                probe.inject(5, 2); // VK_TIMEOUT before acquiring an image.
                long seq = renderer.submitFrame(blit, MemorySegment.NULL, MemorySegment.NULL, state, MemorySegment.NULL, false).sequence();
                assertTrue(renderer.awaitSubmission(seq, 5_000_000_000L));
                assertEquals(1, probe.count(0));
                assertEquals(0, probe.count(6));
            }
            long finalSeq = renderer.submitFrame(blit, MemorySegment.NULL, MemorySegment.NULL, state, MemorySegment.NULL, true).sequence();
            assertEquals(2, renderer.flush().presented());
            var measured = new AtomicInteger();
            renderer.drainTelemetry(record -> {
                assertEquals(finalSeq, record.get(JAVA_LONG, 0));
                assertTrue(record.get(JAVA_LONG, 56 + 104) < 128 * 1024L, "Frame-slot linear overflow after repeated skips");
                measured.incrementAndGet();
            });
            assertEquals(1, measured.get());
        }
    }

    @Test
    void closingRendererPublishesCompletedReadbackAfterInputWasConsumed() throws Throwable {
        try (var arena = Arena.ofConfined();
             var env = new NativeEnvironment(NativeTestSupport.locate(directory), NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(),
                                             NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var host = renderer.createBuffer(GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 4, null, null);
             var tape = new CommandTape(renderer)) {
            var library = SymbolLookup.libraryLookup(Path.of(System.getProperty("luciora.test.surface-layer")), arena);
            var gate = NativeShaderResourcesTest.queueGate(arena);
            var submitted = new AtomicInteger();
            var completed = new AtomicInteger();
            var bytes = arena.allocate(JAVA_INT);
            bytes.set(JAVA_INT, 0, 0x12345678);
            tape.writeBuffer(host, 0, bytes);
            tape.onSubmitted(submitted::incrementAndGet);
            tape.onCompleted(() -> {
                try (var mapping = host.map(true, false)) {
                    assertEquals(0x12345678, mapping.data().getInt(0));
                }
                completed.incrementAndGet();
            });
            gate.set(runtime, true);
            try {
                tape.submit();
                long deadline = System.nanoTime() + 5_000_000_000L;
                while (submitted.get() == 0 && System.nanoTime() < deadline) {
                    renderer.pollCompleted();
                    Thread.onSpinWait();
                }
                assertEquals(1, submitted.get());
                assertEquals(0, completed.get());
            } finally {
                gate.set(runtime, false);
            }
            // No intervening frontend poll. Closing must observe the final GPU completion itself.
            renderer.close();
            assertEquals(1, completed.get());
        }
    }

    @Test
    void missingTimingInFirstRetiredSlotPreservesSubmissionOrder() throws Throwable {
        try (var arena = Arena.ofConfined();
             var env = new NativeEnvironment(NativeTestSupport.locate(directory), NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode())) {
            var probe = Probe.load(arena);
            try (var texture = renderer.createTexture(4, 2, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT)) {
                probe.inject(9, 1);
                var clear = arena.allocate(56, 8);
                clear.set(JAVA_INT, 0, 1);
                clear.set(JAVA_INT, 4, 56);
                clear.set(ValueLayout.JAVA_LONG, 8, texture.handle());
                clear.set(JAVA_INT, 32, 4);
                clear.set(JAVA_INT, 36, 2);
                var empty = MemorySegment.NULL;
                renderer.submitFrame(empty, empty, null);
                long first = renderer.submitFrame(clear, empty, empty, null, MemorySegment.NULL, true).sequence();
                assertTrue(renderer.awaitSubmission(first, -1));
                probe.inject(8, -5);
                long second = renderer.submitFrame(clear, empty, empty, null, MemorySegment.NULL, true).sequence();
                assertTrue(renderer.awaitSubmission(second, -1));
                // WaitIdle visits slot zero (the newer batch) before slot one.
                renderer.flush();
                var records = arena.allocate(2L * NativeBindings.TELEMETRY_BYTES, 8);
                var count = arena.allocate(JAVA_INT);
                var handle = NativeTestSupport.handle(renderer);
                assertEquals(0, (int)renderer.bindings.drainTelemetry.invokeExact(handle, records, 2, count));
                assertEquals(2, count.get(JAVA_INT, 0));
                assertTrue(probe.count(0) > 0);
                assertEquals(first, records.get(ValueLayout.JAVA_LONG, 0));
                assertEquals(1, records.get(JAVA_INT, 8));
                assertEquals(second, records.get(ValueLayout.JAVA_LONG, NativeBindings.TELEMETRY_BYTES));
                assertEquals(0, records.get(JAVA_INT, NativeBindings.TELEMETRY_BYTES + 8));
                assertEquals(0, records.get(ValueLayout.JAVA_LONG, NativeBindings.TELEMETRY_BYTES + 16));
            } finally {
                probe.inject(9, 0);
                probe.inject(0, 0);
            }
        }
    }

    enum TailFault { READBACK_MAP,
                     DEVICE_LOST_COUNTER,
                     DEVICE_LOST_DURING_FLUSH }

    @ParameterizedTest
    @EnumSource
    void tailReadbackFailureKeepsLastCompleteBatch(TailFault fault) throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofShared();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime()) {
            try (var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                 var window = new NativeWindowSurfaceTest.Window(); var chain = window.attach(renderer, 64, 32, PresentMode.IMMEDIATE);
                 var texture = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
                 var old = new CommandTape(renderer); var pending = new CommandTape(renderer)) {
                var probe = Probe.load(arena);
                var region = new CommandTape.Region(texture, 0, 0, 0, 0, 8, 4);
                probe.inject(9, 1);
                try {
                    old.clearColor(region, 1, 0, 0, 1);
                    readbacks.copy(renderer, old, region, 81);
                    long previous = TerrainTestPass.submitMeasured(old);
                    renderer.flush();
                    var callbacks = new AtomicInteger();
                    pending.clearColor(region, 0, 1, 0, 1);
                    readbacks.copy(renderer, pending, region, 82);
                    pending.onCompleted(callbacks::incrementAndGet);
                    long seq;
                    boolean flushing = fault == TailFault.DEVICE_LOST_DURING_FLUSH;
                    if (fault == TailFault.READBACK_MAP) {
                        // The first reservation reuses the previous batch's staging buffer. The second needs a new mapping.
                        readbacks.copy(renderer, pending, region, 83);
                        probe.inject(8, -5);
                        seq = TerrainTestPass.submitMeasured(pending);
                        assertThrows(IllegalStateException.class, () -> renderer.awaitSubmission(seq, -1));
                    } else {
                        pending.blitToSurface(texture, 0, chain.state());
                        try (var gate = new WorkerGate(arena, 4)) {
                            seq = pending.submit().sequence();
                            gate.await();
                            probe.inject(1, LOST);
                            var release = gate.releaseDuring(flushing ? "flush" : "waitSubmit");
                            if (flushing)
                                assertThrows(GpuDeviceLossException.class, renderer::flush);
                            else
                                assertThrows(GpuDeviceLossException.class, () -> renderer.awaitSubmission(seq, -1));
                            release.join();
                        }
                    }
                    if (fault == TailFault.READBACK_MAP)
                        assertTrue(probe.count(0) > 0);
                    else
                        assertEquals(1, probe.count(0));
                    var progress = arena.allocate(NativeBindings.WAIT_BYTES, 8);
                    var handle = NativeTestSupport.handle(renderer);
                    if (flushing)
                        assertEquals(1, (int)renderer.bindings.flushRenderer.invokeExact(handle, progress));
                    else
                        assertEquals(1, (int)renderer.bindings.waitSubmit.invokeExact(handle, 0L, 0L, progress));
                    var snapshot = NativeRenderer.Progress.read(progress, 0);
                    assertEquals(previous, snapshot.completed());
                    assertEquals(fault == TailFault.READBACK_MAP ? previous : seq, snapshot.submitted());
                    assertEquals(fault == TailFault.READBACK_MAP ? 2 : 3, snapshot.flags());
                    assertEquals(0, callbacks.get());
                    var measured = new ArrayList<Long>(1);
                    renderer.drainTelemetry(record -> measured.add(record.get(ValueLayout.JAVA_LONG, 0)));
                    assertEquals(List.of(previous), measured);
                    // The previous transfer published CPU bytes before the terminal failure.
                    assertEquals(255, Byte.toUnsignedInt(readbacks.take(renderer, 81).orElseThrow().rgba()[0]));
                    assertThrows(IllegalStateException.class, () -> readbacks.take(renderer, 82));
                } finally {
                    probe.inject(9, 0);
                    probe.inject(0, 0);
                }
            }
            if (fault == TailFault.READBACK_MAP) {
                try (var healthy = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                     var target = healthy.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
                     var retry = new CommandTape(healthy)) {
                    var region = new CommandTape.Region(target, 0, 0, 0, 0, 8, 4);
                    retry.clearColor(region, 0, 0, 1, 1);
                    readbacks.copy(healthy, retry, region, 82);
                    retry.submit();
                    healthy.flush();
                    assertEquals(255, Byte.toUnsignedInt(readbacks.take(healthy, 82).orElseThrow().rgba()[2]));
                }
            }
        }
    }

    @Test
    void deviceLossDuringFirstSwapchainCreationClosesFastPaths() throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofShared();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var window = new NativeWindowSurfaceTest.Window()) {
            var probe = Probe.load(arena);
            probe.inject(7, LOST);
            try (var output = window.attach(renderer, 64, 32, PresentMode.IMMEDIATE)) {
                assertThrows(GpuDeviceLossException.class, () -> NativeTestSupport.blit(renderer, output));
                assertTrue(probe.count(4) > 0);
                assertTrue(renderer.isPoisoned());
                assertThrows(IllegalStateException.class, () -> renderer.createQueryPool(1));
                assertThrows(IllegalStateException.class, renderer::pollCompleted);
            } finally {
                probe.inject(7, 0);
            }
        }
    }

    @Test
    void deviceLossDuringReplacementSwapchainCreationPoisonsRenderer() throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofShared();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var window = new NativeWindowSurfaceTest.Window(); var chain = window.attach(renderer, 64, 32, PresentMode.IMMEDIATE);
             var texture = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var tape = new CommandTape(renderer)) {
            var probe = Probe.load(arena);
            tape.clearColor(new CommandTape.Region(texture, 0, 0, 0, 0, 8, 4), 1, 0, 0, 1);
            tape.blitToSurface(texture, 0, chain.state());
            probe.inject(4, SURFACE_LOST);
            tape.submit();
            assertEquals(0, renderer.flush().presented());
            probe.inject(7, LOST);
            try {
                chain.resize(96, 48, PresentMode.IMMEDIATE);
                assertThrows(GpuDeviceLossException.class, () -> NativeTestSupport.blit(renderer, chain));
                assertTrue(probe.count(4) > 0);
                assertTrue(renderer.isPoisoned());
                assertThrows(IllegalStateException.class, renderer::pollCompleted);
            } finally {
                probe.inject(7, 0);
            }
        }
    }

    enum ResizeFailure { RECREATE_RETRY,
                         RECREATE_CLOSE,
                         LOST_RETRY,
                         LOST_CLOSE }

    @ParameterizedTest
    @EnumSource
    void resizeFailureKeepsOuterHandleAndOffscreenWork(ResizeFailure scenario) throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofShared();
             var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var window = new NativeWindowSurfaceTest.Window(); var chain = window.attach(renderer, 64, 32, PresentMode.IMMEDIATE);
             var image = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK)) {
            var probe = Probe.load(arena);
            var region = new CommandTape.Region(image, 0, 0, 0, 0, 8, 4);
            boolean surfaceLost = scenario == ResizeFailure.LOST_RETRY || scenario == ResizeFailure.LOST_CLOSE;
            assertTrue(NativeTestSupport.blit(renderer, chain));
            probe.inject(4, surfaceLost ? SURFACE_LOST : OUT_OF_DATE);
            assertFalse(NativeTestSupport.blit(renderer, chain));
            probe.inject(7, OUT_OF_DATE);
            try (var tape = new CommandTape(renderer)) {
                chain.resize(96, 48, PresentMode.IMMEDIATE);
                tape.clearColor(region, 0, 1, 0, 1);
                readbacks.copy(renderer, tape, region, 53);
                tape.blitToSurface(image, 0, chain.state());
                tape.submit();
                assertEquals(1, renderer.flush().presented());
                assertTrue(probe.count(4) > 0);
                assertEquals(255, Byte.toUnsignedInt(readbacks.take(renderer, 53).orElseThrow().rgba()[1]));
            } finally {
                probe.inject(7, 0);
            }
            if (scenario == ResizeFailure.LOST_RETRY || scenario == ResizeFailure.RECREATE_RETRY) {
                chain.resize(96, 48, PresentMode.IMMEDIATE);
                assertTrue(NativeTestSupport.blit(renderer, chain));
            }
        }
    }

    @Test
    @EnabledOnOs(OS.WINDOWS)
    void hidingWin32WindowAfterSubmitPreservesPresentResult() throws Throwable {
        try (var arena = Arena.ofConfined();
             var env = new NativeEnvironment(NativeTestSupport.locate(directory), NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(),
                                             NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var window = new NativeWindowSurfaceTest.Window(); var chain = window.attach(renderer, PresentMode.IMMEDIATE);
             var color = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.READBACK | NativeTexture.ATTACHMENT);
             var tape = new CommandTape(renderer)) {
            assertEquals(NativeSurface.Type.WIN32, window.surface.type());
            assertTrue(NativeTestSupport.blit(renderer, chain));
            var handle = NativeTestSupport.handle(renderer);
            var result = arena.allocate(NativeBindings.WAIT_BYTES, 8);
            assertEquals(0, (int)renderer.bindings.waitSubmit.invokeExact(handle, 0L, 0L, result));
            long presented = NativeRenderer.Progress.read(result, 0).presented();

            var probe = Probe.load(arena);
            probe.inject(4, SUBOPTIMAL);
            var region = new CommandTape.Region(color, 0, 0, 0, 0, 8, 4);
            tape.clearColor(region, 0, 1, 0, 1);
            readbacks.copy(renderer, tape, region, 67);
            tape.blitToSurface(color, 0, chain.state());
            try (var gate = new WorkerGate(arena, 3)) {
                tape.submit();
                gate.await();
                assertEquals(1, probe.count(1));
                assertEquals(0, probe.count(2));
                assertTrue(SDLVideo.SDL_HideWindow(window.handle));
                window.pump();
                assertFalse(window.probe.isPresentable());
            }
            var afterHide = renderer.flush();
            assertEquals(1, probe.count(2));
            if (probe.count(0) == 1)
                assertEquals(presented + 1, afterHide.presented());
            else
                assertTrue(afterHide.presented() == presented || afterHide.presented() == presented + 1);
            assertEquals(255, Byte.toUnsignedInt(readbacks.take(renderer, 67).orElseThrow().rgba()[1]));

            probe.inject(0, 0);
            window.show();
            window.resize(chain, PresentMode.IMMEDIATE);
            assertTrue(NativeTestSupport.blit(renderer, chain));
            assertEquals(0, (int)renderer.bindings.waitSubmit.invokeExact(handle, 0L, 0L, result));
            var recovered = NativeRenderer.Progress.read(result, 0);
            assertEquals(0, recovered.flags());
            assertEquals(afterHide.presented() + 1, recovered.presented());
        }
    }

    @Test
    void skippedPresentPreservesAnUnobservedLossAndSuccessfulPresentsAccumulate() throws Throwable {
        try (var arena = Arena.ofConfined();
             var env = new NativeEnvironment(NativeTestSupport.locate(directory), NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(),
                                             NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var window = new NativeWindowSurfaceTest.Window(); var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var surface = device.createSurface(window.handle, () -> false, device.getDeviceInfo().features().dxgiSurface());
             var color = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.READBACK | NativeTexture.ATTACHMENT);
             var tape = new CommandTape(renderer)) {
            surface.configure(CONFIG);
            tape.clearColor(new CommandTape.Region(color, 0, 0, 0, 0, 8, 4), 1, 0, 0, 1);
            tape.submit();
            renderer.flush();
            var probe = Probe.load(arena);
            var handle = NativeTestSupport.handle(renderer);
            var result = arena.allocate(NativeBindings.WAIT_BYTES, 8);
            var blit = arena.allocateFrom(ValueLayout.JAVA_LONG, (24L << 32) | 6, color.handle(), 0);
            var empty = MemorySegment.NULL;
            var visible = new NativeRenderer.SurfaceState(640, 360, NativeRenderer.SurfaceState.VISIBLE);
            var hidden = new NativeRenderer.SurfaceState(640, 360, NativeRenderer.SurfaceState.HIDDEN);
            probe.inject(4, SURFACE_LOST);
            assertTrue(renderer.submitFrame(blit, empty, empty, visible, MemorySegment.NULL, false, false).success());
            assertEquals(0, (int)renderer.bindings.flushRenderer.invokeExact(handle, result));
            assertEquals(0, NativeRenderer.Progress.read(result, 0).presented());
            window.hide();
            assertTrue(renderer.submitFrame(blit, empty, empty, hidden, MemorySegment.NULL, false, false).success());
            assertEquals(0, (int)renderer.bindings.flushRenderer.invokeExact(handle, result));
            var skipped = NativeRenderer.Progress.read(result, 0);
            assertEquals(0, skipped.flags());
            assertEquals(0, skipped.presented());
            assertEquals(skipped.submitted(), skipped.completed());
            surface.acquireNextTexture();
            assertFalse(surface.isAcquired());
            window.show();
            assertFalse(surface.isSuboptimal());
            surface.configure(CONFIG);
            for (int i = 0; i < 2; ++i)
                assertTrue(renderer.submitFrame(blit, empty, empty, visible, MemorySegment.NULL, false, false).success());
            assertEquals(0, (int)renderer.bindings.flushRenderer.invokeExact(handle, result));
            var presented = NativeRenderer.Progress.read(result, 0);
            assertEquals(skipped.presented() + 2, presented.presented());
            renderer.syncWorkerState(presented);
            for (int i = 0; i < 2; ++i) {
                assertEquals(0, (int)renderer.bindings.waitSubmit.invokeExact(handle, 0L, 0L, result));
                assertEquals(presented.presented(), NativeRenderer.Progress.read(result, 0).presented());
                renderer.pollCompleted();
            }
        }
    }

    enum Recovery {
        ACQUIRE_SUBOPTIMAL(5, SUBOPTIMAL),
        ACQUIRE_OUT_OF_DATE(5, OUT_OF_DATE),
        ACQUIRE_SURFACE_LOST(5, SURFACE_LOST),
        PRESENT_OUT_OF_HOST_MEMORY(4, -1),
        PRESENT_OUT_OF_DATE(4, OUT_OF_DATE),
        PRESENT_SURFACE_LOST(4, SURFACE_LOST);
        final int operation, status;
        Recovery(int operation, int status) {
            this.operation = operation;
            this.status = status;
        }
    }

    @ParameterizedTest
    @EnumSource
    void recoverableDriverResultPreservesFirstTerrainUploadAndReadbacks(Recovery fault) throws Throwable {
        var payload = NativeTestSupport.locate(directory);
        try (var arena = Arena.ofConfined()) {
            var probe = Probe.load(arena);
            try (var env = new NativeEnvironment(payload, NativeEnvironment.Backend.VULKAN, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
                 var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
                 var window = new NativeWindowSurfaceTest.Window(); var device = new LucioraGpuDevice(runtime, renderer, true, directory);
                 var surface = device.createSurface(window.handle, () -> false, device.getDeviceInfo().features().dxgiSurface());
                 var texture = device.createTexture("terrain", TEXTURE_USAGE, GpuFormat.RGBA8_UNORM, 8, 4, 1, 1);
                 var view = device.createTextureView(texture);
                 var depth = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.DEPTH32F, NativeTexture.ATTACHMENT);
                 var atlas = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8);
                 var light = renderer.createTexture(1, 1, 1, 1, NativeTexture.Format.RGBA8);
                 var queries = device.createTimestampQueryPool(1);
                 var read = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 8 * 4 * 4)) {
                surface.configure(CONFIG);
                byte[] white = {-1, -1, -1, -1};
                atlas.upload(0, 0, 0, 1, 1, white);
                light.upload(0, 0, 0, 1, 1, white);
                var encoder = device.createCommandEncoder();
                for (int pass = 0; pass < 2; ++pass) {
                    surface.acquireNextTexture();
                    assertTrue(surface.isAcquired());
                    var batch = TerrainTestPass.batch(device);
                    var image = (NativeTexture)texture;
                    batch.clearColor(new CommandTape.Region(image, 0, 0, 0, 0, 8, 4), 1, 0, 0, 1);
                    var frame = NativeTestSupport.solidFrame(pass + 1);
                    frame.instances = List.of(new TerrainFixture.Instance(0, 0, 0, 0));
                    frame.visible = List.of(new TerrainFixture.Visible(9, -1, 0, 0, 1));
                    if (pass == 0)
                        frame.meshes = List.of(new TerrainFixture.Mesh(9, NativeRenderPearlTest.terrainQuad(128), 8, 0));
                    var storage = batch.acquireViewStorage();
                    var snapshot = batch.addView(storage, frame.marshal(storage));
                    TerrainTestPass.record(batch, snapshot, image, depth, atlas, light);
                    encoder.writeTimestamp(queries, 0);
                    encoder.copyTextureToBuffer(texture, read, 0, 0);
                    surface.blitFromTexture(encoder, view);
                    try (var fence = encoder.createFence()) {
                        probe.inject(pass == 0 ? fault.operation : 0, fault.status);
                        encoder.submit();
                        renderer.flush();
                        assertEquals(pass == 0 ? 1 : 0, probe.count(0));
                        boolean retry = pass == 0 && fault == Recovery.ACQUIRE_OUT_OF_DATE && window.surface.type() != NativeSurface.Type.WAYLAND;
                        assertEquals(retry ? 2 : 1, probe.count(1));
                        assertEquals(pass == 0 && fault.operation == 5 && fault.status < 0 && !retry ? 0 : 1, probe.count(2));
                        assertTrue(fence.awaitCompletion(-1));
                        assertTrue(queries.getValue(0).isPresent());
                        try (var mapped = read.slice().map(true, false)) {
                            for (int i = 0; i < 32; ++i)
                                assertEquals(0xff000080, mapped.data().getInt(4 * i));
                        }
                    }
                    surface.present();
                    assertFalse(surface.isAcquired());
                    assertFalse(surface.isSuboptimal());
                }
            }
        }
    }
}
