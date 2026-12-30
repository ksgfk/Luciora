package dev.luciora.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.google.common.util.concurrent.ExecutionError;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.blaze3d.vertex.VertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.DepthStencilState;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.WorldScene;
import dev.luciora.client.renderpearl.CanvasPolicy.CanvasVetoReason;
import dev.luciora.client.renderpearl.CommandTape.MidWorldSubmitTrigger;
import dev.luciora.client.renderpearl.LucioraGpuDevice.CanvasPrewarmer;
import dev.luciora.client.renderpearl.LucioraGpuDevice.Phase;
import dev.luciora.client.renderpearl.LucioraGpuDevice.SubmitGovernance;
import dev.luciora.client.rhi.NativeBuffer;
import dev.luciora.client.rhi.NativeProgram;
import dev.luciora.client.rhi.NativeTexture;
import dev.luciora.client.terrain.TerrainGate;
import dev.luciora.client.world.Pipelines;
import dev.luciora.client.world.ShaderOrigins;
import dev.luciora.diagnostics.LucioraDiagnostics;

import java.lang.foreign.MemorySegment;
import java.lang.reflect.Field;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.Set;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.CyclicBarrier;
import java.util.concurrent.Executors;
import java.util.concurrent.ForkJoinWorkerThread;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.BooleanSupplier;
import java.util.function.Supplier;

import net.minecraft.client.renderer.ShaderDefines;
import net.minecraft.client.renderer.pipeline.variant.TerrainRenderPipelineVariant;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.PreparableReloadListener;
import org.junit.jupiter.api.Test;

final class MidWorldSubmitTest {
    private static final class TestRenderPipeline extends RenderPipeline {
        TestRenderPipeline(String name) {
            this(name, Map.of(ShaderType.VERTEX, Identifier.parse("minecraft:core/test")));
        }

        TestRenderPipeline(String name, Map<ShaderType, Identifier> shaders) {
            super(
                Identifier.parse(name),
                shaders,
                ShaderDefines.EMPTY,
                List.of(),
                new ColorTargetState[] {new ColorTargetState(Optional.empty(), 15)},
                DepthStencilState.DEFAULT,
                PolygonMode.FILL,
                true,
                new VertexFormat[0],
                PrimitiveTopology.TRIANGLES,
                0);
        }
    }

    private record RegisteredLinearCall(String shader, String mode, String program, long mask, int[] words, long handle) {}

    private static final class RecordingLinearOps implements LucioraPipeline.LinearPipelineOps {
        private final AtomicLong nextHandle = new AtomicLong(1000L);
        private final List<RegisteredLinearCall> registered = new CopyOnWriteArrayList<>();
        private final List<Long> destroyed = new CopyOnWriteArrayList<>();

        @Override
        public long registerMaterialPipeline(NativeProgram pack, String shader, String mode, String program, long mask, int[] words) {
            long handle = nextHandle.incrementAndGet();
            registered.add(new RegisteredLinearCall(shader, mode, program, mask, words.clone(), handle));
            return handle;
        }

        @Override
        public void destroyPipeline(long handle) {
            destroyed.add(handle);
        }
    }

    private static ShaderSource dummyShaderSource() {
        return new ShaderSource() {
            @Override
            public String getShader(Identifier id, ShaderType type) {
                return null;
            }

            @Override
            public CachedIncludeSource getInclude(Identifier id) {
                return null;
            }

            @Override
            public void close() {}
        };
    }

    private static int[] baseStateWords() {
        int[] words = new int[18];
        words[8] = 1;
        words[9] = NativeTexture.Format.RGBA8.ordinal();
        words[10] = 0xF;
        return words;
    }

    private static ShaderProgramCache.Artifact syntheticArtifact(String shader, String programName, String companionName) {
        var primary = new LucioraPrograms.Program(
            programName,
            Map.of(),
            Map.of(),
            0,
            new LucioraPrograms.MaterialPass(shader, "world", 0L));
        var companion = companionName == null ? null : new LucioraPrograms.Program(
            companionName,
            Map.of(),
            Map.of(),
            0,
            new LucioraPrograms.MaterialPass(shader, "compat", 1L));
        return new ShaderProgramCache.Artifact(primary, null, companion);
    }

    private static LucioraPrograms.Preparation syntheticPreparation(String name, boolean instanced, Supplier<ShaderProgramCache.Artifact> canvas) {
        var pass = new LucioraPrograms.MaterialPass("luciora:glsl/" + name, "world", 0L);
        var inst = !instanced ? null : new LucioraPrograms.InstancedPreparation(
            "entity",
            new LucioraPrograms.MaterialPass("luciora:glsl/" + name, "compat", 1L),
            name + "_instanced",
            baseStateWords(),
            List.of(),
            List.of());
        return new LucioraPrograms.Preparation(name, baseStateWords(), List.of(), List.of(), null, inst, true, pass, canvas);
    }

    private static CommandTape.Stream uploadStream(CommandTape tape) throws Exception {
        Field storageField = CommandTape.class.getDeclaredField("storage");
        storageField.setAccessible(true);
        Object storage = storageField.get(tape);
        Field uploadsField = storage.getClass().getDeclaredField("uploads");
        uploadsField.setAccessible(true);
        return (CommandTape.Stream) uploadsField.get(storage);
    }

    private static CanvasPolicy canvasPolicy(CommandTape tape) throws Exception {
        Field canvasField = CommandTape.class.getDeclaredField("canvas");
        canvasField.setAccessible(true);
        return (CanvasPolicy) canvasField.get(tape);
    }

