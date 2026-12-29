package dev.luciora.client.renderpearl;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.vertex.VertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.DepthStencilState;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.bridge.Capabilities;
import dev.luciora.client.LucioraClientMod;
import dev.luciora.client.WorldScene;
import dev.luciora.client.renderpearl.CanvasPolicy.CanvasVetoReason;
import dev.luciora.diagnostics.LucioraDiagnostics;
import it.unimi.dsi.fastutil.longs.LongArrayList;

import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.EnumSet;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.logging.Handler;
import java.util.logging.LogRecord;

import net.minecraft.client.renderer.ShaderDefines;
import net.minecraft.resources.Identifier;
import org.apache.logging.log4j.LogManager;
import org.apache.logging.log4j.core.LogEvent;
import org.apache.logging.log4j.core.appender.AbstractAppender;
import org.apache.logging.log4j.core.config.Configurator;
import org.apache.logging.log4j.core.config.Property;
import org.joml.Vector4f;
import org.junit.jupiter.api.Test;

final class CanvasPolicyTest {
    private static final class TestRenderPipeline extends RenderPipeline {
        TestRenderPipeline(String name, ColorTargetState... colors) {
            super(
                Identifier.parse(name),
                Map.of(ShaderType.VERTEX, Identifier.parse("minecraft:core/test")),
                ShaderDefines.EMPTY,
                List.of(),
                colors,
                DepthStencilState.DEFAULT,
                PolygonMode.FILL,
                true,
                new VertexFormat[0],
                PrimitiveTopology.TRIANGLES,
                0);
        }
    }

    private static final class FakePipeline implements CanvasPolicy.PipelineHandle {
        private final String location;
        private final CanvasVetoReason wrapVeto;
        private final long linearHandle;
        private final String failure;
        private final AtomicInteger linearCalls = new AtomicInteger();

        FakePipeline(String location, CanvasVetoReason wrapVeto, long linearHandle, String failure) {
            this.location = location;
            this.wrapVeto = wrapVeto;
            this.linearHandle = linearHandle;
            this.failure = failure;
        }

        @Override
        public String pipelineLocation() {
            return location;
        }

        @Override
        public CanvasVetoReason wrapVeto() {
            return wrapVeto;
        }

        @Override
        public long linear(boolean instanced) {
            linearCalls.incrementAndGet();
            return linearHandle;
        }

        @Override
        public String canvasFailure() {
            return failure;
        }

        int linearCalls() {
            return linearCalls.get();
        }
    }

    private record LogEntry(boolean warning, String message, Throwable cause) {}

    private record Slf4jLogEntry(org.apache.logging.log4j.Level level, String message, Throwable cause) {}

    private static RenderPassDescriptor.Attachment attachment(GpuFormat format) {
        return attachment(format, true, true, null);
    }

    private static RenderPassDescriptor.Attachment attachment(GpuFormat format, boolean load, boolean store, RenderPassDescriptor.Attachment.ClearValue clearValue) {
        var view = (GpuTextureView) Proxy.newProxyInstance(CanvasPolicyTest.class.getClassLoader(), new Class<?>[]{GpuTextureView.class, GpuTexture.class}, (proxy, method, args) -> switch (method.getName()) {
            case "texture" -> proxy;
            case "getFormat" -> format;
            case "getMipLevels" -> 1;
            case "baseMipLevel" -> 0;
            default -> throw new AssertionError(method);
        });
        return new RenderPassDescriptor.Attachment(view, load, store, clearValue);
    }

    private static RenderPassDescriptor worldPass(RenderPassDescriptor.Attachment color, RenderPassDescriptor.Attachment depth) {
        var layout = RenderPassLayout.simple("world", color.textureView().texture().getFormat(), depth.textureView().texture().getFormat());
        return new RenderPassDescriptor(() -> "world", layout, List.of(color, depth), null);
    }

