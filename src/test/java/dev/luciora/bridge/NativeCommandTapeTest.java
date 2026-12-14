package dev.luciora.bridge;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.junit.jupiter.api.Assertions.fail;

import com.mojang.blaze3d.buffers.Std140Builder;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.device.GpuSurface.PresentMode;
import dev.luciora.client.renderpearl.CommandTape;
import dev.luciora.client.renderpearl.CommandTape.Region;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.renderpearl.LucioraQueryPool;
import dev.luciora.client.renderpearl.TerrainTestPass;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.jupiter.api.Tag;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.MethodSource;
@Tag("native")
class NativeCommandTapeTest {
    private final TextureReadbacks readbacks = new TextureReadbacks();
    @TempDir
    Path directory;

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void consumedStorageCanRecordNewCallbacksWhilePriorSubmissionIsPending(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode())) {
            var empty = MemorySegment.NULL;
            try (var first = renderer.enqueueFrame(empty, empty, empty, null, MemorySegment.NULL, false, false, empty, empty);
                 var second = renderer.enqueueFrame(empty, empty, empty, null, MemorySegment.NULL, false, false, empty, empty)) {
                assertEquals(1, first.sequence());
                assertEquals(2, second.sequence());
                var before = first.snapshot();
                var events = new ArrayList<String>(6);
                var callbacks = new NativeRenderer.BatchCallbacks();
                callbacks.submitted.add(() -> events.add("first submitted"));
                callbacks.completed.add(() -> {
                    events.add("first completed");
                    try (var nested = new CommandTape(renderer)) {
                        assertEquals(3, nested.submit().sequence());
                    }
                });
                callbacks.recyclers.add(() -> events.add("first recycled"));
                var next = renderer.trackBatch(1, callbacks, () -> events.add("first consumed"), () -> fail("First batch failed"));
                renderer.syncWorkerState(new NativeRenderer.Progress(1, 0, 0, 0, 0));
                assertEquals(List.of("first consumed"), events);
                next.completed.add(() -> events.add("second completed"));
                renderer.trackBatch(2, next, () -> events.add("second consumed"), () -> fail("Second batch failed"));
                renderer.flush();
                assertEquals(List.of("first consumed", "first submitted", "first completed", "first recycled", "second consumed", "second completed"), events);
                assertEquals(before, first.snapshot());
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void measuresOffscreenSlotGrowthAndUploadPagesAcrossReuse(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeShaderPack.builtinSrp(), NativeTestSupport.submissionMode());
             var target = renderer.createTexture(4, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var arena = Arena.ofConfined()) {
            var upload = arena.allocate(56, 8);
            upload.set(ValueLayout.JAVA_INT, 0, 4);
            upload.set(ValueLayout.JAVA_INT, 4, 56);
            upload.set(ValueLayout.JAVA_LONG, 8, target.handle());
            upload.set(ValueLayout.JAVA_INT, 32, 4);
            upload.set(ValueLayout.JAVA_INT, 36, 4);
            upload.set(ValueLayout.JAVA_INT, 40, 16);
            var rgba = arena.allocate(64, 8);
            for (int i = 0; i < 4; ++i)
                assertTrue(renderer.submitFrame(upload, rgba, MemorySegment.NULL, null, MemorySegment.NULL, true).success());
            renderer.flush();
            var samples = new ArrayList<long[]>();
            renderer.drainTelemetry(record -> samples.add(record.asSlice(136, 80).toArray(ValueLayout.JAVA_LONG)));
            assertEquals(4, samples.size());
            for (int i = 0; i < samples.size(); ++i) {
                var sample = samples.get(i);
                assertEquals(i % 2, sample[0]);
                assertEquals(i < 2 ? 128 * 1024 : 0, sample[1]);
                assertEquals(0, sample[2]);
                assertEquals(0, sample[3]);
                assertTrue(sample[6] >= 64);
                assertTrue(sample[7] >= 8L * 1024 * 1024 && sample[7] >= sample[6]);
                assertTrue(sample[8] <= sample[9]);
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void offscreenAndPresentedBatchesRetireSeparatelyAtAbiStride(NativeEnvironment.Backend backend) throws Throwable {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode()); var arena = Arena.ofConfined();
             var window = new NativeWindowSurfaceTest.Window(); var chain = window.attach(renderer, 64, 32, PresentMode.IMMEDIATE);
             var color = renderer.createTexture(8, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.READBACK | NativeTexture.ATTACHMENT)) {
            var handle = NativeTestSupport.handle(renderer);
            var batch = arena.allocate(NativeBindings.BATCH_BYTES, 8);
            var result = arena.allocate(NativeBindings.SUBMIT_BYTES, 8);
            batch.set(ValueLayout.JAVA_INT, 0, NativeBindings.BATCH_BYTES);
            assertEquals(0, (int)renderer.bindings.submitFrame.invokeExact(handle, batch, result)); // Unmeasured warmup.
            var clear = arena.allocate(56, 8);
            clear.set(ValueLayout.JAVA_INT, 0, 1);
            clear.set(ValueLayout.JAVA_INT, 4, 56);
            clear.set(ValueLayout.JAVA_LONG, 8, color.handle());
            clear.set(ValueLayout.JAVA_INT, 32, 8);
            clear.set(ValueLayout.JAVA_INT, 36, 4);
            clear.set(ValueLayout.JAVA_FLOAT, 52, 1);
            var empty = MemorySegment.NULL;
            assertEquals(2, renderer.submitFrame(clear, empty, empty, null, MemorySegment.NULL, true).sequence());
            var blit = arena.allocateFrom(ValueLayout.JAVA_LONG, (24L << 32) | 6, color.handle(), 0);
            assertEquals(3, renderer.submitFrame(blit, empty, empty, chain.state(), MemorySegment.NULL, true).sequence());
            renderer.flush();
            var records = arena.allocate(2L * NativeBindings.TELEMETRY_BYTES, 8);
            var count = arena.allocate(ValueLayout.JAVA_INT);
            assertEquals(0, (int)renderer.bindings.drainTelemetry.invokeExact(handle, records, 2, count));
            assertEquals(2, count.get(ValueLayout.JAVA_INT, 0));
            for (int i = 0; i < 2; i++) {
                var record = records.asSlice((long)i * NativeBindings.TELEMETRY_BYTES, NativeBindings.TELEMETRY_BYTES);
                assertEquals(2 + i, record.get(ValueLayout.JAVA_LONG, 0));
                assertEquals(0, record.get(ValueLayout.JAVA_INT, 8) & ~1);
                int passes = record.get(ValueLayout.JAVA_INT, 12);
                assertTrue(passes >= 0 && passes <= NativeRenderer.GPU_PASS_CAPACITY);
                NativeRenderer.readGpuPasses(record, (name, nanos) -> {
                    assertFalse(name.isBlank());
                    assertTrue(nanos >= 0);
                });
                assertTrue(record.get(ValueLayout.JAVA_LONG, 40) > 0);
                if (runtime.deviceInfo().timestamps().validBits() > 0) {
                    assertEquals(1, record.get(ValueLayout.JAVA_INT, 8));
                    assertTrue(passes > 0);
                    // A valid GPU sample may span zero hardware ticks for a fast clear.
                    assertTrue(record.get(ValueLayout.JAVA_LONG, 16) >= 0);
                } else if (record.get(ValueLayout.JAVA_INT, 8) == 0)
                    assertEquals(0, record.get(ValueLayout.JAVA_LONG, 16));
            }
            assertEquals(0, (int)renderer.bindings.drainTelemetry.invokeExact(handle, records, 2, count));
            assertEquals(0, count.get(ValueLayout.JAVA_INT, 0));
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void rawEntryErrorsLeaveRendererOpenAndMalformedContentsSealIt(NativeEnvironment.Backend backend) throws Throwable {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode()); var arena = Arena.ofConfined()) {
            var raw = renderer.bindings.submitFrame;
            var handle = NativeTestSupport.handle(renderer);
            var batch = arena.allocate(NativeBindings.BATCH_BYTES, 8);
            var result = arena.allocate(NativeBindings.SUBMIT_BYTES, 8);
            assertEquals(1, (int)raw.invokeExact(handle, batch, result));
            batch.set(ValueLayout.JAVA_INT, 0, NativeBindings.BATCH_BYTES);
            assertEquals(1, (int)raw.invokeExact(handle, MemorySegment.NULL, result));
            assertEquals(0, (int)raw.invokeExact(handle, batch, result));
            assertEquals(1, result.get(ValueLayout.JAVA_LONG, 0));
            var bad = arena.allocate(8, 8);
            bad.set(ValueLayout.JAVA_INT, 0, -1);
            bad.set(ValueLayout.JAVA_INT, 4, 8);
            batch.set(ValueLayout.ADDRESS, 32, bad);
            batch.set(ValueLayout.JAVA_LONG, 40, 8);
            assertEquals(0, (int)raw.invokeExact(handle, batch, result));
            assertEquals(2, result.get(ValueLayout.JAVA_LONG, 0));
            var progress = arena.allocate(NativeBindings.WAIT_BYTES, 8);
            assertEquals(1, (int)renderer.bindings.flushRenderer.invokeExact(handle, progress));
            assertEquals(2, progress.get(ValueLayout.JAVA_INT, 32));
            batch.set(ValueLayout.ADDRESS, 32, MemorySegment.NULL);
            batch.set(ValueLayout.JAVA_LONG, 40, 0);
            assertEquals(1, (int)raw.invokeExact(handle, batch, result));
            assertEquals(0, result.get(ValueLayout.JAVA_LONG, 0));
            assertEquals(2, result.get(ValueLayout.JAVA_INT, 40));
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void reusedAndColdBuffersPublishInitialDataBeforeAnyMap(NativeEnvironment.Backend backend) throws Throwable {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var read = renderer.createBuffer(GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 4, null, null)) {
            var handle = NativeTestSupport.handle(renderer);
            int write = GpuBuffer.USAGE_MAP_WRITE, src = GpuBuffer.USAGE_COPY_SRC, dst = GpuBuffer.USAGE_COPY_DST;
            for (int usage : new int[] {src | write | 1024, src | write, src, src | dst | write}) {
                for (int attempt = 0; attempt < 2; ++attempt) {
                    int expected = 0x10203000 + usage + attempt;
                    var bytes = ByteBuffer.allocate(4).order(ByteOrder.nativeOrder()).putInt(0, expected);
                    try (var buffer = NativeBuffer.create(renderer, handle, usage, 4, bytes, null, NativeBuffer.WriteSource.HOST_SHADOW);
                         var tape = new CommandTape(renderer)) {
                        boolean mapped = (usage & write) != 0 && (usage & dst) == 0;
                        assertEquals(mapped, renderer.bufferResult.get(ValueLayout.ADDRESS, 8).address() != 0);
                        tape.copyBuffer(buffer, 0, read, 0, 4);
                        tape.submit();
                        renderer.flush();
                        try (var view = read.slice().map(true, false)) {
                            assertEquals(expected, view.data().getInt(0));
                        }
                    }
                    for (int i = 0; i < 2; i++)
                        try (var recycle = new CommandTape(renderer)) {
                            recycle.submit();
                        }
                    renderer.flush();
                }
            }
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void repeatedCallbacksSurviveExceptionsAndNestedPolling(NativeEnvironment.Backend backend) throws Throwable {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var tape = new CommandTape(renderer)) {
            var calls = new ArrayList<Integer>(2);
            var error = new AssertionError("completion");
            tape.onCompleted(() -> {calls.add(1); renderer.pollCompleted(); throw error; });
            tape.onCompleted(() -> calls.add(2));
            tape.submit();
            assertSame(error, assertThrows(AssertionError.class, renderer::flush));
            renderer.pollCompleted();
            assertEquals(List.of(1, 2), calls);
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void fullClearsAcrossBufferTransfersPreserveReadbacksAndOtherMips(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var color = renderer.createTexture(4, 4, 2, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var depth = renderer.createTexture(4, 4, 1, 1, NativeTexture.Format.DEPTH32F, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var tape = new CommandTape(renderer)) {
            var base = new Region(color, 0, 0, 0, 0, 4, 4);
            var mip = new Region(color, 1, 0, 0, 0, 2, 2);
            var z = new Region(depth, 0, 0, 0, 0, 4, 4);
            try (var pixels = renderer.createBuffer(GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 132, null, tape::writeBuffer);
                 var scratch = renderer.createBuffer(GpuBuffer.USAGE_COPY_SRC | GpuBuffer.USAGE_COPY_DST, 4, null, null);
                 var mapped = pixels.map(true, false); var fence = tape.createFence()) {
                tape.clearDepth(z, 0.75f);
                tape.textureToBuffer(z, pixels, 64, null);
                tape.clearColor(base, 1, 0, 0, 1);
                tape.clearColor(mip, 0, 0, 1, 1);
                tape.clearDepth(z, 0.25f);
                tape.clearColor(base, 0, 1, 0, 1);
                tape.writeBuffer(scratch, 0, MemorySegment.ofArray(new int[] {0x12345678}));
                tape.copyBuffer(scratch, 0, pixels, 128, 4);
                TerrainTestPass.loadAttachments(tape, color, depth);
                tape.textureToBuffer(z, pixels, 0, null);
                readbacks.copy(renderer, tape, base, 1);
                readbacks.copy(renderer, tape, mip, 2);
                tape.submit();
                assertTrue(fence.awaitCompletion(-1));
                for (int i = 0; i < 16; i++) {
                    assertEquals(0.25f, mapped.data().getFloat(4 * i));
                    assertEquals(0.75f, mapped.data().getFloat(64 + 4 * i));
                }
                assertEquals(0x12345678, mapped.data().getInt(128));
                byte[] basePixels = readbacks.take(renderer, 1).orElseThrow().rgba();
                assertEquals(64, basePixels.length);
                for (int pixel : MemorySegment.ofArray(basePixels).toArray(ValueLayout.JAVA_INT_UNALIGNED))
                    assertEquals(0xff00ff00, pixel);
                checkPixels(readbacks.take(renderer, 2).orElseThrow().rgba(), 0xffff0000, 0xffff0000);
            }
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void headlessReplayPreservesSubresourceOrderAndRecordingLifetimes(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var texture = renderer.createTexture(8, 4, 2, 2, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var tape = new CommandTape(renderer); var fence = tape.createFence()) {
            var whole = new Region(texture, 1, 1, 0, 0, 4, 2);
            var left = new Region(texture, 1, 1, 0, 0, 2, 2);
            var right = new Region(texture, 1, 1, 2, 0, 2, 2);
            tape.clearColor(whole, 1, 0, 0, 1);
            readbacks.copy(renderer, tape, right, 101);
            assertThrows(IllegalArgumentException.class, () -> tape.copyTexture(left, left));
            tape.clearColor(left, 0, 1, 0, 1);
            tape.copyTexture(left, right);
            byte[] blue = {0, 0, -1, -1, 99, 99, 99, 99, 0, 0, -1, -1};
            tape.uploadTexture(new Region(texture, 1, 1, 3, 0, 1, 2), 8, MemorySegment.ofArray(blue));
            Arrays.fill(blue, (byte)0);
            readbacks.copy(renderer, tape, whole, 102);
            texture.close();
            assertFalse(fence.awaitCompletion(0));
            assertThrows(IllegalStateException.class, () -> fence.awaitCompletion(-1));
            var result = tape.submit();
            assertTrue(result.success());
            assertEquals(1, result.sequence());
            assertEquals(0, result.progress().presented());
            assertTrue(fence.awaitCompletion(-1));
            assertTrue(fence.awaitCompletion(0));
            var before = readbacks.take(renderer, 101).orElseThrow();
            assertEquals(2, before.width());
            assertEquals(2, before.height());
            checkPixels(before.rgba(), 0xff0000ff, 0xff0000ff);
            var after = readbacks.take(renderer, 102).orElseThrow();
            assertEquals(4, after.width());
            assertEquals(2, after.height());
            checkPixels(after.rgba(), 0xff00ff00, 0xff00ff00, 0xff00ff00, 0xffff0000);
            try (var next = new CommandTape(renderer); var other = next.createFence()) {
                assertEquals(2, next.submit().sequence());
                assertTrue(other.awaitCompletion(Long.MAX_VALUE));
            }
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void missingColorAttachmentInBalancedPassSealsRendererOnWorker(NativeEnvironment.Backend backend) throws Throwable {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode()); var arena = Arena.ofConfined()) {
            var commands = arena.allocate(40, 8);
            commands.set(ValueLayout.JAVA_INT, 0, 12);
            commands.set(ValueLayout.JAVA_INT, 4, 32);
            commands.set(ValueLayout.JAVA_INT, 8, 1);
            commands.set(ValueLayout.JAVA_INT, 24, 8);
            commands.set(ValueLayout.JAVA_INT, 28, 8);
            commands.set(ValueLayout.JAVA_INT, 32, 13);
            commands.set(ValueLayout.JAVA_INT, 36, 8);
            var desc = arena.allocate(NativeBindings.BATCH_BYTES, 8);
            desc.set(ValueLayout.JAVA_INT, 0, NativeBindings.BATCH_BYTES);
            desc.set(ValueLayout.ADDRESS, 32, commands);
            desc.set(ValueLayout.JAVA_LONG, 40, commands.byteSize());
            var result = arena.allocate(NativeBindings.SUBMIT_BYTES, 8);
            var progress = arena.allocate(NativeBindings.WAIT_BYTES, 8);
            var handle = NativeTestSupport.handle(renderer);
            assertEquals(0, (int)renderer.bindings.submitFrame.invokeExact(handle, desc, result));
            assertEquals(1, result.get(ValueLayout.JAVA_LONG, 0));
            assertEquals(1, (int)renderer.bindings.flushRenderer.invokeExact(handle, progress));
            assertEquals(2, progress.get(ValueLayout.JAVA_INT, 32));
            assertThrows(IllegalStateException.class, () -> renderer.submitFrame(MemorySegment.NULL, MemorySegment.NULL, null));
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void consecutiveSurfaceBlitsRetireAcrossFrameSlots(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var window = new NativeWindowSurfaceTest.Window(); var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var surface = window.attach(renderer, 64, 32, PresentMode.IMMEDIATE);
             var texture = renderer.createTexture(64, 32, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK)) {
            long lastSequence = 0;
            for (int i = 0; i < 8; i++) {
                try (var tape = new CommandTape(renderer)) {
                    tape.clearColor(new Region(texture, 0, 0, 0, 0, 64, 32), i / 7.0f, 0, 0, 1);
                    tape.blitToSurface(texture, 0, surface.state());
                    var batch = tape.submit();
                    assertTrue(batch.success());
                    assertEquals(++lastSequence, batch.sequence());
                }
            }
            long presented = renderer.flush().presented();
            assertTrue(presented > 0);
            assertTrue(renderer.awaitSubmission(lastSequence, -1));
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void surfaceBlitUsesOnlyItsOwningBatch(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var window = new NativeWindowSurfaceTest.Window(); var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var surface = window.attach(renderer, 64, 32, PresentMode.IMMEDIATE);
             var texture = renderer.createTexture(32, 16, 2, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var pre = new CommandTape(renderer); var display = new CommandTape(renderer); var post = new CommandTape(renderer)) {
            pre.clearColor(new Region(texture, 1, 0, 0, 0, 16, 8), 1, 0, 0, 1);
            assertEquals(0, pre.submit().progress().presented());
            display.blitToSurface(texture, 1, surface.state());
            var shown = display.submit();
            assertTrue(shown.success());
            assertEquals(2, shown.sequence());
            long presented = renderer.flush().presented();
            assertTrue(presented > 0);
            readbacks.copy(renderer, post, new Region(texture, 1, 0, 0, 0, 1, 1), 103);
            var after = post.submit();
            assertEquals(3, after.sequence());
            assertEquals(presented, renderer.flush().presented());
            assertTrue(renderer.awaitSubmission(after.sequence(), -1));
            assertArrayEquals(new byte[] {-1, 0, 0, -1}, readbacks.take(renderer, 103).orElseThrow().rgba());
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void publishesOnlyLatestLogicalTimestampAcrossSlotReuse(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var pool = new LucioraQueryPool(renderer, 3);
             var texture = renderer.createTexture(8, 8, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT)) {
            assertTrue(pool.getValue(0).isEmpty());
            for (int batch = 0; batch < 4; batch++) {
                try (var tape = new CommandTape(renderer); var fence = tape.createFence()) {
                    assertThrows(IllegalStateException.class, () -> tape.writeTimestamp(pool, 3));
                    tape.writeTimestamp(pool, 0);
                    tape.clearColor(new Region(texture, 0, 0, 0, 0, 8, 8), 1, 1, 1, 1);
                    tape.writeTimestamp(pool, 1);
                    tape.writeTimestamp(pool, 0);
                    assertTrue(pool.getValue(0).isEmpty());
                    assertEquals(batch + 1, tape.submit().sequence());
                    if (batch % 2 == 1) {
                        assertTrue(fence.awaitCompletion(-1));
                        var results = pool.getValues(0, 3);
                        assertTrue(results[0].orElseThrow() >= results[1].orElseThrow());
                        assertTrue(results[1].getAsLong() > 0);
                        assertTrue(results[2].isEmpty());
                    }
                }
            }
            try (var cancelled = new CommandTape(renderer)) {
                cancelled.writeTimestamp(pool, 1);
            }
            assertTrue(pool.getValue(1).isEmpty());
            assertTrue(pool.getValue(0).isPresent());
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void publishesHostWritesInTapeOrderAndFlushesOpenUploadViews(NativeEnvironment.Backend backend) throws Exception {
        var current = new AtomicReference<CommandTape>();
        NativeBuffer.StagingWriter writer = (target, offset, source) -> current.get().writeBuffer(target, offset, source);
        var initial = ByteBuffer.allocate(20).order(ByteOrder.nativeOrder());
        initial.asIntBuffer().put(new int[] {-1, 10, 20, 30, 40});
        initial.position(4);
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var device = renderer.createBuffer(2 | 8 | 16, 16, initial, writer);
             var upload = renderer.createBuffer(2 | 16, 8, null, writer);
             var host = renderer.createBuffer(1 | 8, 16, null, writer);
             var open = upload.map(false, true); var visible = host.map(true, false);
             var pre = new CommandTape(renderer); var next = new CommandTape(renderer); var done = next.createFence()) {
            assertThrows(UnsupportedOperationException.class, () -> renderer.createBuffer(1 | 2, 4, null, writer));
            initial.putInt(4, -2);
            assertTrue(visible.data().isReadOnly());
            assertEquals(ByteOrder.nativeOrder(), visible.data().order());
            assertEquals(0, visible.data().getInt(0));
            var old = upload.map(4, 4, false, true);
            old.close();
            try (var replacement = upload.map(4, 4, false, true)) {
                old.close();
                replacement.data().putInt(0, 42);
            }
            open.data().putInt(0, 77);
            open.data().putInt(4, 88);
            current.set(pre);
            var crossing = device.map(4, 4, false, true);
            crossing.data().putInt(0, 99);
            pre.copyBuffer(device, 0, host, 0, 16);
            pre.copyBuffer(upload, 0, device, 8, 8);
            var callbacks = new ArrayList<Integer>(2);
            pre.onCompleted(() -> {
                callbacks.add(1);
                renderer.pollCompleted();
            });
            pre.submit();
            current.set(next);
            crossing.close();
            assertThrows(IllegalArgumentException.class, () -> next.copyBuffer(device, 0, device, 2, 8));
            next.copyBuffer(device, 0, device, 12, 4);
            next.writeBuffer(host, 0, MemorySegment.ofArray(new int[] {123, 124}));
            next.copyBuffer(device, 0, host, 0, 16);
            next.writeBuffer(host, 12, MemorySegment.ofArray(new int[] {55}));
            next.onCompleted(() -> callbacks.add(2));
            next.submit();
            assertTrue(done.awaitCompletion(-1));
            assertEquals(List.of(1, 2), callbacks);
            var data = visible.data().asIntBuffer();
            assertEquals(10, data.get(0));
            assertEquals(99, data.get(1));
            assertEquals(77, data.get(2));
            assertEquals(55, data.get(3));
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void writableSliceSurvivesTwoEncoderSubmissionsAndTransientReuse(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var device = new LucioraGpuDevice(runtime, renderer, true, directory);
             var gpu = (NativeBuffer)device.createBuffer(null, GpuBuffer.USAGE_MAP_WRITE | GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_COPY_SRC, 8);
             var host = (NativeBuffer)device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 16);
             var mapped = host.map(true, false)) {
            var encoder = device.createCommandEncoder();
            try (var slice = gpu.map(0, 4, false, true)) {
                slice.data().putInt(0, 33);
                var first = TerrainTestPass.batch(device);
                first.writeBuffer(gpu, 0, MemorySegment.ofArray(new int[] {11, 22}));
                for (int index = 0; index < 2; ++index) {
                    var temporary = encoder.transientMemory().allocateCpu(32, 4, 32, 1);
                    temporary.putInt(0, index);
                    encoder.transientMemory().allocateStaging(5, 1, 0, 5, 1).close();
                    try (var staging = encoder.transientMemory().allocateStaging(4, 3, 0, 4, 4)) {
                        assertEquals(0, staging.slice().offset() % 3);
                        assertEquals(0, staging.slice().offset() % runtime.deviceInfo().transfer().hostCoherentAtomSize());
                        staging.data().putInt(0, 0x12340000 + index);
                        var range = staging.slice();
                        device.currentBatch().copyBuffer((NativeBuffer)range.buffer(), range.offset(), host, 8L + 4L * index, 4);
                    }
                    encoder.submit();
                }
                assertEquals(33, slice.data().getInt(0));
            }
            var last = TerrainTestPass.batch(device);
            last.copyBuffer(gpu, 0, host, 0, 8);
            try (var fence = encoder.createFence()) {
                encoder.submit();
                assertTrue(fence.awaitCompletion(-1));
            }
            assertEquals(33, mapped.data().getInt(0));
            assertEquals(22, mapped.data().getInt(4));
            assertEquals(0x12340000, mapped.data().getInt(8));
            assertEquals(0x12340001, mapped.data().getInt(12));
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void repacksOddDepthRowsAndUnalignedColorTransfers(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var tape = new CommandTape(renderer); var done = tape.createFence();
             var depth = renderer.createTexture(3, 2, 1, 1, NativeTexture.Format.D16_UNORM, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var clone = renderer.createTexture(3, 2, 1, 1, NativeTexture.Format.D16_UNORM, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var color = renderer.createTexture(63, 2, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.READBACK);
             var host = renderer.createBuffer(1 | 8, 1024, null, tape::writeBuffer); var open = host.map(true, false);
             var tightDepth = renderer.createBuffer(8 | 16, 12, null, tape::writeBuffer);
             var gpu = renderer.createBuffer(8 | 16, 508, null, tape::writeBuffer);
             var pixels = renderer.createBuffer(2 | 16, 508, null, tape::writeBuffer); var mapped = pixels.map(false, true)) {
            for (int i = 0; i < 126; ++i)
                mapped.data().putInt(4 + 4 * i, 0xff000000 | i);
            var depthRegion = new Region(depth, 0, 0, 0, 0, 3, 2);
            var cloneRegion = new Region(clone, 0, 0, 0, 0, 3, 2);
            tape.clearDepth(depthRegion, 1);
            tape.clearDepth(new Region(depth, 0, 0, 0, 0, 3, 1), 0);
            tape.copyTexture(depthRegion, cloneRegion);
            assertThrows(UnsupportedOperationException.class, () -> tape.textureToBuffer(new Region(depth, 0, 0, 0, 0, 2, 2), host, 0, null));
            tape.textureToBuffer(cloneRegion, host, 0, null);
            tape.textureToBuffer(cloneRegion, tightDepth, 0, null);
            tape.copyBuffer(tightDepth, 0, host, 768, 12);
            var colorRegion = new Region(color, 0, 0, 0, 0, 63, 2);
            tape.bufferToTexture(pixels, 4, 252, colorRegion);
            tape.textureToBuffer(colorRegion, gpu, 4, null);
            tape.copyBuffer(gpu, 4, host, 24, 504);
            tape.writeBuffer(gpu, 4, MemorySegment.ofArray(new int[] {0x11223344}));
            tape.bufferToTexture(gpu, 4, 252, colorRegion);
            tape.textureToBuffer(colorRegion, host, 16, null);
            tape.submit();
            assertTrue(done.awaitCompletion(-1));
            for (int i = 0; i < 6; ++i) {
                short expected = (short)(i < 3 ? 0 : -1);
                assertEquals(expected, open.data().getShort(i * 2));
                assertEquals(expected, open.data().getShort(768 + i * 2));
            }
            assertEquals(0x11223344, open.data().getInt(16));
            for (int i = 1; i < 126; ++i)
                assertEquals(0xff000000 | i, open.data().getInt(16 + 4 * i));
            assertEquals(0xff000000 | 125, open.data().getInt(24 + 4 * 125));
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void firstPartialAccessInitializesAllMipsAndLayers(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var color = renderer.createTexture(4, 4, 2, 2, NativeTexture.Format.RGBA8, NativeTexture.READBACK);
             var depth = renderer.createTexture(3, 2, 1, 1, NativeTexture.Format.D16_UNORM, NativeTexture.READBACK);
             var tape = new CommandTape(renderer); var fence = tape.createFence();
             var target = renderer.createBuffer(8 | 1, 12, null, tape::writeBuffer); var mapped = target.map(true, false)) {
            tape.uploadTexture(new Region(color, 1, 1, 1, 1, 1, 1), 4, MemorySegment.ofArray(new int[] {0x12345678}));
            readbacks.copy(renderer, tape, new Region(color, 0, 0, 0, 0, 4, 4), 1);
            readbacks.copy(renderer, tape, new Region(color, 1, 1, 0, 0, 2, 2), 2);
            tape.textureToBuffer(new Region(depth, 0, 0, 0, 0, 3, 2), target, 0, null);
            tape.submit();
            assertTrue(fence.awaitCompletion(-1));
            assertArrayEquals(new byte[64], readbacks.take(renderer, 1).orElseThrow().rgba());
            var expected = new int[] {0, 0, 0, 0x12345678};
            var actual = readbacks.take(renderer, 2).orElseThrow().rgba();
            assertArrayEquals(expected, MemorySegment.ofArray(actual).toArray(ValueLayout.JAVA_INT_UNALIGNED));
            for (int i = 0; i < 12; ++i)
                assertEquals(0, mapped.data().get(i));
        }
    }
    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void publishesStd140FloatsAndPartiallyInitializedGlyphTextures(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var tape = new CommandTape(renderer); var done = tape.createFence();
             var upload = renderer.createBuffer(GpuBuffer.USAGE_MAP_WRITE | GpuBuffer.USAGE_COPY_SRC, 8, null, tape::writeBuffer);
             var device = renderer.createBuffer(GpuBuffer.USAGE_MAP_WRITE | GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_COPY_SRC, 16, null, tape::writeBuffer);
             var target = renderer.createBuffer(GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 12, null, tape::writeBuffer);
             var open = upload.map(false, true); var cpu = target.map(true, false);
             var glyph = renderer.createTexture("glyph", 7, GpuFormat.R8_UNORM, 256, 256, 1, 1);
             var pixels = renderer.createBuffer(GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 256 * 256, null, tape::writeBuffer);
             var mapped = pixels.map(true, false)) {
            Std140Builder.intoBuffer(open.data()).putFloat(1f);
            try (var local = device.map(4, 4, false, true)) {
                Std140Builder.intoBuffer(local.data()).putFloat(1f);
            }
            tape.copyBuffer(upload, 0, target, 0, 4);
            tape.copyBuffer(device, 4, target, 4, 4);
            tape.writeBuffer(target, 8, MemorySegment.ofArray(new byte[] {0x11, 0x22, 0x33, 0x44}));
            tape.uploadTexture(new Region(glyph, 0, 0, 19, 21, 2, 2), 2, MemorySegment.ofArray(new byte[] {1, 2, 3, 4}));
            tape.textureToBuffer(new Region(glyph, 0, 0, 0, 0, 256, 256), pixels, 0, null);
            tape.submit();
            assertTrue(done.awaitCompletion(-1));
            var raw = new byte[8];
            cpu.data().get(0, raw);
            assertArrayEquals(new byte[] {0, 0, (byte)0x80, 0x3f, 0, 0, (byte)0x80, 0x3f}, raw);
            assertEquals(0x44332211, cpu.data().getInt(8));
            var expected = new byte[256 * 256];
            expected[21 * 256 + 19] = 1;
            expected[21 * 256 + 20] = 2;
            expected[22 * 256 + 19] = 3;
            expected[22 * 256 + 20] = 4;
            var actual = new byte[expected.length];
            mapped.data().get(0, actual);
            assertArrayEquals(expected, actual);
        }
    }

    @ParameterizedTest
    @MethodSource("dev.luciora.bridge.NativeTestSupport#supportedBackends")
    void nonPooledTapeWithTimestampReleasesAllStreamsOnClose(NativeEnvironment.Backend backend) throws Exception {
        try (var env = new NativeEnvironment(NativeTestSupport.locate(directory), backend, NativeTestSupport.validation(), NativeTestSupport.recordingLogger(new ArrayList<>()));
             var runtime = env.createRuntime(); var renderer = runtime.createRenderer(NativeTestSupport.shaders(), NativeTestSupport.submissionMode());
             var texture = renderer.createTexture(4, 4, 1, 1, NativeTexture.Format.RGBA8, NativeTexture.ATTACHMENT | NativeTexture.READBACK);
             var pool = new LucioraQueryPool(renderer, 1)) {
            var storageField = CommandTape.class.getDeclaredField("storage");
            storageField.setAccessible(true);
            var region = new Region(texture, 0, 0, 0, 0, 4, 4);
            var queryWritesField = storageField.getType().getDeclaredField("queryWrites");
            queryWritesField.setAccessible(true);
            var contentsMethod = queryWritesField.getType().getDeclaredMethod("contents");
            contentsMethod.setAccessible(true);
            MemorySegment queriesSeg;
            try (var tape = new CommandTape(renderer)) {
                tape.clearColor(region, 1, 0, 0, 1);
                tape.writeTimestamp(pool, 0);
                Object storage = storageField.get(tape);
                queriesSeg = (MemorySegment)contentsMethod.invoke(queryWritesField.get(storage));
                assertTrue(queriesSeg.scope().isAlive());
            }
            assertFalse(queriesSeg.scope().isAlive());
        }
    }

    private static void checkPixels(byte[] pixels, int... row) {
        assertEquals(8 * row.length, pixels.length);
        var bytes = ByteBuffer.wrap(pixels).order(ByteOrder.LITTLE_ENDIAN);
        for (int y = 0; y < 2; ++y)
            for (int expected : row)
                assertEquals(expected, bytes.getInt());
    }
}