    private static void awaitCondition(String description, BooleanSupplier condition) throws InterruptedException {
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5L);
        while (!condition.getAsBoolean()) {
            if (System.nanoTime() > deadline) {
                throw new AssertionError("Timed out waiting for " + description);
            }
            Thread.sleep(5L);
        }
    }
    private static RenderPassDescriptor.Attachment attachment(GpuFormat format) {
        var view = (GpuTextureView) Proxy.newProxyInstance(
            MidWorldSubmitTest.class.getClassLoader(),
            new Class<?>[] {GpuTextureView.class, GpuTexture.class},
            (proxy, method, args) -> switch (method.getName()) {
                case "texture" -> proxy;
                case "getFormat" -> format;
                case "getMipLevels" -> 1;
                case "baseMipLevel" -> 0;
                case "getWidth" -> 1280;
                case "getHeight" -> 720;
                default -> throw new AssertionError(method);
            });
        return new RenderPassDescriptor.Attachment(view, true, true, null);
    }

    private static CommandTape.Stream commandStream(CommandTape tape) throws Exception {
        Field storageField = CommandTape.class.getDeclaredField("storage");
        storageField.setAccessible(true);
        Object storage = storageField.get(tape);
        Field commandsField = storage.getClass().getDeclaredField("commands");
        commandsField.setAccessible(true);
        return (CommandTape.Stream) commandsField.get(storage);
    }

    private static MemorySegment commandContents(CommandTape tape) throws Exception {
        return commandStream(tape).contents();
    }

    private static boolean isRasterOpen(CommandTape tape) {
        try {
            Field rasterOpenField = CommandTape.class.getDeclaredField("rasterOpen");
            rasterOpenField.setAccessible(true);
            return rasterOpenField.getBoolean(tape);
        } catch (ReflectiveOperationException e) {
            throw new AssertionError(e);
        }
    }

    private static void setRasterOpen(CommandTape tape, boolean open) throws Exception {
        Field rasterOpenField = CommandTape.class.getDeclaredField("rasterOpen");
        rasterOpenField.setAccessible(true);
        rasterOpenField.setBoolean(tape, open);
    }

    private static long beginSyntheticRasterPass(CommandTape tape, RenderPassDescriptor pass, long colorHandle, long depthHandle) throws Exception {
        assertFalse(isRasterOpen(tape));
        CommandTape.Stream commands = commandStream(tape);
        long passOffset = commands.position();
        var area = pass.renderArea();
        assertNotNull(area);
        int passSize = 32 + 40 * pass.attachments().size();
        MemorySegment record = commands.append(passSize);
        record.set(JAVA_INT, 0L, 12);
        record.set(JAVA_INT, 4L, passSize);
        record.set(JAVA_INT, 8L, 1);
        record.set(JAVA_INT, 12L, 1);
        record.set(JAVA_INT, 16L, area.x());
        record.set(JAVA_INT, 20L, area.y());
        record.set(JAVA_INT, 24L, area.width());
        record.set(JAVA_INT, 28L, area.height());
        // Color wire::Attachment at offset 32 (40 bytes)
        record.set(JAVA_LONG, 32L, colorHandle);
        record.set(JAVA_INT, 40L, 0);
        record.set(JAVA_INT, 44L, 0);
        record.set(JAVA_INT, 48L, 0);
        record.set(JAVA_INT, 52L, 0);
        record.set(JAVA_FLOAT, 56L, 0.0F);
        record.set(JAVA_FLOAT, 60L, 0.0F);
        record.set(JAVA_FLOAT, 64L, 0.0F);
        record.set(JAVA_FLOAT, 68L, 0.0F);
        // Depth wire::Attachment at offset 72 (40 bytes)
        record.set(JAVA_LONG, 72L, depthHandle);
        record.set(JAVA_INT, 80L, 0);
        record.set(JAVA_INT, 84L, 0);
        record.set(JAVA_INT, 88L, 0);
        record.set(JAVA_INT, 92L, 0);
        record.set(JAVA_FLOAT, 96L, 0.0F);
        record.set(JAVA_FLOAT, 100L, 0.0F);
        record.set(JAVA_FLOAT, 104L, 0.0F);
        record.set(JAVA_FLOAT, 108L, 0.0F);
        canvasPolicy(tape).begin(pass, passOffset, false);
        setRasterOpen(tape, true);
        return passOffset;
    }

    @Test
    void canvasAbortPreventsLinearPatchingAfterMidWorldSubmit() {
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var layout = RenderPassLayout.simple("world", GpuFormat.RGBA8_UNORM, GpuFormat.D32_FLOAT);
        var pass = new RenderPassDescriptor(() -> "world", layout, List.of(color, depth), null);
        var projection = new GpuBufferSlice(null, 0, 64);
        try (var commands = new CommandTape.Stream(64)) {
            var canvas = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            canvas.jitter(42L, new float[16]);
            canvas.begin(pass, commands.reserve(8), false);
            canvas.uniform(projection, commands.reserve(16));
            var before = commands.contents().toArray(JAVA_LONG);
            canvas.abort("mid-world submit");
            canvas.finish(commands.contents());
            assertArrayEquals(before, commands.contents().toArray(JAVA_LONG));
            assertFalse(WorldScene.linearFrame());
        } finally {
            WorldScene.canvasMode(false);
        }
    }

    @Test
    void midWorldSubmitHandsOffOrderedFlagAndSceneContextToContinuationTape() throws Exception {
        try (var tape1 = new CommandTape(null, null);
             var tape2 = new CommandTape(null, null);
             var tape3 = new CommandTape(null, null)) {
            byte[] coreView = new byte[368];
            coreView[0] = 4; // non-zero sentinel inside CoreView payload
            byte[] env = new byte[288];
            env[0] = 7;
            byte[] visibleIds = new byte[8];
            visibleIds[0] = 1;
            visibleIds[4] = 2;

            // Seed tape1 with an active ordered world scene (options = depthViews:2 | rgss:256 | ordered:512 = 770)
            // and SOLID (layer 1) already recorded, while TRANSLUCENT (layer 3) has not drawn yet.
            int initialOptions = 2 | 256 | 512;
            var seed = new CommandTape.WorldContinuation(
                9L, initialOptions, 1000L, 300L, coreView, env, visibleIds,
                new long[0], new NativeBuffer[0], new NativeTexture[0], null, 1 << 1);
            tape1.continueWorld(seed);
            assertTrue(tape1.recordedLayer(1));
            assertFalse(tape1.recordedLayer(3));

            // Mid-world submit BEFORE translucent draw:
            // Tape 1 MUST clear ordered (bit 512) so WorldRenderer::Complete() succeeds;
            // Continuation for Tape 2 MUST retain ordered (bit 512) and managedLayers (layer 1).
            var cont1 = tape1.prepareMidWorldSubmit();
            assertNotNull(cont1);
            var bytes1 = commandContents(tape1);
            assertEquals(26, bytes1.get(JAVA_INT, 0));
            assertEquals(initialOptions & ~512, bytes1.get(JAVA_INT, 16));
            assertEquals(initialOptions, cont1.options);

            tape2.continueWorld(cont1);
            assertTrue(tape2.recordedLayer(1));
            assertFalse(tape2.recordedLayer(3));
            var bytes2 = commandContents(tape2);
            assertEquals(26, bytes2.get(JAVA_INT, 0));
            assertEquals(9L, bytes2.get(JAVA_LONG, 8));
            assertEquals(initialOptions, bytes2.get(JAVA_INT, 16));
            // Tag 3 (SectionDelta) starts at 40 + (8+368) + (8+0) = 424: updates=0, visible=8, removed=0.
            assertEquals(3, bytes2.get(JAVA_INT, 424));
            assertEquals(0, bytes2.get(JAVA_INT, 432));
            assertEquals(8, bytes2.get(JAVA_INT, 436));
            assertEquals(0, bytes2.get(JAVA_INT, 440));
            assertEquals(1, bytes2.get(JAVA_INT, 448));
            assertEquals(2, bytes2.get(JAVA_INT, 452));

            // Now record TRANSLUCENT (layer 3) on Tape 2 and trigger a second mid-world submit:
            // Tape 2 MUST keep ordered (bit 512), while Tape 3 MUST clear ordered (bit 512).
            tape2.recordedTerrain(3);
            assertTrue(tape2.recordedLayer(3));
            var cont2 = tape2.prepareMidWorldSubmit();
            assertNotNull(cont2);
            assertEquals(initialOptions, bytes2.get(JAVA_INT, 16));
            assertEquals(initialOptions & ~512, cont2.options);

            tape3.continueWorld(cont2);
            assertTrue(tape3.recordedLayer(1));
            assertTrue(tape3.recordedLayer(3));
            assertEquals(initialOptions & ~512, commandContents(tape3).get(JAVA_INT, 16));
        }
    }

    @Test
    void commandTapeDeduplicatesSamePassAndScissorButAllowsRepeatedOrSplitScissorDraws() {
        try (var tape = new CommandTape(null, null)) {
            var seed = new CommandTape.WorldContinuation(
                1L, 0, 1000L, 300L, new byte[368], null, new byte[0],
                new long[0], new NativeBuffer[0], new NativeTexture[0], null, 0);
            tape.continueWorld(seed);

            // First SOLID draw in passGen=1 with left scissor (0, 0, 427, 480).
            assertFalse(tape.recordedLayerDraw(1, 1, 0, 0, 427, 480));
            tape.recordedTerrain(1, 1, 0, 0, 427, 480);

            // Second page of the same pass & scissor -> deduplicated.
            assertTrue(tape.recordedLayerDraw(1, 1, 0, 0, 427, 480));

            // Same layer & passGen with a different right scissor -> NOT deduplicated.
            assertFalse(tape.recordedLayerDraw(1, 1, 427, 0, 427, 480));
            tape.recordedTerrain(1, 1, 427, 0, 427, 480);
            assertTrue(tape.recordedLayerDraw(1, 1, 427, 0, 427, 480));

            // Repeated renderLayers pass (passGen=2) with the same scissor -> NOT deduplicated.
            assertFalse(tape.recordedLayerDraw(1, 2, 427, 0, 427, 480));
            // Independent CUTOUT layer (layer 2) unaffected by SOLID.
            assertFalse(tape.recordedLayerDraw(2, 1, 0, 0, 427, 480));
        }
    }

    @Test
    void worldSceneElidedLayersStayFrozenAcrossMidFrameVeto() throws Exception {
        Field activeField = WorldScene.class.getDeclaredField("active");
        Field elidedField = WorldScene.class.getDeclaredField("frameElidedLayers");
        Field vetoField = TerrainGate.class.getDeclaredField("veto");
        Field evidenceField = TerrainGate.class.getDeclaredField("EVIDENCE");
        activeField.setAccessible(true);
        elidedField.setAccessible(true);
        vetoField.setAccessible(true);
        evidenceField.setAccessible(true);

        boolean prevActive = activeField.getBoolean(null);
        int prevElided = elidedField.getInt(null);
        boolean prevVeto = vetoField.getBoolean(null);
        @SuppressWarnings("unchecked")
        var evidence = (Set<String>) evidenceField.get(null);
        var prevEvidence = Set.copyOf(evidence);
        try {
            vetoField.setBoolean(null, false);
            evidence.clear();
            activeField.setBoolean(null, true);
            elidedField.setInt(null, 7);

            // Simulate SOLID triggering a mid-frame partial-scissor veto.
            assertEquals(7, WorldScene.elidedTerrainLayers());
            WorldScene.vetoTerrain("unit-test partial scissor");

            // CUTOUT and TRANSLUCENT later in the same frame MUST still observe the frozen elision mask 7.
            assertEquals(7, WorldScene.elidedTerrainLayers());
            assertFalse(WorldScene.terrainAllowElision());
        } finally {
            activeField.setBoolean(null, prevActive);
            elidedField.setInt(null, prevElided);
            vetoField.setBoolean(null, prevVeto);
            evidence.clear();
            evidence.addAll(prevEvidence);
        }
    }

    @Test
    void eagerCanvasPrewarmUsesBoundedDaemonExecutorAndRegistersCompanionsWithoutBlocking() throws Exception {
        var ops = new RecordingLinearOps();
        var started = new CountDownLatch(2);
        var release = new CountDownLatch(1);
        var workerThreads = new CopyOnWriteArrayList<Thread>();
        var renderThread = Thread.currentThread();

        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});
        try (var prewarmer = new CanvasPrewarmer(2, 16)) {
            var scope = prewarmer.currentScope();
            var renderPipeline = new TestRenderPipeline("minecraft:pipeline/entity_cutout");

            var zeroBasePrep = syntheticPreparation("entity_zerobase", false, () -> {
                workerThreads.add(Thread.currentThread());
                started.countDown();
                try {
                    assertTrue(release.await(5L, TimeUnit.SECONDS));
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    throw new IllegalStateException(e);
                }
                return syntheticArtifact("luciora:glsl/entity_zerobase_linear", "entity_zb_lin", null);
            });
            var zeroBase = LucioraPipeline.createForTest(renderPipeline, zeroBasePrep, 200L, 0L, null, ops, prewarmer, scope);

            var primaryPrep = syntheticPreparation("entity_primary", true, () -> {
                workerThreads.add(Thread.currentThread());
                started.countDown();
                try {
                    assertTrue(release.await(5L, TimeUnit.SECONDS));
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    throw new IllegalStateException(e);
                }
                return syntheticArtifact("luciora:glsl/entity_linear", "entity_lin", "entity_inst_lin");
            });
            var primary = LucioraPipeline.createForTest(renderPipeline, primaryPrep, 100L, 101L, zeroBase, ops, prewarmer, scope);

            // Eager dispatch starts immediately on construction/registration without calling linear().
            assertTrue(started.await(5L, TimeUnit.SECONDS));
            assertEquals(2, workerThreads.size());
            for (Thread worker : workerThreads) {
                assertTrue(worker.isDaemon());
                assertTrue(worker.getName().startsWith(CanvasPrewarmer.THREAD_NAME_PREFIX));
                assertNotEquals(renderThread, worker);
                assertFalse(worker instanceof ForkJoinWorkerThread);
            }

            // Calling linear() while workers are running MUST NOT block via join().
            long beforeNs = System.nanoTime();
            assertEquals(0L, primary.linear(false));
            assertEquals(0L, primary.linear(true));
            assertEquals(0L, zeroBase.linear(false));
            assertTrue(System.nanoTime() - beforeNs < TimeUnit.MILLISECONDS.toNanos(250L));
            assertEquals(0, ops.registered.size());

            release.countDown();
            awaitCondition("both canvas prewarm tasks complete", () -> prewarmer.completedCount() == 2L);
            // Worker threads must never register native pipelines directly.
            assertEquals(0, ops.registered.size());

            // Drain on the render thread eagerly registers primary, instanced companion, and zeroBase variants.
            int drained = prewarmer.drainCompleted(() -> true);
            assertEquals(2, drained);
            assertEquals(3, ops.registered.size());

            long primaryLinear = primary.linear(false);
            long instancedLinear = primary.linear(true);
            long zeroBaseLinear = zeroBase.linear(false);
            assertNotEquals(0L, primaryLinear);
            assertNotEquals(0L, instancedLinear);
            assertNotEquals(0L, zeroBaseLinear);
            assertEquals(zeroBaseLinear, primary.zeroBaseHandle(primaryLinear));
            assertEquals(200L, primary.zeroBaseHandle(100L));

            for (var call : ops.registered) {
                assertEquals(2, call.words()[8]);
                assertEquals(NativeTexture.Format.RGBA16F.ordinal(), call.words()[call.words().length - 18]);
                assertEquals(NativeTexture.Format.R8.ordinal(), call.words()[call.words().length - 9]);
                assertEquals(1, call.words()[call.words().length - 8]);
            }

            // Verify 0A linear canvas succeeds with zero SHADER_COMPILING 0B vetoes after warmup drain.
            WorldScene.canvasMode(true);
            var color = attachment(GpuFormat.RGBA8_UNORM);
            var depth = attachment(GpuFormat.D32_FLOAT);
            var layout = RenderPassLayout.simple("world", GpuFormat.RGBA8_UNORM, GpuFormat.D32_FLOAT);
            var pass = new RenderPassDescriptor(() -> "world", layout, List.of(color, depth), null);
            var projection = new GpuBufferSlice(null, 0, 64);
            try (var commands = new CommandTape.Stream(256)) {
                long passOffset = commands.reserve(8);
                long draw0 = commands.reserve(64);
                long draw1 = commands.reserve(64);
                var policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
                policy.begin(pass, passOffset, false);
                policy.draw(primary, draw0, -1L, false, false);
                policy.draw(primary, draw1, -1L, true, false);
                policy.finish(commands.contents());
                assertTrue(WorldScene.linearFrame());
                assertEquals(CanvasVetoReason.NONE, WorldScene.canvasVetoReason());
                assertEquals(primaryLinear, commands.contents().get(JAVA_LONG, draw0 + 8L));
                assertEquals(instancedLinear, commands.contents().get(JAVA_LONG, draw1 + 8L));
            }

            primary.close();
            assertTrue(ops.destroyed.contains(primaryLinear));
            assertTrue(ops.destroyed.contains(instancedLinear));
            assertTrue(ops.destroyed.contains(zeroBaseLinear));
            assertTrue(ops.destroyed.contains(100L));
            assertTrue(ops.destroyed.contains(101L));
            assertTrue(ops.destroyed.contains(200L));

            prewarmer.close();
            assertTrue(prewarmer.isClosed());
            assertTrue(prewarmer.isShutdown());
            long closedGen = prewarmer.currentGeneration();
            var closedScope = prewarmer.scopeFor(dummyShaderSource());
            assertTrue(prewarmer.isStale(closedScope));
            assertEquals(closedGen, prewarmer.bumpGeneration());
            assertEquals(0, prewarmer.drainCompleted(() -> true));
            assertFalse(prewarmer.submit(primary, () -> syntheticArtifact("s", "p", null), closedScope));
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void reloadLifecycleDiscardsRetiredReloadPrewarmsWhilePreservingFallbackAndIndependentSources() throws Exception {
        var ops = new RecordingLinearOps();
        var inFlightStarted = new CountDownLatch(1);
        var inFlightRelease = new CountDownLatch(1);
        var queuedSupplierCalls = new AtomicInteger();
        var inFlightSupplierCalls = new AtomicInteger();
        var failedReloadSupplierCalls = new AtomicInteger();

        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});
        try (var prewarmer = new CanvasPrewarmer(1, 8)) {
            var fallbackSource = dummyShaderSource();
            var reload1Source = dummyShaderSource();
            var failedReloadSource = dummyShaderSource();
            var reload2Source = dummyShaderSource();
            var independentSource = dummyShaderSource();
            var rp = new TestRenderPipeline("minecraft:pipeline/terrain");

            // Startup fallback PipelineCache (GameRenderer$1 analog) is live across all reloads.
            var fallbackScopeBefore = prewarmer.scopeFor(fallbackSource);
            assertFalse(prewarmer.isStale(fallbackScopeBefore));
            var fallbackBeforePrep = syntheticPreparation("fallback_before", false, () -> syntheticArtifact("luciora:glsl/fb0", "fb0_lin", null));
            var fallbackBefore = LucioraPipeline.createForTest(rp, fallbackBeforePrep, 5L, 0L, null, ops, prewarmer, fallbackScopeBefore);
            awaitCondition("fallbackBefore completed", () -> prewarmer.completedCount() == 1L);
            assertEquals(1, prewarmer.drainCompleted(() -> true));
            assertNotEquals(0L, fallbackBefore.linear(false));

            // Reload 1 registers reload1Source and schedules completed, in-flight, and queued tasks.
            var reload1Scope = prewarmer.registerReloadSource(reload1Source);
            assertFalse(prewarmer.isStale(reload1Scope));
            assertFalse(prewarmer.isStale(fallbackScopeBefore));

            var donePrep = syntheticPreparation("stale_done", false, () -> syntheticArtifact("luciora:glsl/done", "done_lin", null));
            var staleDone = LucioraPipeline.createForTest(rp, donePrep, 10L, 0L, null, ops, prewarmer, reload1Scope);
            awaitCondition("staleDone completed", () -> prewarmer.completedCount() == 2L);

            var inFlightPrep = syntheticPreparation("stale_inflight", false, () -> {
                inFlightSupplierCalls.incrementAndGet();
                inFlightStarted.countDown();
                try {
                    assertTrue(inFlightRelease.await(5L, TimeUnit.SECONDS));
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    throw new IllegalStateException(e);
                }
                return syntheticArtifact("luciora:glsl/inflight", "inflight_lin", null);
            });
            var staleInFlight = LucioraPipeline.createForTest(rp, inFlightPrep, 20L, 0L, null, ops, prewarmer, reload1Scope);
            assertTrue(inFlightStarted.await(5L, TimeUnit.SECONDS));

            var queuedPrep = syntheticPreparation("stale_queued", false, () -> {
                queuedSupplierCalls.incrementAndGet();
                return syntheticArtifact("luciora:glsl/queued", "queued_lin", null);
            });
            var staleQueued = LucioraPipeline.createForTest(rp, queuedPrep, 30L, 0L, null, ops, prewarmer, reload1Scope);

            // A failed reload compiles with failedReloadSource then closes its new PipelineCache without replacing reload1Source.
            var failedScope = prewarmer.registerReloadSource(failedReloadSource);
            var failedPrep = syntheticPreparation("failed_reload", false, () -> {
                failedReloadSupplierCalls.incrementAndGet();
                return syntheticArtifact("luciora:glsl/failed", "failed_lin", null);
            });
            var failedPipeline = LucioraPipeline.createForTest(rp, failedPrep, 35L, 0L, null, ops, prewarmer, failedScope);
            prewarmer.retireSource(failedReloadSource);
            assertTrue(prewarmer.isStale(failedScope));
            assertFalse(prewarmer.isStale(reload1Scope));
            assertFalse(prewarmer.isStale(fallbackScopeBefore));

            // Reload 2 compiles pipelines BEFORE apply() retires reload1Source (matching ShaderManager.reload ordering).
            var reload2Scope = prewarmer.registerReloadSource(reload2Source);
            var freshPrep = syntheticPreparation("fresh_reload2", false, () -> syntheticArtifact("luciora:glsl/fresh", "fresh_lin", null));
            var fresh = LucioraPipeline.createForTest(rp, freshPrep, 40L, 0L, null, ops, prewarmer, reload2Scope);

            // An overlapping newer reload3Source loaded before reload2 applies must NOT be retired when reload2 applies.
            var overlappingNewerSource = dummyShaderSource();
            var overlappingNewerScope = prewarmer.registerReloadSource(overlappingNewerSource);

            // ShaderManager.apply() closes oldCache(reload1Source) and invokes onReloadApplied(reload2Source).
            prewarmer.retireSource(reload1Source);
            prewarmer.onReloadApplied(reload2Source);
            assertTrue(prewarmer.isStale(reload1Scope));
            assertFalse(prewarmer.isStale(reload2Scope));
            assertFalse(prewarmer.isStale(overlappingNewerScope));
            assertFalse(prewarmer.isStale(fallbackScopeBefore));
            // Late lookup on already-retired reload1Source stays retired and cannot resurrect stale work.
            assertTrue(prewarmer.isStale(prewarmer.scopeFor(reload1Source)));

            // An independent ShaderSource (e.g. external PipelineBuilder caller) must not invalidate reload2Source or fallbackSource.
            var independentScope = prewarmer.scopeFor(independentSource);
            assertFalse(prewarmer.isStale(independentScope));
            assertFalse(prewarmer.isStale(reload2Scope));
            assertFalse(prewarmer.isStale(fallbackScopeBefore));
            var independentPrep = syntheticPreparation("independent_src", false, () -> syntheticArtifact("luciora:glsl/ind", "ind_lin", null));
            var independent = LucioraPipeline.createForTest(rp, independentPrep, 45L, 0L, null, ops, prewarmer, independentScope);

            // Persistent fallback source reused AFTER successful reload MUST remain live and prewarm cleanly.
            var fallbackScopeAfter = prewarmer.scopeFor(fallbackSource);
            assertFalse(prewarmer.isStale(fallbackScopeAfter));
            var fallbackAfterPrep = syntheticPreparation("fallback_after", false, () -> syntheticArtifact("luciora:glsl/fb1", "fb1_lin", null));
            var fallbackAfter = LucioraPipeline.createForTest(rp, fallbackAfterPrep, 50L, 0L, null, ops, prewarmer, fallbackScopeAfter);

            inFlightRelease.countDown();
            awaitCondition("reload2, independent, and fallbackAfter complete", () -> prewarmer.completedCount() == 5L);
            int drained = prewarmer.drainCompleted(() -> true);
            assertEquals(3, drained);
            assertNotEquals(0L, fresh.linear(false));
            assertNotEquals(0L, independent.linear(false));
            assertNotEquals(0L, fallbackAfter.linear(false));

            // Verify fallbackAfter succeeds in 0A linear canvas with zero SHADER_COMPILING veto.
            WorldScene.canvasMode(true);
            var color = attachment(GpuFormat.RGBA8_UNORM);
            var depth = attachment(GpuFormat.D32_FLOAT);
            var layout = RenderPassLayout.simple("world", GpuFormat.RGBA8_UNORM, GpuFormat.D32_FLOAT);
            var pass = new RenderPassDescriptor(() -> "world", layout, List.of(color, depth), null);
            var projection = new GpuBufferSlice(null, 0, 64);
            try (var commands = new CommandTape.Stream(128)) {
                long passOffset = commands.reserve(8);
                long drawOffset = commands.reserve(64);
                var policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
                policy.begin(pass, passOffset, false);
                policy.draw(fallbackAfter, drawOffset, -1L, false, false);
                policy.finish(commands.contents());
                assertTrue(WorldScene.linearFrame());
                assertEquals(CanvasVetoReason.NONE, WorldScene.canvasVetoReason());
            }

            // Stale reload1 and failedReload pipelines must never register and queued stale suppliers must never run.
            assertEquals(0L, staleDone.linear(false));
            assertEquals(0L, staleInFlight.linear(false));
            assertEquals(0L, staleQueued.linear(false));
            assertEquals(0L, failedPipeline.linear(false));
            assertEquals(1, inFlightSupplierCalls.get());
            assertEquals(0, queuedSupplierCalls.get());
            assertEquals(0, failedReloadSupplierCalls.get());
            assertTrue(prewarmer.discardedCount() >= 4L);

            // Explicit global invalidation still allows future compilations on the live fallback source.
            prewarmer.bumpGeneration();
            var fallbackAfterGlobalBump = prewarmer.scopeFor(fallbackSource);
            assertFalse(prewarmer.isStale(fallbackAfterGlobalBump));

            fallbackBefore.close();
            staleDone.close();
            staleInFlight.close();
            staleQueued.close();
            failedPipeline.close();
            fresh.close();
            independent.close();
            fallbackAfter.close();
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void saturationPlusReloadPurgesStaleQueueAndWarmsFreshPipelineWithoutLinearCall() throws Exception {
        var ops = new RecordingLinearOps();
        var workerBlocked = new CountDownLatch(1);
        var workerRelease = new CountDownLatch(1);
        var staleQueuedCalls = new AtomicInteger();
        var rp = new TestRenderPipeline("minecraft:pipeline/cutout");

        try (var prewarmer = new CanvasPrewarmer(1, 1)) {
            var oldSource = dummyShaderSource();
            var newSource = dummyShaderSource();
            var oldScope = prewarmer.registerReloadSource(oldSource);

            // Saturate both the single worker and the single bounded queue slot with obsolete reload tasks.
            var staleInFlightPrep = syntheticPreparation("sat_inflight", false, () -> {
                workerBlocked.countDown();
                try {
                    assertTrue(workerRelease.await(5L, TimeUnit.SECONDS));
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    throw new IllegalStateException(e);
                }
                return syntheticArtifact("luciora:glsl/sat_old", "sat_old_lin", null);
            });
            var staleInFlight = LucioraPipeline.createForTest(rp, staleInFlightPrep, 1L, 0L, null, ops, prewarmer, oldScope);
            assertTrue(workerBlocked.await(5L, TimeUnit.SECONDS));

            var staleQueuedPrep = syntheticPreparation("sat_queued", false, () -> {
                staleQueuedCalls.incrementAndGet();
                return syntheticArtifact("luciora:glsl/sat_queued", "sat_queued_lin", null);
            });
            var staleQueued = LucioraPipeline.createForTest(rp, staleQueuedPrep, 2L, 0L, null, ops, prewarmer, oldScope);

            // Fresh reload registers before apply() retires oldSource -> overflows executor into bounded retry queue.
            var newScope = prewarmer.registerReloadSource(newSource);
            var freshPrep = syntheticPreparation("sat_fresh", false, () -> syntheticArtifact("luciora:glsl/sat_fresh", "sat_fresh_lin", null));
            var fresh = LucioraPipeline.createForTest(rp, freshPrep, 3L, 0L, null, ops, prewarmer, newScope);
            assertEquals(1L, prewarmer.rejectedCount());
            assertEquals(1, prewarmer.pendingRetryCount());

            // Retiring oldSource purges staleQueued from executor queue and immediately promotes fresh from retry queue!
            prewarmer.retireSource(oldSource);
            prewarmer.onReloadApplied(newSource);
            assertEquals(0, prewarmer.pendingRetryCount());

            // Unblock worker and drain at frame boundary WITHOUT calling fresh.linear() first.
            workerRelease.countDown();
            awaitCondition("fresh pipeline completes without linear() call", () -> prewarmer.completedCount() == 1L);
            assertEquals(1, prewarmer.drainCompleted(() -> true));
            assertEquals(0, staleQueuedCalls.get());
            assertEquals(1, ops.registered.size());
            assertEquals("sat_fresh_lin", ops.registered.getFirst().program());

            // First linear() lookup is immediately ready with zero SHADER_COMPILING stall.
            assertNotEquals(0L, fresh.linear(false));
            assertEquals(0L, staleInFlight.linear(false));
            assertEquals(0L, staleQueued.linear(false));

            staleInFlight.close();
            staleQueued.close();
            fresh.close();
        }
    }

    @Test
    void missingInstancedCanvasCompanionAfterEagerDrainReportsShaderFailedWhilePreservingOrdinaryVariant() throws Exception {
        var ops = new RecordingLinearOps();
        var rp = new TestRenderPipeline("minecraft:pipeline/entity_cutout");
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});

        try (var prewarmer = new CanvasPrewarmer(1, 4)) {
            var scope = prewarmer.currentScope();
            var prep = syntheticPreparation(
                "entity_no_companion",
                true,
                () -> syntheticArtifact("luciora:glsl/entity_no_comp", "entity_ord_lin", null));
            var pipeline = LucioraPipeline.createForTest(rp, prep, 300L, 301L, null, ops, prewarmer, scope);

            awaitCondition("missing-companion derivation completes", () -> prewarmer.completedCount() == 1L);
            assertEquals(1, prewarmer.drainCompleted(() -> true));
            assertEquals(1, ops.registered.size());
            assertEquals("entity_ord_lin", ops.registered.getFirst().program());

            // Ordinary variant remains usable in 0A linear canvas.
            long ordinaryHandle = pipeline.linear(false);
            assertNotEquals(0L, ordinaryHandle);
            WorldScene.canvasMode(true);
            var color = attachment(GpuFormat.RGBA8_UNORM);
            var depth = attachment(GpuFormat.D32_FLOAT);
            var layout = RenderPassLayout.simple("world", GpuFormat.RGBA8_UNORM, GpuFormat.D32_FLOAT);
            var pass = new RenderPassDescriptor(() -> "world", layout, List.of(color, depth), null);
            var projection = new GpuBufferSlice(null, 0, 64);
            try (var commands = new CommandTape.Stream(128)) {
                long passOffset = commands.reserve(8);
                long drawOffset = commands.reserve(64);
                var policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
                policy.begin(pass, passOffset, false);
                policy.draw(pipeline, drawOffset, -1L, false, false);
                policy.finish(commands.contents());
                assertTrue(WorldScene.linearFrame());
                assertEquals(CanvasVetoReason.NONE, WorldScene.canvasVetoReason());
                assertEquals(ordinaryHandle, commands.contents().get(JAVA_LONG, drawOffset + 8L));
            }

            // Instanced lookup after eager drain MUST report terminal SHADER_FAILED (never eternal SHADER_COMPILING).
            assertEquals(0L, pipeline.linear(true));
            assertEquals("missing instanced canvas companion", pipeline.canvasFailure());
            WorldScene.canvasMode(true);
            try (var commands = new CommandTape.Stream(128)) {
                long passOffset = commands.reserve(8);
                long drawOffset = commands.reserve(64);
                var policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
                policy.begin(pass, passOffset, false);
                policy.draw(pipeline, drawOffset, -1L, true, false);
                policy.finish(commands.contents());
                assertFalse(WorldScene.linearFrame());
                assertEquals(CanvasVetoReason.SHADER_FAILED, WorldScene.canvasVetoReason());
                assertTrue(WorldScene.canvasStatus().contains("missing instanced canvas companion"));
            }

            pipeline.close();
            assertTrue(ops.destroyed.contains(ordinaryHandle));
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void closedPipelinesFailureAndBoundedQueueSaturationRemainNonBlockingAndLeakFree() throws Exception {
        var ops = new RecordingLinearOps();
        var blockerStarted = new CountDownLatch(1);
        var blockerRelease = new CountDownLatch(1);
        var rp = new TestRenderPipeline("minecraft:pipeline/particle");

        try (var prewarmer = new CanvasPrewarmer(1, 1)) {
            var scope = prewarmer.currentScope();

            // Pipeline 1 occupies the single worker thread.
            var blockerPrep = syntheticPreparation("blocker", false, () -> {
                blockerStarted.countDown();
                try {
                    assertTrue(blockerRelease.await(5L, TimeUnit.SECONDS));
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    throw new IllegalStateException(e);
                }
                return syntheticArtifact("luciora:glsl/blocker", "blocker_lin", null);
            });
            var blocker = LucioraPipeline.createForTest(rp, blockerPrep, 1L, 0L, null, ops, prewarmer, scope);
            assertTrue(blockerStarted.await(5L, TimeUnit.SECONDS));

            // Pipeline 2 fills the 1-slot bounded queue and fails with a RuntimeException.
            var failingPrep = syntheticPreparation("failing", false, () -> {
                throw new IllegalArgumentException("Pixel local subpass");
            });
            var failing = LucioraPipeline.createForTest(rp, failingPrep, 2L, 0L, null, ops, prewarmer, scope);

            // Pipeline 3 overflows the bounded executor queue into the 1-slot bounded retry queue without throwing.
            var overflowRetryPrep = syntheticPreparation("overflow_retry", false, () -> syntheticArtifact("luciora:glsl/overflow_retry", "overflow_retry_lin", null));
            var overflowRetry = LucioraPipeline.createForTest(rp, overflowRetryPrep, 3L, 0L, null, ops, prewarmer, scope);
            assertEquals(1L, prewarmer.rejectedCount());
            assertEquals(1, prewarmer.pendingRetryCount());

            // Pipeline 4 overflows BOTH executor and bounded retry queue: rejects non-blockingly and falls back to linear() retry.
            var overflowLinearPrep = syntheticPreparation("overflow_linear", false, () -> syntheticArtifact("luciora:glsl/overflow_linear", "overflow_linear_lin", null));
            var overflowLinear = LucioraPipeline.createForTest(rp, overflowLinearPrep, 4L, 0L, null, ops, prewarmer, scope);
            assertEquals(2L, prewarmer.rejectedCount());

            // Close blocker while it is still retained (recording > 0) and still in flight!
            blocker.retain();
            blocker.close();

            blockerRelease.countDown();
            awaitCondition("failing task completes", () -> prewarmer.completedCount() == 1L);

            // Frame-boundary drain installs failing's terminal failure AND automatically flushes overflowRetry from retry queue!
            int drained = prewarmer.drainCompleted(() -> true);
            assertEquals(0, drained);
            assertEquals(0, ops.registered.size());
            assertNotNull(failing.canvasFailure());
            assertTrue(failing.canvasFailure().contains("Pixel local subpass"));
            assertEquals(0L, failing.linear(false));

            awaitCondition("overflowRetry completes via frame-boundary retry without linear() call", () -> prewarmer.completedCount() == 2L);
            assertEquals(1, prewarmer.drainCompleted(() -> true));
            assertNotEquals(0L, overflowRetry.linear(false));

            // overflowLinear (which exceeded even retry queue capacity) retries non-blockingly on linear() in the same scope.
            assertEquals(0L, overflowLinear.linear(false));
            awaitCondition("overflowLinear retry completes", () -> prewarmer.completedCount() == 3L);
            assertEquals(1, prewarmer.drainCompleted(() -> true));
            assertNotEquals(0L, overflowLinear.linear(false));
            assertEquals(2, ops.registered.size());

            // Release blocker's recording ref so destroyNative runs cleanly without leaking any linear handle.
            blocker.release();
            failing.close();
            overflowRetry.close();
            overflowLinear.close();
        }
    }

    @Test
    void reloadFailureBeforeApplyRetiresAbandonedScopeWithoutLeakingCanvasHandles() throws Exception {
        var ops = new RecordingLinearOps();
        var inFlightStarted = new CountDownLatch(1);
        var inFlightRelease = new CountDownLatch(1);
        var queuedSupplierCalls = new AtomicInteger();
        var rp = new TestRenderPipeline("minecraft:pipeline/terrain");

        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});
        try (var prewarmer = new CanvasPrewarmer(1, 8)) {
            var activeSource = dummyShaderSource();
            var activeScope = prewarmer.registerReloadSource(activeSource);
            var activePrep = syntheticPreparation("active_live", false, () -> syntheticArtifact("luciora:glsl/active_live", "active_live_lin", null));
            var activePipe = LucioraPipeline.createForTest(rp, activePrep, 10L, 0L, null, ops, prewarmer, activeScope);
            awaitCondition("activePipe completes", () -> prewarmer.completedCount() == 1L);
            // Before apply(), drainCompleted MUST NOT register native handles for a pending reload.
            assertEquals(0, prewarmer.drainCompleted(() -> true));
            assertEquals(0, ops.registered.size());
            assertEquals(1, prewarmer.pendingDeferredInstallCount());
            prewarmer.onReloadApplied(activeSource);
            assertEquals(1, prewarmer.drainCompleted(() -> true));
            assertNotEquals(0L, activePipe.linear(false));
            assertEquals(1, ops.registered.size());

            // Simulate ShaderManager.reload() failing at PreparationBarrier.wait() (e.g. TextureManager threw before ShaderManager.apply()).
            var reloadSourceRef = new AtomicReference<ShaderSource>();
            var reloadFailed = new AtomicBoolean();
            var barrierFuture = new CompletableFuture<Void>();
            var applyInvoked = new AtomicBoolean();
            var abandonedSource = dummyShaderSource();

            var abandonedScope = prewarmer.registerReloadSource(abandonedSource);
            reloadSourceRef.set(abandonedSource);
            assertFalse(prewarmer.canInstall(abandonedScope));

            var reloadFuture = barrierFuture.thenRun(() -> applyInvoked.set(true));
            reloadFuture.whenComplete((ignored, error) -> {
                if (error != null) {
                    reloadFailed.set(true);
                    ShaderSource abandoned = reloadSourceRef.get();
                    if (abandoned != null) {
                        prewarmer.retireSource(abandoned);
                    }
                }
            });

            // 1) Derivation finishes and is drained during LoadingOverlay BEFORE the barrier fails -> parked, ZERO native installs!
            var drainedBeforeFailPrep = syntheticPreparation("abandoned_drained", true, () -> syntheticArtifact("luciora:glsl/ab0", "ab0_lin", "ab0_inst_lin"));
            var drainedBeforeFail = LucioraPipeline.createForTest(rp, drainedBeforeFailPrep, 20L, 21L, null, ops, prewarmer, abandonedScope);
            awaitCondition("drainedBeforeFail completes", () -> prewarmer.completedCount() == 2L);
            assertEquals(0, prewarmer.drainCompleted(() -> true));
            assertEquals(1, ops.registered.size()); // Still ONLY activePipe; ZERO handles leaked for abandoned reload!
            assertEquals(1, prewarmer.pendingDeferredInstallCount());

            // 2) Second derivation completes into completed queue (not yet drained).
            var completedBeforeFailPrep = syntheticPreparation("abandoned_completed", false, () -> syntheticArtifact("luciora:glsl/ab1", "ab1_lin", null));
            var completedBeforeFail = LucioraPipeline.createForTest(rp, completedBeforeFailPrep, 22L, 0L, null, ops, prewarmer, abandonedScope);
            awaitCondition("completedBeforeFail completes", () -> prewarmer.completedCount() == 3L);
            assertEquals(1, prewarmer.pendingCompletedCount());

            // 3) Third derivation is in flight; fourth is queued behind it.
            var inFlightPrep = syntheticPreparation("abandoned_inflight", false, () -> {
                inFlightStarted.countDown();
                try {
                    assertTrue(inFlightRelease.await(5L, TimeUnit.SECONDS));
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    throw new IllegalStateException(e);
                }
                return syntheticArtifact("luciora:glsl/ab2", "ab2_lin", null);
            });
            var inFlight = LucioraPipeline.createForTest(rp, inFlightPrep, 23L, 0L, null, ops, prewarmer, abandonedScope);
            assertTrue(inFlightStarted.await(5L, TimeUnit.SECONDS));

            var queuedPrep = syntheticPreparation("abandoned_queued", false, () -> {
                queuedSupplierCalls.incrementAndGet();
                return syntheticArtifact("luciora:glsl/ab3", "ab3_lin", null);
            });
            var queued = LucioraPipeline.createForTest(rp, queuedPrep, 24L, 0L, null, ops, prewarmer, abandonedScope);

            // Preceding reload listener fails -> PreparationBarrier completes exceptionally; ShaderManager.apply() NEVER runs!
            barrierFuture.completeExceptionally(new IllegalStateException("TextureManager reload failed"));
            assertTrue(reloadFailed.get());
            assertFalse(applyInvoked.get());
            assertTrue(prewarmer.isStale(abandonedScope));
            assertEquals(0, prewarmer.pendingDeferredInstallCount());
            assertEquals(0, prewarmer.pendingCompletedCount());

            inFlightRelease.countDown();
            awaitCondition("inFlight worker exits", () -> prewarmer.discardedCount() >= 4L);
            assertEquals(0, prewarmer.drainCompleted(() -> true));
            assertEquals(1, ops.registered.size()); // ZERO native canvas handles registered for any abandoned pipeline!
            assertEquals(0, queuedSupplierCalls.get());
            assertEquals(0L, drainedBeforeFail.linear(false));
            assertEquals(0L, drainedBeforeFail.linear(true));
            assertEquals(0L, completedBeforeFail.linear(false));
            assertEquals(0L, inFlight.linear(false));
            assertEquals(0L, queued.linear(false));
            assertEquals(1, ops.registered.size());

            // Previously active reload remains live and can still prewarm and install new pipelines cleanly.
            var postFailActiveScope = prewarmer.scopeFor(activeSource);
            assertFalse(prewarmer.isStale(postFailActiveScope));
            assertTrue(prewarmer.canInstall(postFailActiveScope));
            var activeFollowupPrep = syntheticPreparation("active_followup", false, () -> syntheticArtifact("luciora:glsl/active_f", "active_f_lin", null));
            var activeFollowup = LucioraPipeline.createForTest(rp, activeFollowupPrep, 25L, 0L, null, ops, prewarmer, postFailActiveScope);
            awaitCondition("activeFollowup completes", () -> prewarmer.completedCount() == 4L);
            assertEquals(1, prewarmer.drainCompleted(() -> true));
            assertNotEquals(0L, activeFollowup.linear(false));

            activePipe.close();
            activeFollowup.close();
            drainedBeforeFail.close();
            completedBeforeFail.close();
            inFlight.close();
            queued.close();
        } finally {
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void reversedReloadConfigLoadOrderPreservesAndAppliesBothReloads() throws Exception {
        var ops = new RecordingLinearOps();
        var rp = new TestRenderPipeline("minecraft:pipeline/cutout");

        try (var prewarmer = new CanvasPrewarmer(2, 8)) {
            var sourceA = dummyShaderSource();
            var sourceB = dummyShaderSource();

            // Reload A starts first, Reload B starts second, but B finishes loadConfigs() BEFORE A!
            var scopeB = prewarmer.registerReloadSource(sourceB);
            var scopeA = prewarmer.registerReloadSource(sourceA);
            assertFalse(prewarmer.canInstall(scopeB));
            assertFalse(prewarmer.canInstall(scopeA));

            var pipeBPrep = syntheticPreparation("reload_b", false, () -> syntheticArtifact("luciora:glsl/rb", "rb_lin", null));
            var pipeB = LucioraPipeline.createForTest(rp, pipeBPrep, 100L, 0L, null, ops, prewarmer, scopeB);
            var pipeAPrep = syntheticPreparation("reload_a", false, () -> syntheticArtifact("luciora:glsl/ra", "ra_lin", null));
            var pipeA = LucioraPipeline.createForTest(rp, pipeAPrep, 101L, 0L, null, ops, prewarmer, scopeA);

            awaitCondition("both reversed reloads derive", () -> prewarmer.completedCount() == 2L);
            assertEquals(0, prewarmer.drainCompleted(() -> true));
            assertEquals(0, ops.registered.size());
            assertEquals(2, prewarmer.pendingDeferredInstallCount());

            // Reload A applies FIRST -> A installs; B MUST stay live (NOT retired despite loading configs earlier!).
            prewarmer.onReloadApplied(sourceA);
            assertFalse(prewarmer.isStale(scopeA));
            assertTrue(prewarmer.canInstall(scopeA));
            assertFalse(prewarmer.isStale(scopeB));
            assertFalse(prewarmer.canInstall(scopeB));
            assertEquals(1, prewarmer.drainCompleted(() -> true));
            assertNotEquals(0L, pipeA.linear(false));
            assertEquals(0L, pipeB.linear(false));
            assertEquals(1, prewarmer.pendingDeferredInstallCount());

            // Additional pipeline compiled for pending Reload B after A applied MUST still submit and warm cleanly.
            var lateBScope = prewarmer.scopeFor(sourceB);
            assertFalse(prewarmer.isStale(lateBScope));
            var pipeB2Prep = syntheticPreparation("reload_b2", false, () -> syntheticArtifact("luciora:glsl/rb2", "rb2_lin", null));
            var pipeB2 = LucioraPipeline.createForTest(rp, pipeB2Prep, 102L, 0L, null, ops, prewarmer, lateBScope);
            awaitCondition("pipeB2 completes", () -> prewarmer.completedCount() == 3L);

            // Reload B applies SECOND -> A retires, B promotes both parked and newly completed derivations and installs both!
            prewarmer.onReloadApplied(sourceB);
            assertTrue(prewarmer.isStale(scopeA));
            assertFalse(prewarmer.isStale(scopeB));
            assertTrue(prewarmer.canInstall(scopeB));
            assertEquals(2, prewarmer.drainCompleted(() -> true));
            assertNotEquals(0L, pipeB.linear(false));
            assertNotEquals(0L, pipeB2.linear(false));
            assertEquals(0, prewarmer.pendingDeferredInstallCount());
            assertEquals(3, ops.registered.size());

            pipeA.close();
            pipeB.close();
            pipeB2.close();
        }
    }

    private static ShaderOrigins terrainOrigins(String vertexPack, String fragmentPack) {
        var origins = new ShaderOrigins();
        origins.record("minecraft:shaders/core/terrain.vsh", vertexPack, "void main() {}");
        origins.record("minecraft:shaders/core/terrain.fsh", fragmentPack, "void main() {}");
        return origins;
    }

    @Test
    void aggregateReloadFailureRetiresAbandonedPrewarmsWhenShaderBarrierStaysIncomplete() throws Exception {
        var ops = new RecordingLinearOps();
        var inFlightStarted = new CountDownLatch(1);
        var inFlightRelease = new CountDownLatch(1);
        var queuedSupplierCalls = new AtomicInteger();
        var rp = new TestRenderPipeline("minecraft:pipeline/terrain");
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});

        var activeSource = dummyShaderSource();
        var failedSource = dummyShaderSource();
        var earlyFailSource = dummyShaderSource();
        var appliedBeforeLaterFailSource = dummyShaderSource();
        try (var prewarmer = new CanvasPrewarmer(1, 8)) {
            // 1. Baseline successful reload activates activeSource.
            var reload1State = new PreparableReloadListener.SharedState(null);
            var reload1Signal = Pipelines.beginReload(reload1State);
            var attempt1 = Pipelines.startShaderReload(reload1State, abandoned -> {
                Pipelines.abandonSource(abandoned);
                prewarmer.retireSource(abandoned);
            });
            Pipelines.registerSource(activeSource, terrainOrigins("vanilla", "vanilla"));
            var activeScope = prewarmer.registerReloadSource(activeSource);
            attempt1.bindSource(activeSource);
            var activePipe = LucioraPipeline.createForTest(
                rp, syntheticPreparation("agg_active", false, () -> syntheticArtifact("luciora:glsl/agg_active", "agg_active_lin", null)),
                500L, 0L, null, ops, prewarmer, activeScope);
            awaitCondition("activePipe completes", () -> prewarmer.completedCount() == 1L);
            Pipelines.activateSource(activeSource);
            prewarmer.onReloadApplied(activeSource);
            reload1Signal.complete(null);
            Pipelines.endReload(reload1State);
            assertEquals(1, prewarmer.drainCompleted(() -> true));
            assertNotEquals(0L, activePipe.linear(false));

            // 2. Sibling listener (e.g. GrassColorReloadListener) fails BEFORE reaching PreparationBarrier.wait():
            //    allPreparations never completes, so ShaderManager.reload()'s individual future stays pending forever,
            //    while SimpleReloadInstance's aggregate future fails fast via Util.sequenceFailFast().
            var reload2State = new PreparableReloadListener.SharedState(null);
            var reload2Signal = Pipelines.beginReload(reload2State);
            var allPreparations = new CompletableFuture<Void>();
            var previousBarrier = CompletableFuture.completedFuture((Void) null);
            var shaderBarrierFuture = allPreparations.thenCombine(previousBarrier, (unit, prev) -> null);
            var shaderListenerFuture = shaderBarrierFuture.thenRun(() -> {});
            var attempt2 = Pipelines.startShaderReload(reload2State, abandoned -> {
                Pipelines.abandonSource(abandoned);
                prewarmer.retireSource(abandoned);
            });
            attempt2.watchListenerFuture(shaderListenerFuture);
            Pipelines.registerSource(failedSource, terrainOrigins("vanilla", "vanilla"));
            var failedScope = prewarmer.registerReloadSource(failedSource);
            attempt2.bindSource(failedSource);

            var parkedPipe = LucioraPipeline.createForTest(
                rp, syntheticPreparation("agg_parked", true, () -> syntheticArtifact("luciora:glsl/agg_parked", "agg_parked_lin", "agg_parked_inst")),
                510L, 511L, null, ops, prewarmer, failedScope);
            awaitCondition("parkedPipe completes", () -> prewarmer.completedCount() == 2L);
            assertEquals(0, prewarmer.drainCompleted(() -> true));
            assertEquals(1, prewarmer.pendingDeferredInstallCount());
            assertEquals(1, ops.registered.size());

            var completedPipe = LucioraPipeline.createForTest(
                rp, syntheticPreparation("agg_completed", false, () -> syntheticArtifact("luciora:glsl/agg_completed", "agg_completed_lin", null)),
                512L, 0L, null, ops, prewarmer, failedScope);
            awaitCondition("completedPipe completes", () -> prewarmer.completedCount() == 3L);
            assertEquals(1, prewarmer.pendingCompletedCount());

            var inFlightPipe = LucioraPipeline.createForTest(
                rp,
                syntheticPreparation("agg_inflight", false, () -> {
                    inFlightStarted.countDown();
                    try {
                        assertTrue(inFlightRelease.await(5L, TimeUnit.SECONDS));
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                        throw new IllegalStateException(e);
                    }
                    return syntheticArtifact("luciora:glsl/agg_inflight", "agg_inflight_lin", null);
                }),
                513L, 0L, null, ops, prewarmer, failedScope);
            assertTrue(inFlightStarted.await(5L, TimeUnit.SECONDS));

            var queuedPipe = LucioraPipeline.createForTest(
                rp,
                syntheticPreparation("agg_queued", false, () -> {
                    queuedSupplierCalls.incrementAndGet();
                    return syntheticArtifact("luciora:glsl/agg_queued", "agg_queued_lin", null);
                }),
                514L, 0L, null, ops, prewarmer, failedScope);

            // Fail ONLY the aggregate reload signal while ShaderManager's barrier & listener future remain incomplete!
            reload2Signal.completeExceptionally(new IllegalStateException("Failed to load grass color texture"));
            Pipelines.endReload(reload2State);
            assertFalse(allPreparations.isDone());
            assertFalse(shaderListenerFuture.isDone());

            assertTrue(prewarmer.isStale(failedScope));
            assertEquals(0, prewarmer.pendingDeferredInstallCount());
            assertEquals(0, prewarmer.pendingCompletedCount());
            assertEquals(activeSource, Pipelines.activeSource());

            inFlightRelease.countDown();
            awaitCondition("inFlight worker discards", () -> prewarmer.discardedCount() >= 4L);
            assertEquals(0, prewarmer.drainCompleted(() -> true));
            assertEquals(1, ops.registered.size());
            assertEquals(0, queuedSupplierCalls.get());
            assertEquals(0L, parkedPipe.linear(false));
            assertEquals(0L, parkedPipe.linear(true));
            assertEquals(0L, completedPipe.linear(false));

            // 3. Aggregate reload fails BEFORE ShaderManager.loadConfigs() returns -> bindSource retires immediately.
            var reload3State = new PreparableReloadListener.SharedState(null);
            var reload3Signal = Pipelines.beginReload(reload3State);
            var attempt3 = Pipelines.startShaderReload(reload3State, abandoned -> {
                Pipelines.abandonSource(abandoned);
                prewarmer.retireSource(abandoned);
            });
            reload3Signal.completeExceptionally(new IllegalStateException("Early listener failed"));
            Pipelines.endReload(reload3State);
            Pipelines.registerSource(earlyFailSource, terrainOrigins("vanilla", "vanilla"));
            var earlyFailScope = prewarmer.registerReloadSource(earlyFailSource);
            attempt3.bindSource(earlyFailSource);
            assertTrue(prewarmer.isStale(earlyFailScope));
            assertEquals(activeSource, Pipelines.activeSource());

            // 4. Later listener fails during apply() AFTER ShaderManager.apply() already activated its new cache:
            //    the already-applied source MUST stay active and live (NOT retired by the later listener failure!).
            var reload4State = new PreparableReloadListener.SharedState(null);
            var reload4Signal = Pipelines.beginReload(reload4State);
            var attempt4 = Pipelines.startShaderReload(reload4State, abandoned -> {
                Pipelines.abandonSource(abandoned);
                prewarmer.retireSource(abandoned);
            });
            Pipelines.registerSource(appliedBeforeLaterFailSource, terrainOrigins("vanilla", "vanilla"));
            var appliedScope = prewarmer.registerReloadSource(appliedBeforeLaterFailSource);
            attempt4.bindSource(appliedBeforeLaterFailSource);
            var appliedPipe = LucioraPipeline.createForTest(
                rp, syntheticPreparation("agg_applied", false, () -> syntheticArtifact("luciora:glsl/agg_applied", "agg_applied_lin", null)),
                520L, 0L, null, ops, prewarmer, appliedScope);
            awaitCondition("appliedPipe completes", () -> prewarmer.completedCount() == 4L);
            Pipelines.activateSource(appliedBeforeLaterFailSource);
            Pipelines.removeSource(activeSource);
            prewarmer.retireSource(activeSource);
            prewarmer.onReloadApplied(appliedBeforeLaterFailSource);
            assertEquals(1, prewarmer.drainCompleted(() -> true));

            // Later listener throws in apply() -> aggregate fails, but appliedBeforeLaterFailSource stays live!
            reload4Signal.completeExceptionally(new IllegalStateException("Later listener apply failed"));
            Pipelines.endReload(reload4State);
            assertFalse(prewarmer.isStale(appliedScope));
            assertTrue(prewarmer.canInstall(appliedScope));
            assertEquals(appliedBeforeLaterFailSource, Pipelines.activeSource());
            assertNotEquals(0L, appliedPipe.linear(false));

            activePipe.close();
            parkedPipe.close();
            completedPipe.close();
            inFlightPipe.close();
            queuedPipe.close();
            appliedPipe.close();
        } finally {
            Pipelines.removeSource(activeSource);
            Pipelines.removeSource(failedSource);
            Pipelines.removeSource(earlyFailSource);
            Pipelines.removeSource(appliedBeforeLaterFailSource);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void reloadAttemptBindAndFailInterleavingNeverLeaksPendingAttempt() throws Exception {
        Field pendingAttemptsField = Pipelines.class.getDeclaredField("PENDING_ATTEMPTS");
        Field sourcesField = Pipelines.class.getDeclaredField("SOURCES");
        Field attemptSourceField = Pipelines.ReloadAttempt.class.getDeclaredField("source");
        pendingAttemptsField.setAccessible(true);
        sourcesField.setAccessible(true);
        attemptSourceField.setAccessible(true);
        @SuppressWarnings("unchecked")
        var pendingAttempts = (Map<ShaderSource, Pipelines.ReloadAttempt>) pendingAttemptsField.get(null);
        @SuppressWarnings("unchecked")
        var sources = (Map<ShaderSource, ShaderOrigins>) sourcesField.get(null);

        var cleanupSources = new ArrayList<ShaderSource>();
        var activeSource = dummyShaderSource();
        var racedSource = dummyShaderSource();
        var callbackSource = dummyShaderSource();
        var preBindSource = dummyShaderSource();
        var happySource = dummyShaderSource();
        cleanupSources.addAll(List.of(activeSource, racedSource, callbackSource, preBindSource, happySource));

        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});
        try (var prewarmer = new CanvasPrewarmer(1, 8);
             var pool = Executors.newFixedThreadPool(3)) {
            // Baseline active source that must remain undisturbed across all abandoned reloads.
            Pipelines.registerSource(activeSource, terrainOrigins("vanilla", "vanilla"));
            prewarmer.registerReloadSource(activeSource);
            Pipelines.activateSource(activeSource);
            prewarmer.onReloadApplied(activeSource);

            // 1. Deterministic mid-bindSource interleaving: hold Pipelines.class so the worker parks at
            //    bindSource's monitor entry, fail the reload while parked, then release and join.
            var racedState = new PreparableReloadListener.SharedState(null);
            var racedSignal = Pipelines.beginReload(racedState);
            var racedAbandonCalls = new AtomicInteger();
            var racedHeldLock = new AtomicBoolean();
            var racedAttempt = Pipelines.startShaderReload(racedState, abandoned -> {
                if (Thread.holdsLock(Pipelines.class)) {
                    racedHeldLock.set(true);
                }
                racedAbandonCalls.incrementAndGet();
                Pipelines.abandonSource(abandoned);
                prewarmer.retireSource(abandoned);
            });
            Pipelines.registerSource(racedSource, terrainOrigins("vanilla", "vanilla"));
            var racedScope = prewarmer.registerReloadSource(racedSource);

            var workerStarted = new CountDownLatch(1);
            var workerError = new AtomicReference<Throwable>();
            var worker = new Thread(() -> {
                try {
                    workerStarted.countDown();
                    racedAttempt.bindSource(racedSource);
                } catch (Throwable t) {
                    workerError.compareAndSet(null, t);
                }
            }, "luciora-bind-interleave-test");
            synchronized (Pipelines.class) {
                worker.start();
                assertTrue(workerStarted.await(5L, TimeUnit.SECONDS));
                awaitCondition("bindSource worker blocked on Pipelines monitor", () -> worker.getState() == Thread.State.BLOCKED);
                racedSignal.completeExceptionally(new IllegalStateException("Concurrent sibling listener failure"));
            }
            worker.join(5000L);
            Pipelines.endReload(racedState);
            assertFalse(worker.isAlive());
            assertNull(workerError.get());
            racedAttempt.fail();

            assertEquals(1, racedAbandonCalls.get());
            assertFalse(racedHeldLock.get());
            assertTrue(prewarmer.isStale(racedScope));
            assertEquals(activeSource, Pipelines.activeSource());
            synchronized (Pipelines.class) {
                assertFalse(pendingAttempts.containsKey(racedSource));
                assertFalse(sources.containsKey(racedSource));
                assertNull(attemptSourceField.get(racedAttempt));
            }

            // 2. Concurrent multi-thread race across bindSource, aggregate failure, and listener-future failure.
            for (int i = 0; i < 64; i++) {
                int iteration = i;
                var src = dummyShaderSource();
                cleanupSources.add(src);
                var state = new PreparableReloadListener.SharedState(null);
                var signal = Pipelines.beginReload(state);
                var listenerFuture = new CompletableFuture<Void>();
                var calls = new AtomicInteger();
                var heldLock = new AtomicBoolean();
                var attempt = Pipelines.startShaderReload(state, abandoned -> {
                    if (Thread.holdsLock(Pipelines.class)) {
                        heldLock.set(true);
                    }
                    calls.incrementAndGet();
                    Pipelines.abandonSource(abandoned);
                    prewarmer.retireSource(abandoned);
                });
                attempt.watchListenerFuture(listenerFuture);
                Pipelines.registerSource(src, terrainOrigins("vanilla", "vanilla"));
                var scope = prewarmer.registerReloadSource(src);

                var barrier = new CyclicBarrier(3);
                var bindFuture = pool.submit(() -> {
                    barrier.await(5L, TimeUnit.SECONDS);
                    attempt.bindSource(src);
                    return null;
                });
                var aggFailFuture = pool.submit(() -> {
                    barrier.await(5L, TimeUnit.SECONDS);
                    signal.completeExceptionally(new IllegalStateException("aggregate fail " + iteration));
                    return null;
                });
                var listenerFailFuture = pool.submit(() -> {
                    barrier.await(5L, TimeUnit.SECONDS);
                    listenerFuture.completeExceptionally(new IllegalStateException("listener fail " + iteration));
                    return null;
                });
                bindFuture.get(5L, TimeUnit.SECONDS);
                aggFailFuture.get(5L, TimeUnit.SECONDS);
                listenerFailFuture.get(5L, TimeUnit.SECONDS);
                Pipelines.endReload(state);

                assertEquals(1, calls.get(), "iteration " + iteration);
                assertFalse(heldLock.get(), "iteration " + iteration);
                assertTrue(prewarmer.isStale(scope), "iteration " + iteration);
                synchronized (Pipelines.class) {
                    assertFalse(pendingAttempts.containsKey(src), "iteration " + iteration);
                    assertFalse(sources.containsKey(src), "iteration " + iteration);
                    assertNull(attemptSourceField.get(attempt), "iteration " + iteration);
                }
            }

            // 3. Post-bind failure removes PENDING_ATTEMPTS before running onAbandon outside the monitor,
            //    so concurrent Pipelines access and duplicate fail() never deadlock or double-notify.
            var callbackState = new PreparableReloadListener.SharedState(null);
            var callbackSignal = Pipelines.beginReload(callbackState);
            var callbackEntered = new CountDownLatch(1);
            var concurrentCheckDone = new CountDownLatch(1);
            var callbackCalls = new AtomicInteger();
            var callbackHeldLock = new AtomicBoolean();
            var callbackPendingPresent = new AtomicBoolean();
            var callbackAttempt = Pipelines.startShaderReload(callbackState, abandoned -> {
                if (Thread.holdsLock(Pipelines.class)) {
                    callbackHeldLock.set(true);
                }
                synchronized (Pipelines.class) {
                    callbackPendingPresent.set(pendingAttempts.containsKey(abandoned));
                }
                callbackCalls.incrementAndGet();
                callbackEntered.countDown();
                try {
                    assertTrue(concurrentCheckDone.await(5L, TimeUnit.SECONDS));
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    throw new AssertionError(e);
                }
                Pipelines.abandonSource(abandoned);
                prewarmer.retireSource(abandoned);
            });
            Pipelines.registerSource(callbackSource, terrainOrigins("vanilla", "vanilla"));
            var callbackScope = prewarmer.registerReloadSource(callbackSource);
            callbackAttempt.bindSource(callbackSource);
            synchronized (Pipelines.class) {
                assertTrue(pendingAttempts.containsKey(callbackSource));
            }
            var failFuture = pool.submit(() -> {
                callbackSignal.completeExceptionally(new IllegalStateException("post-bind fail"));
                return null;
            });
            try {
                assertTrue(callbackEntered.await(5L, TimeUnit.SECONDS));
                assertEquals(activeSource, Pipelines.activeSource());
                callbackAttempt.fail();
            } finally {
                concurrentCheckDone.countDown();
            }
            failFuture.get(5L, TimeUnit.SECONDS);
            Pipelines.endReload(callbackState);

            assertEquals(1, callbackCalls.get());
            assertFalse(callbackHeldLock.get());
            assertFalse(callbackPendingPresent.get());
            assertTrue(prewarmer.isStale(callbackScope));
            synchronized (Pipelines.class) {
                assertFalse(pendingAttempts.containsKey(callbackSource));
                assertFalse(sources.containsKey(callbackSource));
                assertNull(attemptSourceField.get(callbackAttempt));
            }

            // 4. Pre-bind failure: fail() before bindSource() never inserts into PENDING_ATTEMPTS and notifies once.
            var preBindState = new PreparableReloadListener.SharedState(null);
            var preBindSignal = Pipelines.beginReload(preBindState);
            var preBindCalls = new AtomicInteger();
            var preBindHeldLock = new AtomicBoolean();
            var preBindAttempt = Pipelines.startShaderReload(preBindState, abandoned -> {
                if (Thread.holdsLock(Pipelines.class)) {
                    preBindHeldLock.set(true);
                }
                preBindCalls.incrementAndGet();
                Pipelines.abandonSource(abandoned);
                prewarmer.retireSource(abandoned);
            });
            preBindSignal.completeExceptionally(new IllegalStateException("pre-bind fail"));
            Pipelines.endReload(preBindState);
            assertEquals(0, preBindCalls.get());
            Pipelines.registerSource(preBindSource, terrainOrigins("vanilla", "vanilla"));
            var preBindScope = prewarmer.registerReloadSource(preBindSource);
            preBindAttempt.bindSource(preBindSource);
            preBindAttempt.fail();
            assertEquals(1, preBindCalls.get());
            assertFalse(preBindHeldLock.get());
            assertTrue(prewarmer.isStale(preBindScope));
            synchronized (Pipelines.class) {
                assertFalse(pendingAttempts.containsKey(preBindSource));
                assertFalse(sources.containsKey(preBindSource));
                assertNull(attemptSourceField.get(preBindAttempt));
            }

            // 5. Happy-path apply: bindSource -> activateSource clears PENDING_ATTEMPTS and suppresses later fail().
            var happyState = new PreparableReloadListener.SharedState(null);
            var happySignal = Pipelines.beginReload(happyState);
            var happyCalls = new AtomicInteger();
            var happyAttempt = Pipelines.startShaderReload(happyState, abandoned -> {
                happyCalls.incrementAndGet();
                Pipelines.abandonSource(abandoned);
                prewarmer.retireSource(abandoned);
            });
            Pipelines.registerSource(happySource, terrainOrigins("vanilla", "vanilla"));
            var happyScope = prewarmer.registerReloadSource(happySource);
            happyAttempt.bindSource(happySource);
            synchronized (Pipelines.class) {
                assertTrue(pendingAttempts.containsKey(happySource));
            }
            Pipelines.activateSource(happySource);
            prewarmer.onReloadApplied(happySource);
            synchronized (Pipelines.class) {
                assertFalse(pendingAttempts.containsKey(happySource));
                assertNull(attemptSourceField.get(happyAttempt));
            }
            happySignal.completeExceptionally(new IllegalStateException("post-apply sibling failure"));
            Pipelines.endReload(happyState);
            assertEquals(0, happyCalls.get());
            assertEquals(happySource, Pipelines.activeSource());
            assertFalse(prewarmer.isStale(happyScope));
            assertTrue(prewarmer.canInstall(happyScope));
            synchronized (Pipelines.class) {
                assertFalse(pendingAttempts.containsKey(happySource));
                assertNull(attemptSourceField.get(happyAttempt));
            }
        } finally {
            for (var src : cleanupSources) {
                Pipelines.removeSource(src);
            }
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void pipelinesSourceActivationPreservesActiveTerrainAcrossFailedAndReversedReloads() throws Exception {
        Field vetoField = TerrainGate.class.getDeclaredField("veto");
        Field evidenceField = TerrainGate.class.getDeclaredField("EVIDENCE");
        Field terrainField = Pipelines.class.getDeclaredField("TERRAIN");
        vetoField.setAccessible(true);
        evidenceField.setAccessible(true);
        terrainField.setAccessible(true);

        boolean prevVeto = vetoField.getBoolean(null);
        @SuppressWarnings("unchecked")
        var evidence = (Set<String>) evidenceField.get(null);
        var prevEvidence = Set.copyOf(evidence);
        @SuppressWarnings("unchecked")
        var terrainMap = (Map<RenderPipeline, String>) terrainField.get(null);

        var terrainPipe = new TestRenderPipeline(
            "minecraft:pipeline/translucent_terrain_test",
            Map.of(
                ShaderType.VERTEX, Identifier.parse("minecraft:core/terrain"),
                ShaderType.FRAGMENT, Identifier.parse("minecraft:core/terrain")));
        var source1 = dummyShaderSource();
        var failedPending = dummyShaderSource();
        var failedApply = dummyShaderSource();
        var sourceA = dummyShaderSource();
        var sourceB = dummyShaderSource();
        var incompatibleApplied = dummyShaderSource();
        var liveForeign = dummyShaderSource();

        try {
            vetoField.setBoolean(null, false);
            evidence.clear();
            Pipelines.terrain(terrainPipe, TerrainRenderPipelineVariant.TRANSLUCENT);

            // 1. Activate clean source1.
            Pipelines.registerSource(source1, terrainOrigins("vanilla", "vanilla"));
            assertNull(Pipelines.activeSource());
            assertTrue(Pipelines.trusted(terrainPipe, source1));
            Pipelines.activateSource(source1);
            assertEquals(source1, Pipelines.activeSource());
            assertTrue(Pipelines.cleanTerrain());
            assertTrue(Pipelines.terrainVertex());
            assertTrue(Pipelines.terrainShader());
            assertTrue(TerrainGate.allowElision());
            assertTrue(TerrainGate.allowWholeLayerTakeover());

            // 2. Bound pending reload with untrusted shaders MUST reject trust during preparation
            //    while keeping active source1 and session-latched TerrainGate takeover intact.
            var failedState = new PreparableReloadListener.SharedState(null);
            var failedSignal = Pipelines.beginReload(failedState);
            var abandonedDuringCallback = new AtomicBoolean();
            var failedAttempt = Pipelines.startShaderReload(failedState, abandoned -> {
                // Even in the window before abandonSource() runs, orphaned trusted() must not latch TerrainGate.
                assertFalse(Pipelines.trusted(terrainPipe, abandoned));
                assertTrue(TerrainGate.allowElision());
                abandonedDuringCallback.set(true);
                Pipelines.abandonSource(abandoned);
            });
            Pipelines.registerSource(failedPending, terrainOrigins("mod_override", "mod_override"));
            failedAttempt.bindSource(failedPending);
            assertEquals(source1, Pipelines.activeSource());
            assertFalse(Pipelines.trusted(terrainPipe, failedPending));
            assertTrue(TerrainGate.allowElision());
            assertTrue(TerrainGate.allowWholeLayerTakeover());
            assertTrue(Pipelines.cleanTerrain());
            assertTrue(Pipelines.terrainVertex());
            assertTrue(Pipelines.terrainShader());

            // 3. Pending reload fails/abandons -> deferred veto is discarded, active source1 stays intact,
            //    and orphaned trusted(failedPending) returns false WITHOUT latching TerrainGate!
            failedSignal.completeExceptionally(new IllegalStateException("Shader compilation failed"));
            Pipelines.endReload(failedState);
            assertTrue(abandonedDuringCallback.get());
            assertEquals(source1, Pipelines.activeSource());
            assertTrue(Pipelines.cleanTerrain());
            assertTrue(Pipelines.terrainVertex());
            assertTrue(Pipelines.terrainShader());
            assertFalse(Pipelines.trusted(terrainPipe, failedPending));
            assertTrue(TerrainGate.allowElision());
            assertTrue(TerrainGate.allowWholeLayerTakeover());

            // 4. ShaderManager.apply() fails before setCurrentPipelineCache and closes the new PipelineCache:
            //    deferred veto during preparation and removeSource(failedApply) MUST NOT veto or clear source1.
            var failedApplyAttempt = Pipelines.startShaderReload(null, Pipelines::abandonSource);
            Pipelines.registerSource(failedApply, terrainOrigins("vanilla", "mod_override"));
            failedApplyAttempt.bindSource(failedApply);
            assertFalse(Pipelines.trusted(terrainPipe, failedApply));
            assertTrue(TerrainGate.allowElision());
            Pipelines.removeSource(failedApply);
            assertEquals(source1, Pipelines.activeSource());
            assertFalse(Pipelines.trusted(terrainPipe, failedApply));
            assertTrue(TerrainGate.allowElision());
            failedApplyAttempt.fail();
            assertTrue(Pipelines.cleanTerrain());
            assertTrue(Pipelines.terrainVertex());
            assertTrue(Pipelines.terrainShader());
            assertTrue(TerrainGate.allowElision());
            assertTrue(TerrainGate.allowWholeLayerTakeover());

            // 5. Reversed-order overlapping reloads: B finishes loadConfigs() BEFORE A;
            //    A applies first (closing source1), then B applies second (closing sourceA).
            Pipelines.registerSource(sourceB, terrainOrigins("vanilla", "vanilla"));
            Pipelines.registerSource(sourceA, terrainOrigins("vanilla", "custom_frag"));
            assertEquals(source1, Pipelines.activeSource());
            assertTrue(Pipelines.terrainShader());

            // A applies: activateSource(sourceA) BEFORE oldCache.close() -> removeSource(source1).
            Pipelines.activateSource(sourceA);
            Pipelines.removeSource(source1);
            assertEquals(sourceA, Pipelines.activeSource());
            assertTrue(Pipelines.terrainVertex());
            assertFalse(Pipelines.terrainShader());
            assertTrue(Pipelines.trusted(terrainPipe, sourceB));

            // B applies: activateSource(sourceB) BEFORE oldCache.close() -> removeSource(sourceA).
            Pipelines.activateSource(sourceB);
            Pipelines.removeSource(sourceA);
            assertEquals(sourceB, Pipelines.activeSource());
            assertTrue(Pipelines.cleanTerrain());
            assertTrue(Pipelines.terrainVertex());
            assertTrue(Pipelines.terrainShader());
            assertTrue(TerrainGate.allowElision());
            assertTrue(TerrainGate.allowWholeLayerTakeover());

            // 6. Incompatible pending replacement succeeds and activates -> deferred TerrainGate.veto() fires immediately!
            var incompatibleAttempt = Pipelines.startShaderReload(null, Pipelines::abandonSource);
            Pipelines.registerSource(incompatibleApplied, terrainOrigins("vanilla", "mod_override"));
            incompatibleAttempt.bindSource(incompatibleApplied);
            assertFalse(Pipelines.trusted(terrainPipe, incompatibleApplied));
            assertTrue(TerrainGate.allowElision());
            assertTrue(TerrainGate.allowWholeLayerTakeover());
            Pipelines.activateSource(incompatibleApplied);
            Pipelines.removeSource(sourceB);
            assertEquals(incompatibleApplied, Pipelines.activeSource());
            assertFalse(TerrainGate.allowElision());
            assertFalse(TerrainGate.allowWholeLayerTakeover());
            assertTrue(TerrainGate.evidence().contains(terrainPipe.getLocation().toString()));
            assertFalse(Pipelines.terrainShader());

            // 7. Live non-pending foreign source (e.g. independent PipelineBuilder source) still vetoes immediately.
            vetoField.setBoolean(null, false);
            evidence.clear();
            assertTrue(TerrainGate.allowElision());
            assertFalse(Pipelines.trusted(terrainPipe, liveForeign));
            assertFalse(TerrainGate.allowElision());
            assertFalse(TerrainGate.allowWholeLayerTakeover());
            assertTrue(TerrainGate.evidence().contains(terrainPipe.getLocation().toString()));

            // 8. Shutdown closes the active PipelineCache -> clears activeSource and terrain flags cleanly.
            Pipelines.removeSource(incompatibleApplied);
            assertNull(Pipelines.activeSource());
            assertFalse(Pipelines.cleanTerrain());
            assertFalse(Pipelines.terrainVertex());
            assertFalse(Pipelines.terrainShader());
        } finally {
            Pipelines.removeSource(source1);
            Pipelines.removeSource(failedPending);
            Pipelines.removeSource(failedApply);
            Pipelines.removeSource(sourceA);
            Pipelines.removeSource(sourceB);
            Pipelines.removeSource(incompatibleApplied);
            Pipelines.removeSource(liveForeign);
            terrainMap.remove(terrainPipe);
            vetoField.setBoolean(null, prevVeto);
            evidence.clear();
            evidence.addAll(prevEvidence);
        }
    }

    @Test
    void workerAssertionErrorAndGuavaExecutionErrorReachTerminalShaderFailedState() throws Exception {
        var ops = new RecordingLinearOps();
        var rp = new TestRenderPipeline("minecraft:pipeline/entity_cutout");
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});

        try (var prewarmer = new CanvasPrewarmer(1, 8)) {
            var scope = prewarmer.currentScope();
            var assertionPrep = syntheticPreparation("err_assert", false, () -> {
                throw new AssertionError("unexpected spirv opcode");
            });
            var assertionPipe = LucioraPipeline.createForTest(rp, assertionPrep, 400L, 0L, null, ops, prewarmer, scope);

            var guavaErrorPrep = syntheticPreparation("err_guava", false, () -> {
                throw new ExecutionError(new AssertionError("guava cache loader error"));
            });
            var guavaErrorPipe = LucioraPipeline.createForTest(rp, guavaErrorPrep, 401L, 0L, null, ops, prewarmer, scope);

            var healthyPrep = syntheticPreparation("err_healthy_after", false, () -> syntheticArtifact("luciora:glsl/healthy", "healthy_lin", null));
            var healthyPipe = LucioraPipeline.createForTest(rp, healthyPrep, 402L, 0L, null, ops, prewarmer, scope);

            awaitCondition("error and healthy tasks complete", () -> prewarmer.completedCount() == 3L);
            assertEquals(1, prewarmer.drainCompleted(() -> true));
            assertEquals(1, ops.registered.size());
            assertNotEquals(0L, healthyPipe.linear(false));

            assertEquals(0L, assertionPipe.linear(false));
            assertNotNull(assertionPipe.canvasFailure());
            assertTrue(assertionPipe.canvasFailure().contains("unexpected spirv opcode"));

            assertEquals(0L, guavaErrorPipe.linear(false));
            assertNotNull(guavaErrorPipe.canvasFailure());
            assertTrue(guavaErrorPipe.canvasFailure().contains("guava cache loader error"));

            // Verify CanvasPolicy transitions immediately to terminal SHADER_FAILED (never eternal SHADER_COMPILING).
            var color = attachment(GpuFormat.RGBA8_UNORM);
            var depth = attachment(GpuFormat.D32_FLOAT);
            var layout = RenderPassLayout.simple("world", GpuFormat.RGBA8_UNORM, GpuFormat.D32_FLOAT);
            var pass = new RenderPassDescriptor(() -> "world", layout, List.of(color, depth), new RenderPass.RenderArea(0, 0, 1280, 720));
            var projection = new GpuBufferSlice(null, 0, 64);

            for (var failedPipe : List.of(assertionPipe, guavaErrorPipe)) {
                WorldScene.canvasMode(true);
                try (var commands = new CommandTape.Stream(128)) {
                    long passOffset = commands.reserve(8);
                    long drawOffset = commands.reserve(64);
                    var policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
                    policy.begin(pass, passOffset, false);
                    policy.draw(failedPipe, drawOffset, -1L, false, false);
                    policy.finish(commands.contents());
                    assertFalse(WorldScene.linearFrame());
                    assertEquals(CanvasVetoReason.SHADER_FAILED, WorldScene.canvasVetoReason());
                }
            }

            assertionPipe.close();
            guavaErrorPipe.close();
            healthyPipe.close();
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void midWorldSubmitAttributesExplicitReadbackStagingGrowthAndExternalFlush() throws Exception {
        CommandTape.resetMidWorldSubmitStats();
        var logs = new ArrayList<String>();
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> logs.add(message));
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var projection = new GpuBufferSlice(null, 0, 64);
        var seed = new CommandTape.WorldContinuation(
            5L, 2 | 256 | 512, 1000L, 300L, new byte[368], null, new byte[0],
            new long[0], new NativeBuffer[0], new NativeTexture[0], null, 0);

        try {
            // 1. Explicit readback during Phase.WORLD -> EXPLICIT_READBACK (highest priority even with staging growth).
            WorldScene.canvasMode(true);
            try (var tape = new CommandTape(null, null)) {
                tape.phase(1);
                tape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                tape.continueWorld(seed);
                uploadStream(tape).reserve(CommandTape.Storage.INITIAL_UPLOADS + 1024L);
                tape.markReadback("textureToBuffer");
                try (var fence = tape.createFence()) {
                    assertNotNull(fence);
                    var cont = tape.prepareMidWorldSubmit();
                    assertNotNull(cont);
                    var record = tape.lastMidWorldSubmit();
                    assertNotNull(record);
                    assertEquals(MidWorldSubmitTrigger.EXPLICIT_READBACK, record.trigger());
                    assertTrue(record.readback());
                    assertTrue(record.fence());
                    assertTrue(record.canvasActive());
                    assertTrue(record.summary().contains("trigger=EXPLICIT_READBACK"));
                    assertTrue(record.summary().contains("detail=textureToBuffer"));
                    assertEquals(CanvasVetoReason.MID_WORLD_SUBMIT, WorldScene.canvasVetoReason());
                    assertTrue(WorldScene.canvasStatus().contains("trigger=EXPLICIT_READBACK"));
                }
            }

            // 2. Untagged external submit after >64 KiB upload growth MUST stay EXTERNAL_FLUSH (never misattributed as BUFFER_STAGING_GROWTH),
            //    while preserving uploadGrowthCount and uploadBytes as supporting telemetry.
            WorldScene.canvasMode(true);
            try (var tape = new CommandTape(null, null)) {
                tape.phase(1);
                tape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                tape.continueWorld(seed);
                uploadStream(tape).reserve(CommandTape.Storage.INITIAL_UPLOADS + 4096L);
                var cont = tape.prepareMidWorldSubmit();
                assertNotNull(cont);
                var record = tape.lastMidWorldSubmit();
                assertNotNull(record);
                assertEquals(MidWorldSubmitTrigger.EXTERNAL_FLUSH, record.trigger());
                assertFalse(record.readback());
                assertTrue(record.uploadGrowthCount() >= 1);
                assertTrue(record.uploadBytes() > CommandTape.Storage.INITIAL_UPLOADS);
                assertEquals(CanvasVetoReason.MID_WORLD_SUBMIT, WorldScene.canvasVetoReason());
                assertTrue(WorldScene.canvasStatus().contains("trigger=EXTERNAL_FLUSH"));
                assertTrue(WorldScene.canvasStatus().contains("uploadGrowth=" + record.uploadGrowthCount()));
            }

            // 3. Explicit internal staging flush provenance without readback -> BUFFER_STAGING_GROWTH with growth telemetry.
            WorldScene.canvasMode(true);
            try (var tape = new CommandTape(null, null)) {
                tape.phase(1);
                tape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                tape.continueWorld(seed);
                uploadStream(tape).reserve(CommandTape.Storage.INITIAL_UPLOADS + 2048L);
                tape.tagPendingMidWorldSubmit(MidWorldSubmitTrigger.BUFFER_STAGING_GROWTH, "internal staging flush");
                var cont = tape.prepareMidWorldSubmit();
                assertNotNull(cont);
                var record = tape.lastMidWorldSubmit();
                assertNotNull(record);
                assertEquals(MidWorldSubmitTrigger.BUFFER_STAGING_GROWTH, record.trigger());
                assertFalse(record.readback());
                assertTrue(record.uploadGrowthCount() >= 1);
                assertTrue(record.uploadBytes() > CommandTape.Storage.INITIAL_UPLOADS);
                assertEquals(CanvasVetoReason.MID_WORLD_SUBMIT, WorldScene.canvasVetoReason());
                assertTrue(WorldScene.canvasStatus().contains("trigger=BUFFER_STAGING_GROWTH"));
                assertTrue(WorldScene.canvasStatus().contains("detail=internal staging flush"));
            }

            // 4. PRE_WORLD upload growth followed by clean Phase.WORLD external submit -> EXTERNAL_FLUSH with 0 world upload bytes.
            WorldScene.canvasMode(true);
            try (var tape = new CommandTape(null, null)) {
                tape.phase(0);
                uploadStream(tape).reserve(CommandTape.Storage.INITIAL_UPLOADS + 8192L);
                tape.phase(1);
                tape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                tape.continueWorld(seed);
                var cont = tape.prepareMidWorldSubmit();
                assertNotNull(cont);
                var record = tape.lastMidWorldSubmit();
                assertNotNull(record);
                assertEquals(MidWorldSubmitTrigger.EXTERNAL_FLUSH, record.trigger());
                assertEquals(0, record.uploadGrowthCount());
                assertEquals(0L, record.uploadBytes());
                assertEquals(CanvasVetoReason.MID_WORLD_SUBMIT, WorldScene.canvasVetoReason());
                assertTrue(WorldScene.canvasStatus().contains("trigger=EXTERNAL_FLUSH"));
            }

            var stats = CommandTape.midWorldSubmitStats();
            assertEquals(1L, stats.explicitReadback());
            assertEquals(1L, stats.bufferStagingGrowth());
            assertEquals(2L, stats.externalFlush());
            assertEquals(4L, stats.totalMidWorldSubmits());
            assertEquals(0L, stats.deferredStagingFlushes());
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
            CommandTape.resetMidWorldSubmitStats();
        }
    }

    @Test
    void inlineWriteToMapReadBufferMarksReadbackAndBlocksStagingDeferral() throws Exception {
        CommandTape.resetMidWorldSubmitStats();
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var projection = new GpuBufferSlice(null, 0, 64);
        var seed = new CommandTape.WorldContinuation(
            17L, 2 | 256 | 512, 1000L, 300L, new byte[368], null, new byte[0],
            new long[0], new NativeBuffer[0], new NativeTexture[0], null, 0);

        try {
            WorldScene.canvasMode(true);
            try (var tape = new CommandTape(null, null)) {
                tape.phase(1);
                tape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                tape.continueWorld(seed);

                // Regular COPY_DST inline write does not block deferral.
                tape.recordWriteBuffer(77L, GpuBuffer.USAGE_COPY_DST, 0L, MemorySegment.ofArray(new byte[] {1, 2, 3, 4}));
                assertTrue(tape.canDeferStagingFlush());

                // Inline write targeting USAGE_MAP_READ routes through native FrameReadbacks::AddInline -> MUST NOT defer!
                long writeOffset = commandStream(tape).position();
                tape.recordWriteBuffer(88L, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 16L, MemorySegment.ofArray(new byte[] {5, 6, 7, 8}));
                MemorySegment bytes = commandContents(tape);
                assertEquals(8, bytes.get(JAVA_INT, writeOffset));
                assertEquals(40, bytes.get(JAVA_INT, writeOffset + 4L));
                assertEquals(88L, bytes.get(JAVA_LONG, writeOffset + 8L));
                assertEquals(16L, bytes.get(JAVA_LONG, writeOffset + 16L));
                assertEquals(4L, bytes.get(JAVA_LONG, writeOffset + 24L));

                assertFalse(tape.canDeferStagingFlush());
                assertFalse(tape.tryDeferStagingFlush("inline readback conflict"));

                // Even if tagged BUFFER_STAGING_GROWTH, pending MAP_READ write escalates to EXPLICIT_READBACK.
                tape.tagPendingMidWorldSubmit(MidWorldSubmitTrigger.BUFFER_STAGING_GROWTH, null);
                var cont = tape.prepareMidWorldSubmit();
                assertNotNull(cont);
                var record = tape.lastMidWorldSubmit();
                assertNotNull(record);
                assertEquals(MidWorldSubmitTrigger.EXPLICIT_READBACK, record.trigger());
                assertTrue(record.readback());
                assertEquals("writeBuffer(MAP_READ)", record.detail());
                assertTrue(record.summary().contains("detail=writeBuffer(MAP_READ)"));
            }
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
            CommandTape.resetMidWorldSubmitStats();
        }
    }

    @Test
    void textureToBufferDistinguishesGpuOnlyCopyFromHostMapReadAndPreservesMainHazard() throws Exception {
        CommandTape.resetMidWorldSubmitStats();
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var otherTexture = attachment(GpuFormat.RGBA8_UNORM);
        var layout = RenderPassLayout.simple("world", GpuFormat.RGBA8_UNORM, GpuFormat.D32_FLOAT);
        var pass = new RenderPassDescriptor(() -> "world", layout, List.of(color, depth), new RenderPass.RenderArea(0, 0, 1280, 720));
        var projection = new GpuBufferSlice(null, 0, 64);
        var seed = new CommandTape.WorldContinuation(
            19L, 2 | 256 | 512, 1000L, 300L, new byte[368], null, new byte[0],
            new long[0], new NativeBuffer[0], new NativeTexture[0], null, 0);

        try {
            // 1. GPU-only COPY_DST destination (no USAGE_MAP_READ) on a non-main texture is NOT a host readback:
            //    deferral stays eligible and an external submit stays EXTERNAL_FLUSH without inflating readback metrics.
            WorldScene.canvasMode(true);
            try (var tape = new CommandTape(null, null)) {
                tape.phase(1);
                tape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                tape.continueWorld(seed);
                long copyOffset = commandStream(tape).position();
                tape.recordTextureBufferTransfer(
                    false, 500L, 0, 0, 0, 0, 64, 64, 600L, GpuBuffer.USAGE_COPY_DST, 16L, 256, otherTexture.textureView().texture());

                MemorySegment bytes = commandContents(tape);
                assertEquals(11, bytes.get(JAVA_INT, copyOffset));
                assertEquals(64, bytes.get(JAVA_INT, copyOffset + 4L));
                assertEquals(500L, bytes.get(JAVA_LONG, copyOffset + 8L));
                assertEquals(600L, bytes.get(JAVA_LONG, copyOffset + 40L));
                assertEquals(16L, bytes.get(JAVA_LONG, copyOffset + 48L));
                assertEquals(256L, bytes.get(JAVA_LONG, copyOffset + 56L));

                assertTrue(tape.canDeferStagingFlush());
                var cont = tape.prepareMidWorldSubmit();
                assertNotNull(cont);
                var record = tape.lastMidWorldSubmit();
                assertNotNull(record);
                assertEquals(MidWorldSubmitTrigger.EXTERNAL_FLUSH, record.trigger());
                assertFalse(record.readback());
            }

            // 2. Host-readable USAGE_MAP_READ destination IS a readback: blocks deferral and classifies EXPLICIT_READBACK.
            WorldScene.canvasMode(true);
            try (var tape = new CommandTape(null, null)) {
                tape.phase(1);
                tape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                tape.continueWorld(seed);
                tape.recordTextureBufferTransfer(
                    false, 501L, 0, 0, 0, 0, 64, 64, 601L, GpuBuffer.USAGE_COPY_DST | GpuBuffer.USAGE_MAP_READ, 0L, 256, otherTexture.textureView().texture());
                assertFalse(tape.canDeferStagingFlush());
                assertFalse(tape.tryDeferStagingFlush("readback transfer"));
                var cont = tape.prepareMidWorldSubmit();
                assertNotNull(cont);
                var record = tape.lastMidWorldSubmit();
                assertNotNull(record);
                assertEquals(MidWorldSubmitTrigger.EXPLICIT_READBACK, record.trigger());
                assertTrue(record.readback());
                assertEquals("textureToBuffer(MAP_READ)", record.detail());
            }

            // 3. GPU-only transfer reading the MAIN color texture STILL triggers independent MAIN_TEXTURE_HAZARD veto
            //    while keeping readback status false.
            WorldScene.canvasMode(true);
            try (var tape = new CommandTape(null, null)) {
                tape.phase(1);
                tape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                tape.continueWorld(seed);
                beginSyntheticRasterPass(tape, pass, 0x1001L, 0x1002L);
                tape.endRaster();
                tape.recordTextureBufferTransfer(
                    false, 0x1001L, 0, 0, 0, 0, 64, 64, 602L, GpuBuffer.USAGE_COPY_DST, 0L, 256, color.textureView().texture());
                assertTrue(tape.canDeferStagingFlush());
                tape.phase(2);
                assertFalse(WorldScene.linearFrame());
                assertEquals(CanvasVetoReason.MAIN_TEXTURE_HAZARD, WorldScene.canvasVetoReason());
                assertTrue(WorldScene.canvasStatus().contains("main readback or transfer"));
            }

            // 4. Buffer-to-texture upload targeting the MAIN color texture also triggers MAIN_TEXTURE_HAZARD
            //    through the single consolidated recordTextureBufferTransfer() hazard path without marking readback.
            WorldScene.canvasMode(true);
            try (var tape = new CommandTape(null, null)) {
                tape.phase(1);
                tape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                tape.continueWorld(seed);
                beginSyntheticRasterPass(tape, pass, 0x1001L, 0x1002L);
                tape.endRaster();
                tape.recordTextureBufferTransfer(
                    true, 0x1001L, 0, 0, 0, 0, 64, 64, 603L, GpuBuffer.USAGE_COPY_SRC, 0L, 256, color.textureView().texture());
                assertTrue(tape.canDeferStagingFlush());
                tape.phase(2);
                assertFalse(WorldScene.linearFrame());
                assertEquals(CanvasVetoReason.MAIN_TEXTURE_HAZARD, WorldScene.canvasVetoReason());
                assertTrue(WorldScene.canvasStatus().contains("main readback or transfer"));
            }

            var stats = CommandTape.midWorldSubmitStats();
            assertEquals(1L, stats.externalFlush());
            assertEquals(1L, stats.explicitReadback());
            assertEquals(0L, stats.bufferStagingGrowth());
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
            CommandTape.resetMidWorldSubmitStats();
        }
    }

    @Test
    void avoidableInternalStagingFlushDefersSafelyAndExecutesOnceAtBoundaryWithValidCommandStream() throws Exception {
        CommandTape.resetMidWorldSubmitStats();
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var layout = RenderPassLayout.simple("world", GpuFormat.RGBA8_UNORM, GpuFormat.D32_FLOAT);
        var pass = new RenderPassDescriptor(() -> "world", layout, List.of(color, depth), new RenderPass.RenderArea(0, 0, 1280, 720));
        var projection = new GpuBufferSlice(null, 0, 64);
        var seed = new CommandTape.WorldContinuation(
            11L, 2 | 256 | 512, 1000L, 300L, new byte[368], null, new byte[0],
            new long[0], new NativeBuffer[0], new NativeTexture[0], null, 0);

        final class HarnessEncoder implements AutoCloseable {
            CommandTape activeTape = new CommandTape(null, null);
            int encodedPhase;
            final List<CommandTape> submittedTapes = new ArrayList<>();
            final List<CommandTape.WorldContinuation> continuations = new ArrayList<>();
            int drainCount;
            final SubmitGovernance governance = new SubmitGovernance(
                () -> activeTape,
                () -> isRasterOpen(activeTape),
                this::recordPhase,
                this::submitThroughEncoder,
                () -> drainCount++
            );

            void recordPhase(int next) {
                if (encodedPhase != next) {
                    activeTape.phase(next);
                    encodedPhase = next;
                }
            }

            void submitThroughEncoder() {
                governance.onEncoderSubmit(() -> {
                    var submitting = activeTape;
                    var cont = encodedPhase == 1 ? submitting.prepareMidWorldSubmit() : null;
                    submittedTapes.add(submitting);
                    continuations.add(cont);
                    var next = new CommandTape(null, null);
                    if (encodedPhase != 0) {
                        next.phase(encodedPhase);
                    }
                    if (encodedPhase == 1 && cont != null) {
                        next.continueWorld(cont);
                    }
                    activeTape = next;
                });
            }

            @Override
            public void close() {
                for (var tape : submittedTapes) {
                    tape.close();
                }
                if (activeTape != null) {
                    activeTape.close();
                }
            }
        }

        try {
            // 1. Safe internal staging flush during Phase.WORLD rejects deferral while a raster pass is open,
            //    defers once EndPass closes the pass, and executes EXACTLY ONCE at POST_WORLD with a structurally
            //    complete opcode sequence: Phase(1) -> Scene -> BeginCanvas -> EndPass -> Phase(2).
            WorldScene.canvasMode(true);
            try (var harness = new HarnessEncoder()) {
                harness.governance.phase(Phase.WORLD);
                var worldTape = harness.activeTape;
                worldTape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                worldTape.continueWorld(seed);
                long passOffset = beginSyntheticRasterPass(worldTape, pass, 0x1001L, 0x1002L);
                assertTrue(passOffset > 16L);
                uploadStream(worldTape).reserve(CommandTape.Storage.INITIAL_UPLOADS + 4096L);

                // Open raster pass MUST reject staging deferral and fail-fast on SubmitGovernance flush request.
                assertTrue(isRasterOpen(worldTape));
                assertFalse(worldTape.canDeferStagingFlush());
                assertFalse(worldTape.tryDeferStagingFlush("while raster pass open"));
                assertThrows(IllegalStateException.class, () -> harness.governance.requestInternalStagingFlush("while raster pass open"));

                // Closing the pass emits EndPass(13) and restores deferral eligibility.
                long endPassOffset = commandStream(worldTape).position();
                worldTape.endRaster();
                assertFalse(isRasterOpen(worldTape));

                assertTrue(worldTape.canDeferStagingFlush());
                assertTrue(harness.governance.requestInternalStagingFlush("staging arena growth"));
                assertTrue(harness.governance.requestInternalStagingFlush("second staging hint"));
                assertTrue(harness.governance.hasDeferredStagingFlush());
                assertEquals(0, harness.submittedTapes.size());
                assertEquals(2, worldTape.deferredStagingFlushCount());
                assertEquals("second staging hint", worldTape.lastDeferredStagingDetail());
                assertNull(worldTape.lastMidWorldSubmit());

                long postWorldOffset = commandStream(worldTape).position();
                // Reaching POST_WORLD finishes 0A linear canvas and executes the deferred submit exactly once.
                harness.governance.phase(Phase.POST_WORLD);
                assertFalse(harness.governance.hasDeferredStagingFlush());
                assertEquals(1, harness.submittedTapes.size());
                assertEquals(worldTape, harness.submittedTapes.getFirst());
                assertNull(harness.continuations.getFirst());
                assertNull(worldTape.lastMidWorldSubmit());
                assertTrue(WorldScene.linearFrame());
                assertEquals(CanvasVetoReason.NONE, WorldScene.canvasVetoReason());

                // Repeated POST_WORLD call must NOT trigger a duplicate submit.
                harness.governance.phase(Phase.POST_WORLD);
                assertEquals(1, harness.submittedTapes.size());

                // Walk the COMPLETE command stream verifying exact framing: Phase(1) -> Scene -> BeginCanvas -> EndPass -> Phase(2).
                MemorySegment bytes = commandContents(worldTape);
                long cursor = 0L;
                // Record 0: Phase(1)
                assertEquals(25, bytes.get(JAVA_INT, cursor));
                int phase1Size = bytes.get(JAVA_INT, cursor + 4L);
                assertEquals(16, phase1Size);
                assertEquals(1, bytes.get(JAVA_INT, cursor + 8L));
                cursor += phase1Size;

                // Record 1: Scene
                assertEquals(16L, cursor);
                assertEquals(26, bytes.get(JAVA_INT, cursor));
                int sceneSize = bytes.get(JAVA_INT, cursor + 4L);
                assertEquals(0, sceneSize % 8);
                assertEquals(11L, bytes.get(JAVA_LONG, cursor + 8L));
                assertEquals(2 | 256 | 512, bytes.get(JAVA_INT, cursor + 16L));
                cursor += sceneSize;

                // Record 2: BeginCanvas (patched from BeginPass 12 -> 28) with valid non-zero renderArea and distinct attachments
                assertEquals(passOffset, cursor);
                assertEquals(28, bytes.get(JAVA_INT, cursor));
                int canvasPassSize = bytes.get(JAVA_INT, cursor + 4L);
                assertEquals(112, canvasPassSize);
                assertEquals(1, bytes.get(JAVA_INT, cursor + 8L));
                assertEquals(1, bytes.get(JAVA_INT, cursor + 12L));
                assertEquals(0, bytes.get(JAVA_INT, cursor + 16L));
                assertEquals(0, bytes.get(JAVA_INT, cursor + 20L));
                assertEquals(1280, bytes.get(JAVA_INT, cursor + 24L));
                assertEquals(720, bytes.get(JAVA_INT, cursor + 28L));
                assertEquals(0x1001L, bytes.get(JAVA_LONG, cursor + 32L));
                assertEquals(0, bytes.get(JAVA_INT, cursor + 40L));
                assertEquals(0, bytes.get(JAVA_INT, cursor + 44L));
                assertEquals(0, bytes.get(JAVA_INT, cursor + 48L));
                assertEquals(0x1002L, bytes.get(JAVA_LONG, cursor + 72L));
                assertEquals(0, bytes.get(JAVA_INT, cursor + 80L));
                assertEquals(0, bytes.get(JAVA_INT, cursor + 84L));
                assertEquals(0, bytes.get(JAVA_INT, cursor + 88L));
                cursor += canvasPassSize;

                // Record 3: EndPass (opcode 13, 8 bytes)
                assertEquals(endPassOffset, cursor);
                assertEquals(13, bytes.get(JAVA_INT, cursor));
                int endPassSize = bytes.get(JAVA_INT, cursor + 4L);
                assertEquals(8, endPassSize);
                cursor += endPassSize;

                // Record 4: Phase(2)
                assertEquals(postWorldOffset, cursor);
                assertEquals(25, bytes.get(JAVA_INT, cursor));
                int phase2Size = bytes.get(JAVA_INT, cursor + 4L);
                assertEquals(16, phase2Size);
                assertEquals(2, bytes.get(JAVA_INT, cursor + 8L));
                cursor += phase2Size;

                assertEquals(bytes.byteSize(), cursor);
            }

            // 2. External encoder.submit() during Phase.WORLD executes immediately, clears pending deferred flag,
            //    attributes EXTERNAL_FLUSH (even with >64 KiB upload growth), and hands off continuation cleanly.
            WorldScene.canvasMode(true);
            try (var harness = new HarnessEncoder()) {
                harness.governance.phase(Phase.WORLD);
                var worldTape = harness.activeTape;
                worldTape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                worldTape.continueWorld(seed);
                uploadStream(worldTape).reserve(CommandTape.Storage.INITIAL_UPLOADS + 4096L);
                assertTrue(harness.governance.requestInternalStagingFlush("deferred before external"));
                assertTrue(harness.governance.hasDeferredStagingFlush());

                // External caller submits immediately via encoder.submit().
                harness.submitThroughEncoder();
                assertFalse(harness.governance.hasDeferredStagingFlush());
                assertEquals(1, harness.submittedTapes.size());
                assertNotNull(harness.continuations.getFirst());
                assertEquals(MidWorldSubmitTrigger.EXTERNAL_FLUSH, worldTape.lastMidWorldSubmit().trigger());
                assertTrue(worldTape.lastMidWorldSubmit().uploadGrowthCount() >= 1);
                assertEquals((2 | 256 | 512) & ~512, commandContents(worldTape).get(JAVA_INT, 16L + 16L));
                assertEquals(2 | 256 | 512, harness.continuations.getFirst().options);
                assertEquals(CanvasVetoReason.MID_WORLD_SUBMIT, WorldScene.canvasVetoReason());

                // Later POST_WORLD must NOT fire a stale deferred submit.
                harness.governance.phase(Phase.POST_WORLD);
                assertEquals(1, harness.submittedTapes.size());
            }

            // 3. Explicit config sync flush executes immediately with EXTERNAL_FLUSH provenance and detail.
            WorldScene.canvasMode(true);
            try (var harness = new HarnessEncoder()) {
                harness.governance.phase(Phase.WORLD);
                var worldTape = harness.activeTape;
                worldTape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                worldTape.continueWorld(seed);
                harness.governance.submitExternalFlush("pipeline config reload");
                assertEquals(1, harness.submittedTapes.size());
                assertEquals(MidWorldSubmitTrigger.EXTERNAL_FLUSH, worldTape.lastMidWorldSubmit().trigger());
                assertEquals("pipeline config reload", worldTape.lastMidWorldSubmit().detail());
            }

            // 4. Fence present -> MUST NOT defer; requestInternalStagingFlush submits immediately with BUFFER_STAGING_GROWTH
            //    and atomic continuation handoff.
            WorldScene.canvasMode(true);
            try (var harness = new HarnessEncoder()) {
                harness.governance.phase(Phase.WORLD);
                var worldTape = harness.activeTape;
                worldTape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                worldTape.continueWorld(seed);
                try (var fence = worldTape.createFence()) {
                    assertNotNull(fence);
                    assertFalse(worldTape.canDeferStagingFlush());
                    assertFalse(harness.governance.requestInternalStagingFlush("fenced staging"));
                    assertFalse(harness.governance.hasDeferredStagingFlush());
                    assertEquals(1, harness.submittedTapes.size());
                    var cont = harness.continuations.getFirst();
                    assertNotNull(cont);
                    assertEquals(MidWorldSubmitTrigger.BUFFER_STAGING_GROWTH, worldTape.lastMidWorldSubmit().trigger());
                    assertEquals("fenced staging", worldTape.lastMidWorldSubmit().detail());
                    assertEquals((2 | 256 | 512) & ~512, commandContents(worldTape).get(JAVA_INT, 16L + 16L));
                    assertEquals(2 | 256 | 512, cont.options);
                    assertEquals(CanvasVetoReason.MID_WORLD_SUBMIT, WorldScene.canvasVetoReason());
                }
            }

            // 5. Readback present -> MUST NOT defer and EXPLICIT_READBACK takes priority over staging tag.
            WorldScene.canvasMode(true);
            try (var harness = new HarnessEncoder()) {
                harness.governance.phase(Phase.WORLD);
                var worldTape = harness.activeTape;
                worldTape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                worldTape.continueWorld(seed);
                worldTape.markReadback("copyBuffer(MAP_READ)");
                assertFalse(worldTape.canDeferStagingFlush());
                assertFalse(harness.governance.requestInternalStagingFlush("readback conflict"));
                assertEquals(1, harness.submittedTapes.size());
                assertNotNull(harness.continuations.getFirst());
                assertEquals(MidWorldSubmitTrigger.EXPLICIT_READBACK, worldTape.lastMidWorldSubmit().trigger());
            }

            // 6. Completion callback present -> MUST NOT defer.
            try (var tape = new CommandTape(null, null)) {
                tape.phase(1);
                tape.onCompleted(() -> {});
                assertFalse(tape.canDeferStagingFlush());
            }

            // 7. Upload bytes over MAX_DEFERRED_STAGING_UPLOAD_BYTES -> MUST NOT defer.
            try (var tape = new CommandTape(null, null)) {
                tape.phase(1);
                uploadStream(tape).reserve(CommandTape.MAX_DEFERRED_STAGING_UPLOAD_BYTES + 1L);
                assertFalse(tape.canDeferStagingFlush());
            }

            var stats = CommandTape.midWorldSubmitStats();
            assertEquals(3L, stats.deferredStagingFlushes());
            assertEquals(1L, stats.bufferStagingGrowth());
            assertEquals(1L, stats.explicitReadback());
            assertEquals(2L, stats.externalFlush());
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
            CommandTape.resetMidWorldSubmitStats();
        }
    }
}