    @Test
    void discardedDrawCannotRedirectReusedCommandBytes() {
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var pass = worldPass(color, depth);
        var projection = new GpuBufferSlice(null, 0, 64);
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});
        try (var commands = new CommandTape.Stream(64)) {
            var canvas = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            canvas.jitter(42, new float[16]);
            canvas.begin(pass, commands.reserve(8), false);
            long checkpoint = commands.position();
            canvas.uniform(projection, commands.reserve(16));
            canvas.discardDrawGroup();
            commands.truncate(checkpoint);
            commands.append(16).fill((byte) 0x5A);
            canvas.begin(pass, commands.reserve(8), false);
            var original = commands.contents().toArray(JAVA_LONG);
            canvas.finish(commands.contents());
            assertArrayEquals(original, commands.contents().toArray(JAVA_LONG));
            assertFalse(WorldScene.linearFrame());
            assertEquals(CanvasVetoReason.DISCARDED_DRAW_GROUP, WorldScene.canvasVetoReason());

            var next = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            next.jitter(42, new float[16]);
            next.begin(pass, 0, false);
            next.uniform(projection, checkpoint);
            next.finish(commands.contents());
            assertEquals(28, commands.contents().get(JAVA_INT, 0));
            assertEquals(42, commands.contents().get(JAVA_LONG, checkpoint));
            assertTrue(WorldScene.linearFrame());
            assertEquals(CanvasVetoReason.NONE, WorldScene.canvasVetoReason());
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void translatesClipCoordinatesAndPreservesOriginalProjection() {
        float[] matrices = new float[48];
        matrices[11] = -1;
        matrices[15] = 1;
        matrices[8] = 0.25F;
        var shifted = CanvasPolicy.shift(matrices, 0.125F, -0.25F);
        assertEquals(16, shifted.length);
        assertEquals(0.125F, shifted[8]);
        assertEquals(0.25F, shifted[9]);
        assertEquals(0.125F, shifted[12]);
        assertEquals(-0.25F, shifted[13]);
        assertEquals(0.25F, matrices[8]);
        assertEquals(0, matrices[9]);
    }

    @Test
    void excludesDestinationDependentNonlinearBlends() {
        assertTrue(CanvasPolicy.blend(null));
        assertTrue(CanvasPolicy.blend(BlendFunction.ADDITIVE));
        assertTrue(CanvasPolicy.blend(BlendFunction.TRANSLUCENT));
        assertFalse(CanvasPolicy.blend(BlendFunction.INVERT));
    }

    @Test
    void patchesExplicitCapabilityOffsetNotMagicDrawOffset() {
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var pass = worldPass(color, depth);
        var projection = new GpuBufferSlice(null, 0, 64);
        boolean previousManaged = WorldScene.MANAGED;
        try (var commands = new CommandTape.Stream(256)) {
            long passOffset = commands.reserve(8);
            long markOffset = commands.reserve(64);
            long capOffset = markOffset + 24;
            long drawOffset = commands.reserve(64);
            commands.contents().set(JAVA_INT, capOffset, Capabilities.DRAW_PASSTHROUGH);
            commands.contents().set(JAVA_INT, drawOffset - 8, 0x12345678);
            var canvas = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            canvas.begin(pass, passOffset, false);
            var field = CanvasPolicy.class.getDeclaredField("draws");
            var capField = CanvasPolicy.class.getDeclaredField("capOffsets");
            var descField = CanvasPolicy.class.getDeclaredField("descriptors");
            var handleField = CanvasPolicy.class.getDeclaredField("handles");
            field.setAccessible(true);
            capField.setAccessible(true);
            descField.setAccessible(true);
            handleField.setAccessible(true);
            ((LongArrayList) field.get(canvas)).add(drawOffset);
            ((LongArrayList) capField.get(canvas)).add(capOffset);
            ((LongArrayList) descField.get(canvas)).add(-1L);
            ((LongArrayList) handleField.get(canvas)).add(99L);
            canvas.applyPatches(commands.contents());
            assertEquals(99L, commands.contents().get(JAVA_LONG, drawOffset + 8));
            assertEquals(0x12345678, commands.contents().get(JAVA_INT, drawOffset - 8));
            if (previousManaged) {
                assertEquals(Capabilities.SAFE_CANVAS_WRAP, commands.contents().get(JAVA_INT, capOffset));
            }
        } catch (ReflectiveOperationException e) {
            throw new AssertionError(e);
        } finally {
            WorldScene.canvasMode(false);
        }
    }

    @Test
    void diagnosticsSinkRoutesMessagesAndFallsBackWhenUnregistered() {
        var entries = new ArrayList<LogEntry>();
        LucioraDiagnostics.Sink capture = (warning, message, cause) -> entries.add(new LogEntry(warning, message, cause));
        var previous = LucioraDiagnostics.register(capture);
        var julLogger = java.util.logging.Logger.getLogger("Luciora");
        boolean previousUseParent = julLogger.getUseParentHandlers();
        var previousJulLevel = julLogger.getLevel();
        var julRecords = new ArrayList<LogRecord>();
        var julHandler = new Handler() {
            @Override
            public void publish(LogRecord record) {
                julRecords.add(record);
            }

            @Override
            public void flush() {}

            @Override
            public void close() {}
        };
        var log4jLogger = (org.apache.logging.log4j.core.Logger) LogManager.getLogger("Luciora");
        boolean previousAdditive = log4jLogger.isAdditive();
        var previousLog4jLevel = log4jLogger.getLevel();
        var slf4jRecords = new ArrayList<Slf4jLogEntry>();
        var log4jAppender = new AbstractAppender("CanvasPolicyTestCapture", null, null, false, Property.EMPTY_ARRAY) {
            @Override
            public void append(LogEvent event) {
                slf4jRecords.add(new Slf4jLogEntry(
                    event.getLevel(),
                    event.getMessage().getFormattedMessage(),
                    event.getThrown()));
            }
        };
        log4jAppender.start();
        try {
            assertSame(capture, LucioraDiagnostics.sink());
            var failure = new IllegalStateException("synthetic failure");
            LucioraDiagnostics.info("canvas ready");
            LucioraDiagnostics.warn("minor warning");
            LucioraDiagnostics.warn("major warning", failure);
            assertEquals(3, entries.size());
            assertEquals(new LogEntry(false, "canvas ready", null), entries.get(0));
            assertEquals(new LogEntry(true, "minor warning", null), entries.get(1));
            assertEquals(new LogEntry(true, "major warning", failure), entries.get(2));

            // Clearing the sink restores fallback to System.getLogger("Luciora") (JUL).
            julLogger.setUseParentHandlers(false);
            julLogger.setLevel(java.util.logging.Level.INFO);
            julLogger.addHandler(julHandler);
            assertSame(capture, LucioraDiagnostics.register(null));
            assertNull(LucioraDiagnostics.sink());
            LucioraDiagnostics.info("fallback info");
            LucioraDiagnostics.warn("fallback warn");
            LucioraDiagnostics.warn("fallback warn with cause", failure);
            assertEquals(3, entries.size());
            assertEquals(3, julRecords.size());
            assertEquals(java.util.logging.Level.INFO, julRecords.get(0).getLevel());
            assertEquals("fallback info", julRecords.get(0).getMessage());
            assertNull(julRecords.get(0).getThrown());
            assertEquals(java.util.logging.Level.WARNING, julRecords.get(1).getLevel());
            assertEquals("fallback warn", julRecords.get(1).getMessage());
            assertNull(julRecords.get(1).getThrown());
            assertEquals(java.util.logging.Level.WARNING, julRecords.get(2).getLevel());
            assertEquals("fallback warn with cause", julRecords.get(2).getMessage());
            assertSame(failure, julRecords.get(2).getThrown());

            // Registering the client SLF4J sink delivers severity, message, and throwable to SLF4J/Log4j2.
            log4jLogger.setAdditive(false);
            Configurator.setLevel("Luciora", org.apache.logging.log4j.Level.INFO);
            log4jLogger.addAppender(log4jAppender);
            LucioraClientMod.registerDiagnosticsSink();
            assertNotNull(LucioraDiagnostics.sink());
            LucioraDiagnostics.info("slf4j info check");
            LucioraDiagnostics.warn("slf4j warn check");
            LucioraDiagnostics.warn("slf4j warn cause check", failure);
            LucioraDiagnostics.sink().log(false, "slf4j info cause check", failure);
            assertEquals(4, slf4jRecords.size());
            assertEquals(new Slf4jLogEntry(org.apache.logging.log4j.Level.INFO, "slf4j info check", null), slf4jRecords.get(0));
            assertEquals(new Slf4jLogEntry(org.apache.logging.log4j.Level.WARN, "slf4j warn check", null), slf4jRecords.get(1));
            assertEquals(org.apache.logging.log4j.Level.WARN, slf4jRecords.get(2).level());
            assertEquals("slf4j warn cause check", slf4jRecords.get(2).message());
            assertSame(failure, slf4jRecords.get(2).cause());
            assertEquals(org.apache.logging.log4j.Level.INFO, slf4jRecords.get(3).level());
            assertEquals("slf4j info cause check", slf4jRecords.get(3).message());
            assertSame(failure, slf4jRecords.get(3).cause());
            assertEquals(3, julRecords.size());
        } finally {
            LucioraDiagnostics.register(previous);
            julLogger.removeHandler(julHandler);
            julLogger.setLevel(previousJulLevel);
            julLogger.setUseParentHandlers(previousUseParent);
            log4jLogger.removeAppender(log4jAppender);
            log4jAppender.stop();
            log4jLogger.setAdditive(previousAdditive);
            Configurator.setLevel("Luciora", previousLog4jLevel);
        }
    }

    @Test
    void evaluatesRenderPipelineVetoReasons() {
        var opaque = new TestRenderPipeline("minecraft:test/opaque", ColorTargetState.DEFAULT);
        var translucent = new TestRenderPipeline("minecraft:test/translucent", new ColorTargetState(BlendFunction.TRANSLUCENT));
        var additive = new TestRenderPipeline("minecraft:test/additive", new ColorTargetState(BlendFunction.ADDITIVE));
        var sodiumMask = new TestRenderPipeline("minecraft:test/sodium_mask", new ColorTargetState(Optional.empty(), -1));
        var noTargets = new TestRenderPipeline("minecraft:test/no_targets");
        var twoTargets = new TestRenderPipeline("minecraft:test/two_targets", ColorTargetState.DEFAULT, ColorTargetState.DEFAULT);
        var nullTarget = new TestRenderPipeline("minecraft:test/null_target", new ColorTargetState[]{null});
        var rgbOnly = new TestRenderPipeline("minecraft:test/rgb_only", new ColorTargetState(Optional.of(BlendFunction.TRANSLUCENT), ColorTargetState.WRITE_COLOR));
        var writeNone = new TestRenderPipeline("minecraft:test/write_none", new ColorTargetState(Optional.empty(), ColorTargetState.WRITE_NONE));
        var invertBlend = new TestRenderPipeline("minecraft:test/invert", new ColorTargetState(BlendFunction.INVERT));

        assertEquals(CanvasVetoReason.NONE, CanvasPolicy.evaluate(opaque));
        assertTrue(CanvasPolicy.accepts(opaque));
        assertEquals(CanvasVetoReason.NONE, CanvasPolicy.evaluate(translucent));
        assertEquals(CanvasVetoReason.NONE, CanvasPolicy.evaluate(additive));
        assertEquals(CanvasVetoReason.NONE, CanvasPolicy.evaluate(sodiumMask));

        assertEquals(CanvasVetoReason.INCOMPATIBLE_ATTACHMENT, CanvasPolicy.evaluate(noTargets));
        assertFalse(CanvasPolicy.accepts(noTargets));
        assertEquals(CanvasVetoReason.INCOMPATIBLE_ATTACHMENT, CanvasPolicy.evaluate(twoTargets));
        assertEquals(CanvasVetoReason.INCOMPATIBLE_ATTACHMENT, CanvasPolicy.evaluate(nullTarget));

        assertEquals(CanvasVetoReason.UNSUPPORTED_WRITE_MASK, CanvasPolicy.evaluate(rgbOnly));
        assertFalse(CanvasPolicy.accepts(rgbOnly));
        assertEquals(CanvasVetoReason.UNSUPPORTED_WRITE_MASK, CanvasPolicy.evaluate(writeNone));

        assertEquals(CanvasVetoReason.UNSUPPORTED_BLEND, CanvasPolicy.evaluate(invertBlend));
        assertFalse(CanvasPolicy.accepts(invertBlend));
    }

    @Test
    void exercisesEveryCanvasVetoReasonAndPreservesStatusContracts() {
        var logs = new ArrayList<String>();
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> logs.add(message));
        var seenReasons = EnumSet.noneOf(CanvasVetoReason.class);
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var validPass = worldPass(color, depth);
        var projection = new GpuBufferSlice(null, 0, 64);
        try (var commands = new CommandTape.Stream(256)) {
            WorldScene.canvasMode(true);
            assertEquals("0B observation", WorldScene.canvasStatus());

            // 1. NONE (0A linear)
            long passOffset = commands.reserve(8);
            long drawOffset = commands.reserve(64);
            var linearOk = new FakePipeline("minecraft:core/solid", CanvasVetoReason.NONE, 777L, null);
            var policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(validPass, passOffset, false);
            policy.uniform(projection, commands.reserve(16));
            policy.draw(linearOk, drawOffset, -1L, false, false);
            policy.finish(commands.contents());
            seenReasons.add(policy.vetoReason());
            assertEquals(CanvasVetoReason.NONE, WorldScene.canvasVetoReason());
            assertTrue(WorldScene.linearFrame());
            assertEquals(777L, commands.contents().get(JAVA_LONG, drawOffset + 8L));
            assertTrue(WorldScene.canvasStatus().startsWith("0A linear projectionMatches=1"));
            assertTrue(logs.getLast().startsWith("World canvas 0A linear projectionMatches=1"));

            // 2. NO_COLOR_DEPTH_PAIR (color-only sky prepass without a paired depth pass)
            var skyOnlyLayout = RenderPassLayout.simple("sky", GpuFormat.RGBA8_UNORM);
            var skyOnlyPass = new RenderPassDescriptor(() -> "sky", skyOnlyLayout, List.of(color), null);
            policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(skyOnlyPass, 0L, false);
            policy.finish(commands.contents());
            seenReasons.add(policy.vetoReason());
            assertEquals(CanvasVetoReason.NO_COLOR_DEPTH_PAIR, WorldScene.canvasVetoReason());
            assertTrue(logs.getLast().contains("reason=NO_COLOR_DEPTH_PAIR"));

            // 3. INCOMPATIBLE_ATTACHMENT (load=false pass + draw; lazy detail formatting)
            var noLoadColor = new RenderPassDescriptor.Attachment(color.textureView(), false, true, null);
            var incompatiblePass = worldPass(noLoadColor, depth);
            policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(incompatiblePass, 0L, false);
            policy.draw(linearOk, drawOffset, -1L, false, false);
            policy.finish(commands.contents());
            seenReasons.add(policy.vetoReason());
            assertEquals(CanvasVetoReason.INCOMPATIBLE_ATTACHMENT, WorldScene.canvasVetoReason());
            assertTrue(logs.getLast().contains("reason=INCOMPATIBLE_ATTACHMENT"));
            assertTrue(logs.getLast().contains("pipeline=minecraft:core/solid"));
            assertTrue(logs.getLast().contains("detail=colors=1"));

            // 4. UNSUPPORTED_BLEND (verify ConflictProbe status contract)
            var badBlend = new FakePipeline("luciora-harness:foreign/blend/core/terrain", CanvasVetoReason.UNSUPPORTED_BLEND, 0L, null);
            policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(validPass, 0L, false);
            policy.draw(badBlend, drawOffset, -1L, false, false);
            policy.finish(commands.contents());
            seenReasons.add(policy.vetoReason());
            assertEquals(CanvasVetoReason.UNSUPPORTED_BLEND, WorldScene.canvasVetoReason());
            assertTrue(WorldScene.status().contains("canvas=0B LDR luciora-harness:foreign/blend"));
            assertTrue(logs.getLast().contains("reason=UNSUPPORTED_BLEND"));
            assertTrue(logs.getLast().contains("pipeline=luciora-harness:foreign/blend/core/terrain"));

            // 5. UNSUPPORTED_WRITE_MASK
            var badMask = new FakePipeline("mod:custom/rgb_only", CanvasVetoReason.UNSUPPORTED_WRITE_MASK, 0L, null);
            policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(validPass, 0L, false);
            policy.draw(badMask, drawOffset, -1L, false, false);
            policy.finish(commands.contents());
            seenReasons.add(policy.vetoReason());
            assertEquals(CanvasVetoReason.UNSUPPORTED_WRITE_MASK, WorldScene.canvasVetoReason());
            assertTrue(logs.getLast().contains("reason=UNSUPPORTED_WRITE_MASK"));
            assertTrue(logs.getLast().contains("pipeline=mod:custom/rgb_only"));

            // 6a. MAIN_TEXTURE_HAZARD via hazard()
            policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(validPass, 0L, false);
            policy.hazard(color.textureView().texture(), "main texture sampled");
            policy.finish(commands.contents());
            seenReasons.add(policy.vetoReason());
            assertEquals(CanvasVetoReason.MAIN_TEXTURE_HAZARD, WorldScene.canvasVetoReason());
            assertTrue(logs.getLast().contains("reason=MAIN_TEXTURE_HAZARD"));
            assertTrue(logs.getLast().contains("detail=main texture sampled"));

            // 6b. MAIN_TEXTURE_HAZARD via mid-world color clear load-op
            var clearColor = new RenderPassDescriptor.Attachment(color.textureView(), false, true, new RenderPassDescriptor.Attachment.ClearValue(new Vector4f(0F, 0F, 0F, 1F), 1F, (byte) 0));
            var clearPass = worldPass(clearColor, depth);
            policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(validPass, 0L, false);
            policy.begin(clearPass, 8L, false);
            policy.finish(commands.contents());
            assertEquals(CanvasVetoReason.MAIN_TEXTURE_HAZARD, policy.vetoReason());
            assertEquals("main color cleared during world", policy.vetoDetail());

            // 7. DISCARDED_DRAW_GROUP
            policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(validPass, 0L, false);
            policy.discardDrawGroup();
            policy.finish(commands.contents());
            seenReasons.add(policy.vetoReason());
            assertEquals(CanvasVetoReason.DISCARDED_DRAW_GROUP, WorldScene.canvasVetoReason());
            assertTrue(logs.getLast().contains("reason=DISCARDED_DRAW_GROUP"));

            // 8. SHADER_COMPILING (verify later draws in same frame still trigger linear() compilation)
            WorldScene.canvasMode(true);
            logs.clear();
            var compiling = new FakePipeline("minecraft:core/compiling", CanvasVetoReason.NONE, 0L, null);
            var second = new FakePipeline("minecraft:core/second", CanvasVetoReason.NONE, 888L, null);
            policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(validPass, 0L, false);
            policy.draw(compiling, drawOffset, -1L, false, false);
            policy.draw(second, drawOffset, -1L, false, false);
            policy.finish(commands.contents());
            seenReasons.add(policy.vetoReason());
            assertEquals(CanvasVetoReason.SHADER_COMPILING, WorldScene.canvasVetoReason());
            assertEquals(1, compiling.linearCalls());
            assertEquals(1, second.linearCalls());
            assertTrue(logs.getLast().contains("reason=SHADER_COMPILING"));
            assertTrue(logs.getLast().contains("pipeline=minecraft:core/compiling"));

            // 9. SHADER_FAILED
            var failed = new FakePipeline("minecraft:core/broken", CanvasVetoReason.NONE, 0L, "IllegalArgumentException: unsupported op");
            policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(validPass, 0L, false);
            policy.draw(failed, drawOffset, -1L, false, false);
            policy.finish(commands.contents());
            seenReasons.add(policy.vetoReason());
            assertEquals(CanvasVetoReason.SHADER_FAILED, WorldScene.canvasVetoReason());
            assertTrue(logs.getLast().contains("reason=SHADER_FAILED"));
            assertTrue(logs.getLast().contains("pipeline=minecraft:core/broken"));
            assertTrue(logs.getLast().contains("detail=IllegalArgumentException: unsupported op"));

            // 10. MID_WORLD_SUBMIT (finish() after abort() must not double-increment consecutive 0B count)
            long beforeAbortCount = WorldScene.consecutiveFallbackFrames();
            policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(validPass, 0L, false);
            policy.abort(CanvasVetoReason.MID_WORLD_SUBMIT, "mid-world submit");
            policy.finish(commands.contents());
            seenReasons.add(policy.vetoReason());
            assertEquals(CanvasVetoReason.MID_WORLD_SUBMIT, WorldScene.canvasVetoReason());
            assertEquals(beforeAbortCount + 1L, WorldScene.consecutiveFallbackFrames());

            // 11. TILED_OIT (verify rhi_audit.py & scene_gate.py status contract)
            WorldScene.canvasMode(true);
            logs.clear();
            WorldScene.canvas(CanvasVetoReason.TILED_OIT, null, "Tiled OIT", 0);
            seenReasons.add(WorldScene.canvasVetoReason());
            assertEquals(CanvasVetoReason.TILED_OIT, WorldScene.canvasVetoReason());
            assertEquals("0B LDR Tiled OIT", WorldScene.canvasStatus());
            assertTrue(WorldScene.status().contains("canvas=0B LDR Tiled OIT"));
            assertEquals(1, logs.size());
            assertTrue(logs.getFirst().contains("reason=TILED_OIT"));

            assertEquals(11, CanvasVetoReason.values().length);
            assertEquals(EnumSet.allOf(CanvasVetoReason.class), seenReasons);
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void logsModeFlipsAndVetoReasonChangesWithoutSteadyFrameSpam() {
        var logs = new ArrayList<String>();
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> logs.add(message));
        try {
            WorldScene.canvasMode(true);
            assertEquals("0B observation", WorldScene.canvasStatus());

            // Initial observation -> 0A linear
            WorldScene.canvas(CanvasVetoReason.NONE, null, null, 12);
            assertEquals(1, logs.size());
            assertTrue(logs.getFirst().contains("World canvas 0A linear projectionMatches=12"));
            assertTrue(logs.getFirst().contains("frame="));
            assertTrue(logs.getFirst().contains("epoch="));
            assertTrue(logs.getFirst().contains("pipeline=none"));
            assertTrue(logs.getFirst().contains("consecutive0B=0"));
            assertEquals(0L, WorldScene.consecutiveFallbackFrames());

            // Steady 0A frames emit zero additional logs.
            for (int i = 0; i < 50; ++i) {
                WorldScene.canvas(CanvasVetoReason.NONE, null, null, 12 + (i & 1));
            }
            assertEquals(1, logs.size());

            // 0A -> 0B flip logs once with consecutive0B=1.
            WorldScene.canvas(CanvasVetoReason.SHADER_COMPILING, "minecraft:core/a", null, 0);
            assertEquals(2, logs.size());
            assertTrue(logs.get(1).contains("World canvas 0B LDR reason=SHADER_COMPILING"));
            assertTrue(logs.get(1).contains("pipeline=minecraft:core/a"));
            assertTrue(logs.get(1).contains("consecutive0B=1"));
            assertEquals(1L, WorldScene.consecutiveFallbackFrames());

            // Steady 0B frames with the same reason (even across pipelines) do not spam logs.
            for (int i = 0; i < 10; ++i) {
                WorldScene.canvas(CanvasVetoReason.SHADER_COMPILING, "minecraft:core/b", null, 0);
            }
            assertEquals(2, logs.size());
            assertEquals(11L, WorldScene.consecutiveFallbackFrames());
            assertEquals("minecraft:core/b", WorldScene.canvasVetoPipeline());

            // Changing veto reason while remaining in 0B logs with previousReason and accumulated consecutive0B.
            WorldScene.canvas(CanvasVetoReason.UNSUPPORTED_BLEND, "mod:fx/invert", null, 0);
            assertEquals(3, logs.size());
            assertTrue(logs.get(2).contains("reason=UNSUPPORTED_BLEND"));
            assertTrue(logs.get(2).contains("previousReason=SHADER_COMPILING"));
            assertTrue(logs.get(2).contains("pipeline=mod:fx/invert"));
            assertTrue(logs.get(2).contains("consecutive0B=12"));

            for (int i = 0; i < 5; ++i) {
                WorldScene.canvas(CanvasVetoReason.UNSUPPORTED_BLEND, "mod:fx/invert", null, 0);
            }
            assertEquals(3, logs.size());
            assertEquals(17L, WorldScene.consecutiveFallbackFrames());

            // 0B -> 0A recovery flip logs with previous0B=17 and resets consecutive0B to 0.
            WorldScene.canvas(CanvasVetoReason.NONE, null, null, 14);
            assertEquals(4, logs.size());
            assertTrue(logs.get(3).contains("World canvas 0A linear projectionMatches=14"));
            assertTrue(logs.get(3).contains("consecutive0B=0"));
            assertTrue(logs.get(3).contains("previous0B=17"));
            assertTrue(logs.get(3).contains("previousReason=UNSUPPORTED_BLEND"));
            assertEquals(0L, WorldScene.consecutiveFallbackFrames());

            WorldScene.canvasMode(false);
            assertEquals("LDR passthrough", WorldScene.canvasStatus());
            assertEquals(0L, WorldScene.consecutiveFallbackFrames());
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void rateLimitsRapidOscillationAndFlushesSettledState() {
        var logs = new ArrayList<String>();
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> logs.add(message));
        try {
            WorldScene.canvasMode(true);
            for (int i = 0; i < 150; ++i) {
                if ((i & 1) == 0) {
                    WorldScene.canvas(CanvasVetoReason.NONE, null, null, 8);
                } else {
                    WorldScene.canvas(CanvasVetoReason.UNSUPPORTED_BLEND, "mod:osc/blend", null, 0);
                }
            }
            // 8 burst transitions + 2 refilled transitions (at observation 61 and 121).
            assertEquals(10, logs.size());
            assertTrue(logs.get(8).contains("suppressed=52"));
            assertTrue(logs.get(9).contains("suppressed=59"));

            // Verify settled-state flush after a suppressed transition.
            WorldScene.canvasMode(true);
            logs.clear();
            for (int i = 0; i < 8; ++i) {
                if ((i & 1) == 0) {
                    WorldScene.canvas(CanvasVetoReason.NONE, null, null, 8);
                } else {
                    WorldScene.canvas(CanvasVetoReason.MAIN_TEXTURE_HAZARD, null, "main clear", 0);
                }
            }
            assertEquals(8, logs.size());
            // Observation 9 flips 0B -> 0A while token bucket is empty (suppressed).
            WorldScene.canvas(CanvasVetoReason.NONE, null, null, 10);
            assertEquals(8, logs.size());
            // Observations 10..60 stay steady in 0A before token refill.
            for (int i = 10; i <= 60; ++i) {
                WorldScene.canvas(CanvasVetoReason.NONE, null, null, 10);
            }
            assertEquals(8, logs.size());
            // Observation 61 refills one token and flushes the settled 0A state once.
            WorldScene.canvas(CanvasVetoReason.NONE, null, null, 10);
            assertEquals(9, logs.size());
            assertTrue(logs.get(8).contains("World canvas 0A linear projectionMatches=10"));
            assertTrue(logs.get(8).contains("previous0B=1"));
            assertTrue(logs.get(8).contains("previousReason=MAIN_TEXTURE_HAZARD"));
            assertTrue(logs.get(8).contains("suppressed=1"));
            // Subsequent steady 0A frames emit zero additional logs.
            for (int i = 0; i < 120; ++i) {
                WorldScene.canvas(CanvasVetoReason.NONE, null, null, 10);
            }
            assertEquals(9, logs.size());
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void drawOriginatedVetoesAttributePipelineWhileStandaloneOperationsRemainNone() {
        var logs = new ArrayList<String>();
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> logs.add(message));
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var validPass = worldPass(color, depth);
        var projection = new GpuBufferSlice(null, 0, 64);
        try (var commands = new CommandTape.Stream(64)) {
            WorldScene.canvasMode(true);

            // Draw-originated main texture sampling retains the offending pipeline location.
            var sampled = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            sampled.begin(validPass, 0L, false);
            sampled.hazard(color.textureView().texture(), "main texture sampled", "mod:post/refraction");
            sampled.finish(commands.contents());
            assertEquals(CanvasVetoReason.MAIN_TEXTURE_HAZARD, WorldScene.canvasVetoReason());
            assertEquals("mod:post/refraction", WorldScene.canvasVetoPipeline());
            assertTrue(logs.getLast().contains("reason=MAIN_TEXTURE_HAZARD"));
            assertTrue(logs.getLast().contains("pipeline=mod:post/refraction"));
            assertTrue(logs.getLast().contains("detail=main texture sampled"));

            // Standalone main clear without an active draw keeps pipeline=none.
            WorldScene.canvasMode(true);
            logs.clear();
            var standalone = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            standalone.begin(validPass, 0L, false);
            standalone.hazard(color.textureView().texture(), "main clear");
            standalone.finish(commands.contents());
            assertEquals(CanvasVetoReason.MAIN_TEXTURE_HAZARD, WorldScene.canvasVetoReason());
            assertNull(WorldScene.canvasVetoPipeline());
            assertTrue(logs.getLast().contains("pipeline=none"));
            assertTrue(logs.getLast().contains("detail=main clear"));

            // Draw-originated discardDrawGroup propagates the active pipeline location through CommandTape.
            WorldScene.canvasMode(true);
            logs.clear();
            try (var tape = new CommandTape(null, null)) {
                tape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
                long checkpoint = tape.drawCheckpoint();
                tape.discardDrawGroup(checkpoint, "mod:broken/draw");
                tape.phase(2);
            }
            assertEquals(CanvasVetoReason.DISCARDED_DRAW_GROUP, WorldScene.canvasVetoReason());
            assertEquals("mod:broken/draw", WorldScene.canvasVetoPipeline());
            assertTrue(logs.getLast().contains("reason=DISCARDED_DRAW_GROUP"));
            assertTrue(logs.getLast().contains("pipeline=mod:broken/draw"));
            assertTrue(logs.getLast().contains("detail=draw group discarded"));
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void consecutiveAttachmentVetoesReflectCurrentAttachmentPropertiesWithoutStaleDetail() {
        var logs = new ArrayList<String>();
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> logs.add(message));
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var validPass = worldPass(color, depth);
        var noLoadPass = worldPass(new RenderPassDescriptor.Attachment(color.textureView(), false, true, null), depth);
        var noStorePass = worldPass(new RenderPassDescriptor.Attachment(color.textureView(), true, false, null), depth);
        var projection = new GpuBufferSlice(null, 0, 64);
        var pipelineA = new FakePipeline("mod:pass/a", CanvasVetoReason.NONE, 100L, null);
        var pipelineB = new FakePipeline("mod:pass/b", CanvasVetoReason.NONE, 101L, null);
        var pipelineMrt = new FakePipeline("mod:mrt/two", CanvasVetoReason.INCOMPATIBLE_ATTACHMENT, 0L, null);
        try (var commands = new CommandTape.Stream(128)) {
            long drawOffset = commands.reserve(64);
            WorldScene.canvasMode(true);

            // Frame N: pipeline A fails with load=false, store=true.
            var frame1 = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            frame1.begin(noLoadPass, 0L, false);
            frame1.draw(pipelineA, drawOffset, -1L, false, false);
            frame1.finish(commands.contents());
            assertEquals(1, logs.size());
            assertTrue(WorldScene.canvasStatus().contains("mod:pass/a INCOMPATIBLE_ATTACHMENT"));
            assertTrue(WorldScene.canvasStatus().contains("load=false"));
            assertTrue(WorldScene.canvasStatus().contains("store=true"));

            // Frame N+1: pipeline B fails with load=true, store=false (steady same reason -> no extra log, updated status).
            var frame2 = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            frame2.begin(noStorePass, 0L, false);
            frame2.draw(pipelineB, drawOffset, -1L, false, false);
            frame2.finish(commands.contents());
            assertEquals(1, logs.size());
            assertTrue(WorldScene.canvasStatus().contains("mod:pass/b INCOMPATIBLE_ATTACHMENT"));
            assertTrue(WorldScene.canvasStatus().contains("load=true"));
            assertTrue(WorldScene.canvasStatus().contains("store=false"));

            // Frame N+2: pipeline-level INCOMPATIBLE_ATTACHMENT (no pass attachment failure) must not retain stale pass detail.
            var frame3 = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            frame3.begin(validPass, 0L, false);
            frame3.draw(pipelineMrt, drawOffset, -1L, false, false);
            frame3.finish(commands.contents());
            assertEquals(1, logs.size());
            assertEquals("0B LDR mod:mrt/two INCOMPATIBLE_ATTACHMENT", WorldScene.canvasStatus());

            // Deferred rate-limit flush publishes the current pipeline and attachment properties, not the first suppressed frame's.
            WorldScene.canvasMode(true);
            logs.clear();
            for (int i = 0; i < 8; ++i) {
                if ((i & 1) == 0) {
                    WorldScene.canvas(CanvasVetoReason.NONE, null, null, 4);
                } else {
                    WorldScene.canvas(CanvasVetoReason.MAIN_TEXTURE_HAZARD, null, "main clear", 0);
                }
            }
            assertEquals(8, logs.size());
            var suppressed1 = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            suppressed1.begin(noLoadPass, 0L, false);
            suppressed1.draw(pipelineA, drawOffset, -1L, false, false);
            suppressed1.finish(commands.contents());
            for (int obs = 10; obs <= 61; ++obs) {
                var later = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
                later.begin(noStorePass, 0L, false);
                later.draw(pipelineB, drawOffset, -1L, false, false);
                later.finish(commands.contents());
            }
            assertEquals(9, logs.size());
            assertTrue(logs.get(8).contains("reason=INCOMPATIBLE_ATTACHMENT"));
            assertTrue(logs.get(8).contains("previousReason=MAIN_TEXTURE_HAZARD"));
            assertTrue(logs.get(8).contains("pipeline=mod:pass/b"));
            assertTrue(logs.get(8).contains("load=true"));
            assertTrue(logs.get(8).contains("store=false"));
            assertTrue(logs.get(8).contains("suppressed=1"));
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void deferredRecoveryFlushPreservesImmediatePredecessorAndFallbackStreak() {
        var logs = new ArrayList<String>();
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> logs.add(message));
        try {
            // Exhaust burst ending on 0B MAIN_TEXTURE_HAZARD (obs 8), suppress multiple 0B reason changes, then recover to 0A.
            WorldScene.canvasMode(true);
            for (int i = 0; i < 8; ++i) {
                if ((i & 1) == 0) {
                    WorldScene.canvas(CanvasVetoReason.NONE, null, null, 8);
                } else {
                    WorldScene.canvas(CanvasVetoReason.MAIN_TEXTURE_HAZARD, null, "main clear", 0);
                }
            }
            assertEquals(8, logs.size());
            // Obs 9..10: suppressed 0B UNSUPPORTED_BLEND (2 frames, streak 2..3)
            WorldScene.canvas(CanvasVetoReason.UNSUPPORTED_BLEND, "mod:fx/a", null, 0);
            WorldScene.canvas(CanvasVetoReason.UNSUPPORTED_BLEND, "mod:fx/a", null, 0);
            // Obs 11: suppressed 0B SHADER_COMPILING (streak 4)
            WorldScene.canvas(CanvasVetoReason.SHADER_COMPILING, "minecraft:core/a", null, 0);
            // Obs 12: suppressed recovery 0B -> 0A
            WorldScene.canvas(CanvasVetoReason.NONE, null, null, 14);
            // Obs 13..60: steady 0A before token refill
            for (int obs = 13; obs <= 60; ++obs) {
                WorldScene.canvas(CanvasVetoReason.NONE, null, null, 14);
            }
            assertEquals(8, logs.size());
            // Obs 61: token refills and flushes settled 0A with exact predecessor SHADER_COMPILING and streak 4.
            WorldScene.canvas(CanvasVetoReason.NONE, null, null, 14);
            assertEquals(9, logs.size());
            assertTrue(logs.get(8).contains("World canvas 0A linear projectionMatches=14"));
            assertTrue(logs.get(8).contains("previous0B=4"));
            assertTrue(logs.get(8).contains("previousReason=SHADER_COMPILING"));
            assertTrue(logs.get(8).contains("suppressed=3"));

            // Suppressed recovery followed by suppressed re-entry to 0B clears the recovery attribution.
            WorldScene.canvasMode(true);
            logs.clear();
            for (int i = 0; i < 8; ++i) {
                if ((i & 1) == 0) {
                    WorldScene.canvas(CanvasVetoReason.NONE, null, null, 8);
                } else {
                    WorldScene.canvas(CanvasVetoReason.MAIN_TEXTURE_HAZARD, null, "main clear", 0);
                }
            }
            WorldScene.canvas(CanvasVetoReason.NONE, null, null, 10);
            WorldScene.canvas(CanvasVetoReason.UNSUPPORTED_WRITE_MASK, "mod:mask/rgb", null, 0);
            for (int obs = 11; obs <= 61; ++obs) {
                WorldScene.canvas(CanvasVetoReason.UNSUPPORTED_WRITE_MASK, "mod:mask/rgb", null, 0);
            }
            assertEquals(9, logs.size());
            assertTrue(logs.get(8).contains("World canvas 0B LDR reason=UNSUPPORTED_WRITE_MASK"));
            assertFalse(logs.get(8).contains("previousReason="));
            assertFalse(logs.get(8).contains("previous0B="));
            assertTrue(logs.get(8).contains("consecutive0B=52"));
            assertTrue(logs.get(8).contains("suppressed=2"));
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }
}
