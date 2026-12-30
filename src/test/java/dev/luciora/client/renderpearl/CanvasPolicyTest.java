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
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.blaze3d.vertex.VertexFormat;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.BlendFactor;
import com.mojang.renderpearl.api.pipeline.BlendFunction;
import com.mojang.renderpearl.api.pipeline.BlendOp;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.CompareOp;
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
import dev.luciora.client.renderpearl.LucioraGpuDevice.CanvasPrewarmer;
import dev.luciora.client.rhi.NativeProgram;
import dev.luciora.client.rhi.NativeTexture;
import dev.luciora.client.world.Pipelines;
import dev.luciora.client.world.ShaderOrigins;
import dev.luciora.diagnostics.LucioraDiagnostics;
import it.unimi.dsi.fastutil.longs.LongArrayList;

import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.EnumSet;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicReference;
import java.util.logging.Handler;
import java.util.logging.LogRecord;

import net.minecraft.client.renderer.ShaderDefines;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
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
            this(
                name,
                Map.of(ShaderType.VERTEX, Identifier.parse("minecraft:core/test")),
                ShaderDefines.EMPTY,
                DepthStencilState.DEFAULT,
                PolygonMode.FILL,
                PrimitiveTopology.TRIANGLES,
                colors);
        }

        TestRenderPipeline(
            String name,
            Map<ShaderType, Identifier> shaders,
            ShaderDefines defines,
            DepthStencilState depth,
            PolygonMode polygonMode,
            PrimitiveTopology topology,
            ColorTargetState... colors
        ) {
            super(
                Identifier.parse(name),
                shaders,
                defines,
                List.of(),
                colors,
                depth,
                polygonMode,
                true,
                new VertexFormat[0],
                topology,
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

            // 12. RESOURCE_HAZARD (crumbling draw resource mutated after draw)
            var crackTex = attachment(GpuFormat.RGBA8_UNORM);
            policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
            policy.begin(validPass, 0L, false);
            policy.trackCrumblingTexture(crackTex.textureView().texture());
            policy.textureWrite(crackTex.textureView().texture(), "uploadTexture");
            policy.finish(commands.contents());
            seenReasons.add(policy.vetoReason());
            assertEquals(CanvasVetoReason.RESOURCE_HAZARD, WorldScene.canvasVetoReason());
            assertTrue(logs.getLast().contains("reason=RESOURCE_HAZARD"));

            assertEquals(12, CanvasVetoReason.values().length);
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

    private static ShaderSource dummyShaderSource() {
        return new ShaderSource() {
            @Override
            public String getShader(Identifier id, ShaderType type) {
                return "";
            }

            @Override
            public CachedIncludeSource getInclude(Identifier id) {
                return null;
            }

            @Override
            public void close() {}
        };
    }

    private static ShaderOrigins crumblingOrigins(String vsPack, String fsPack, String fogPack) {
        var origins = new ShaderOrigins();
        origins.record("minecraft:shaders/include/fog.glsl", fogPack, "");
        origins.record("minecraft:shaders/include/dynamictransforms.glsl", "vanilla", "");
        origins.record("minecraft:shaders/include/projection.glsl", "vanilla", "");
        origins.record("minecraft:shaders/include/oit.glsl", "vanilla", "");
        origins.record(
            "minecraft:shaders/core/rendertype_crumbling.vsh",
            vsPack,
            "#include <minecraft:fog.glsl>\n#include <minecraft:dynamictransforms.glsl>\n#include <minecraft:projection.glsl>\n");
        origins.record(
            "minecraft:shaders/core/rendertype_crumbling.fsh",
            fsPack,
            "#include <minecraft:fog.glsl>\n#include <minecraft:dynamictransforms.glsl>\n#include <minecraft:oit.glsl>\n");
        return origins;
    }

    private static RenderPipeline vanillaCrumblingPipeline() {
        var shader = Identifier.withDefaultNamespace("core/rendertype_crumbling");
        return new TestRenderPipeline(
            "minecraft:pipeline/crumbling",
            Map.of(ShaderType.VERTEX, shader, ShaderType.FRAGMENT, shader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 1.0F, 10.0F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
    }

    @Test
    void crumblingOverlayRequiresVanillaProvenanceExactStateAndRespectsPendingReloadLifecycle() {
        var vanillaCrumbling = vanillaCrumblingPipeline();
        var crumblingShader = Identifier.withDefaultNamespace("core/rendertype_crumbling");
        var foreignShader = Identifier.parse("mod:core/custom_multiply");
        var terrainShader = Identifier.withDefaultNamespace("core/terrain");

        // 1. State predicate accepts exact vanilla crumbling state (both real RenderPipelines.crumbling(null) and synthetic)
        // and rejects any OIT stage variant, altered state, or foreign shader.
        var realVanillaCrumbling = RenderPipelines.crumbling(null);
        assertTrue(CanvasPolicy.isCrumblingOverlayState(realVanillaCrumbling));
        for (var oitStage : OitStage.values()) {
            assertFalse(CanvasPolicy.isCrumblingOverlayState(RenderPipelines.crumbling(oitStage)));
        }
        assertTrue(CanvasPolicy.isCrumblingOverlayState(vanillaCrumbling));
        // Without positive provenance proof, crumbling multiplicative blend MUST remain vetoed!
        assertEquals(CanvasVetoReason.UNSUPPORTED_BLEND, CanvasPolicy.evaluate(vanillaCrumbling));
        assertEquals(CanvasVetoReason.UNSUPPORTED_BLEND, CanvasPolicy.evaluate(vanillaCrumbling, false));
        assertEquals(CanvasVetoReason.NONE, CanvasPolicy.evaluate(vanillaCrumbling, true));

        // Foreign custom multiplicative shader with identical blend/depth/bias MUST remain vetoed even if crumbling flag were true.
        var foreignMult = new TestRenderPipeline(
            "mod:pipeline/custom_multiply",
            Map.of(ShaderType.VERTEX, foreignShader, ShaderType.FRAGMENT, foreignShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 1.0F, 10.0F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
        assertFalse(CanvasPolicy.isCrumblingOverlayState(foreignMult));
        assertEquals(CanvasVetoReason.UNSUPPORTED_BLEND, CanvasPolicy.evaluate(foreignMult, true));

        // ISSUE-1: Foreign pipeline reusing BOTH vanilla crumbling shader IDs and exact vanilla blend/depth/bias
        // MUST still be rejected because its pipeline identity is not canonical minecraft:pipeline/crumbling.
        var foreignReusingVanillaShaders = new TestRenderPipeline(
            "mod:pipeline/custom_multiply",
            Map.of(ShaderType.VERTEX, crumblingShader, ShaderType.FRAGMENT, crumblingShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 1.0F, 10.0F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
        assertFalse(CanvasPolicy.isCrumblingOverlayState(foreignReusingVanillaShaders));
        assertEquals(CanvasVetoReason.UNSUPPORTED_BLEND, CanvasPolicy.evaluate(foreignReusingVanillaShaders, true));

        // ConflictProbe-style foreign multiplicative terrain shader MUST remain vetoed.
        var foreignTerrainMult = new TestRenderPipeline(
            "luciora-harness:foreign/blend/core/terrain",
            Map.of(ShaderType.VERTEX, terrainShader, ShaderType.FRAGMENT, terrainShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 1.0F, 10.0F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
        assertFalse(CanvasPolicy.isCrumblingOverlayState(foreignTerrainMult));
        assertEquals(CanvasVetoReason.UNSUPPORTED_BLEND, CanvasPolicy.evaluate(foreignTerrainMult, true));

        // Wrong depth write / wrong depth compare / zero bias / fractional constant-only bias (ISSUE-7) /
        // non-empty defines (OIT) / wrong blend / wireframe all rejected (even with canonical pipeline location!).
        var writeDepthPipe = new TestRenderPipeline(
            "minecraft:pipeline/crumbling",
            Map.of(ShaderType.VERTEX, crumblingShader, ShaderType.FRAGMENT, crumblingShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, true, 1.0F, 10.0F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
        var noBiasPipe = new TestRenderPipeline(
            "minecraft:pipeline/crumbling",
            Map.of(ShaderType.VERTEX, crumblingShader, ShaderType.FRAGMENT, crumblingShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 0.0F, 0.0F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
        var fractionalConstBiasPipe = new TestRenderPipeline(
            "minecraft:pipeline/crumbling",
            Map.of(ShaderType.VERTEX, crumblingShader, ShaderType.FRAGMENT, crumblingShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 0.0F, 0.5F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
        var negFractionalConstBiasPipe = new TestRenderPipeline(
            "minecraft:pipeline/crumbling",
            Map.of(ShaderType.VERTEX, crumblingShader, ShaderType.FRAGMENT, crumblingShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 0.0F, -0.5F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
        var outOfRangeBiasPipe = new TestRenderPipeline(
            "minecraft:pipeline/crumbling",
            Map.of(ShaderType.VERTEX, crumblingShader, ShaderType.FRAGMENT, crumblingShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 0.0F, 1.0E20F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
        var integerConstBiasPipe = new TestRenderPipeline(
            "minecraft:pipeline/crumbling",
            Map.of(ShaderType.VERTEX, crumblingShader, ShaderType.FRAGMENT, crumblingShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 0.0F, 1.0F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
        var wrongDepthTestPipe = new TestRenderPipeline(
            "minecraft:pipeline/crumbling",
            Map.of(ShaderType.VERTEX, crumblingShader, ShaderType.FRAGMENT, crumblingShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.ALWAYS_PASS, false, 1.0F, 10.0F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
        var oitDefinesPipe = new TestRenderPipeline(
            "minecraft:pipeline/crumbling",
            Map.of(ShaderType.VERTEX, crumblingShader, ShaderType.FRAGMENT, crumblingShader),
            ShaderDefines.builder().define("OIT_ACCUMULATE").build(),
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 1.0F, 10.0F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));
        var wrongAlphaBlendPipe = new TestRenderPipeline(
            "minecraft:pipeline/crumbling",
            Map.of(ShaderType.VERTEX, crumblingShader, ShaderType.FRAGMENT, crumblingShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 1.0F, 10.0F),
            PolygonMode.FILL,
            PrimitiveTopology.QUADS,
            new ColorTargetState(new BlendFunction(BlendFactor.DST_COLOR, BlendFactor.SRC_COLOR, BlendOp.ADD, BlendFactor.ZERO, BlendFactor.ONE, BlendOp.ADD)));
        var wireframePipe = new TestRenderPipeline(
            "minecraft:pipeline/crumbling",
            Map.of(ShaderType.VERTEX, crumblingShader, ShaderType.FRAGMENT, crumblingShader),
            ShaderDefines.EMPTY,
            new DepthStencilState(CompareOp.GREATER_THAN_OR_EQUAL, false, 1.0F, 10.0F),
            PolygonMode.WIREFRAME,
            PrimitiveTopology.QUADS,
            new ColorTargetState(CanvasPolicy.CRUMBLING_BLEND));

        assertFalse(CanvasPolicy.isCrumblingOverlayState(writeDepthPipe));
        assertFalse(CanvasPolicy.isCrumblingOverlayState(noBiasPipe));
        assertFalse(CanvasPolicy.isCrumblingOverlayState(fractionalConstBiasPipe));
        assertFalse(CanvasPolicy.isCrumblingOverlayState(negFractionalConstBiasPipe));
        assertFalse(CanvasPolicy.isCrumblingOverlayState(outOfRangeBiasPipe));
        assertTrue(CanvasPolicy.isCrumblingOverlayState(integerConstBiasPipe));
        assertFalse(CanvasPolicy.isCrumblingOverlayState(wrongDepthTestPipe));
        assertFalse(CanvasPolicy.isCrumblingOverlayState(oitDefinesPipe));
        assertFalse(CanvasPolicy.isCrumblingOverlayState(wrongAlphaBlendPipe));
        assertFalse(CanvasPolicy.isCrumblingOverlayState(wireframePipe));

        // 2. Provenance (factory registration + pipeline identity + shader origins) + CP-03 pending vs active source lifecycle.
        var unregisteredCanonicalSpoof = vanillaCrumblingPipeline();
        var activeVanilla = dummyShaderSource();
        var pendingReplacedFrag = dummyShaderSource();
        var pendingReplacedVert = dummyShaderSource();
        var pendingReplacedInclude = dummyShaderSource();
        var pendingVanillaAbandoned = dummyShaderSource();
        var unregisteredSource = dummyShaderSource();
        try {
            Pipelines.registerSource(activeVanilla, crumblingOrigins("vanilla", "vanilla", "vanilla"));
            Pipelines.activateSource(activeVanilla);
            // Without factory registration (RenderPipelines.crumbling(null)), even canonical identity + vanilla shaders MUST fail!
            assertFalse(Pipelines.crumblingOverlay(unregisteredCanonicalSpoof, activeVanilla));
            assertFalse(Pipelines.crumblingOverlay(foreignReusingVanillaShaders, activeVanilla));

            // Register factory provenance for canonical vanilla crumbling pipelines (as PipelineFactoryMixin does).
            Pipelines.crumbling(vanillaCrumbling, true);
            Pipelines.crumbling(realVanillaCrumbling, true);
            Pipelines.crumbling(foreignReusingVanillaShaders, true);
            Pipelines.crumbling(RenderPipelines.crumbling(OitStage.ACCUMULATE), false);

            assertTrue(Pipelines.crumblingOverlay(vanillaCrumbling, activeVanilla));
            assertTrue(Pipelines.crumblingOverlay(realVanillaCrumbling, activeVanilla));
            assertFalse(Pipelines.crumblingOverlay(unregisteredCanonicalSpoof, activeVanilla));
            assertFalse(Pipelines.crumblingOverlay(foreignReusingVanillaShaders, activeVanilla));
            assertFalse(Pipelines.crumblingOverlay(RenderPipelines.crumbling(OitStage.ACCUMULATE), activeVanilla));
            assertFalse(Pipelines.crumblingOverlay(foreignMult, activeVanilla));
            assertFalse(Pipelines.crumblingOverlay(vanillaCrumbling, unregisteredSource));
            assertFalse(Pipelines.crumblingOverlay(vanillaCrumbling, null));

            // Pending reload replacing crumbling fragment, vertex, or transitive include must return false
            // without disturbing the active vanilla source.
            Pipelines.registerSource(pendingReplacedFrag, crumblingOrigins("vanilla", "resourcepack:cracks", "vanilla"));
            Pipelines.registerSource(pendingReplacedVert, crumblingOrigins("resourcepack:cracks", "vanilla", "vanilla"));
            Pipelines.registerSource(pendingReplacedInclude, crumblingOrigins("vanilla", "vanilla", "resourcepack:fog"));
            assertFalse(Pipelines.crumblingOverlay(vanillaCrumbling, pendingReplacedFrag));
            assertFalse(Pipelines.crumblingOverlay(vanillaCrumbling, pendingReplacedVert));
            assertFalse(Pipelines.crumblingOverlay(vanillaCrumbling, pendingReplacedInclude));
            assertTrue(Pipelines.crumblingOverlay(vanillaCrumbling, activeVanilla));

            // Pending vanilla reload is proven while pending, then rejected once abandoned.
            var attempt = Pipelines.startShaderReload(null, Pipelines::abandonSource);
            Pipelines.registerSource(pendingVanillaAbandoned, crumblingOrigins("vanilla", "vanilla", "vanilla"));
            attempt.bindSource(pendingVanillaAbandoned);
            assertTrue(Pipelines.crumblingOverlay(vanillaCrumbling, pendingVanillaAbandoned));
            attempt.fail();
            assertFalse(Pipelines.crumblingOverlay(vanillaCrumbling, pendingVanillaAbandoned));
            assertTrue(Pipelines.crumblingOverlay(vanillaCrumbling, activeVanilla));

            // Activating a replaced reload flips provenance off for the newly active source.
            Pipelines.activateSource(pendingReplacedFrag);
            Pipelines.removeSource(activeVanilla);
            assertFalse(Pipelines.crumblingOverlay(vanillaCrumbling, pendingReplacedFrag));
            assertFalse(Pipelines.crumblingOverlay(vanillaCrumbling, activeVanilla));
        } finally {
            Pipelines.removeSource(activeVanilla);
            Pipelines.removeSource(pendingReplacedFrag);
            Pipelines.removeSource(pendingReplacedVert);
            Pipelines.removeSource(pendingReplacedInclude);
            Pipelines.removeSource(pendingVanillaAbandoned);
        }
    }

    @Test
    void crumblingOverlayPrewarmsViaCanvasPrewarmerAndEncodesMultiplyPlusMaxReactiveBlend() throws Exception {
        var crumblingPipeline = vanillaCrumblingPipeline();
        var capturedWords = new AtomicReference<int[]>();
        var registeredCount = new AtomicInteger();
        var linearOps = new LucioraPipeline.LinearPipelineOps() {
            @Override
            public long registerMaterialPipeline(NativeProgram pack, String shader, String mode, String program, long mask, int[] words) {
                capturedWords.set(words.clone());
                return 900L + registeredCount.incrementAndGet();
            }

            @Override
            public void destroyPipeline(long handle) {}
        };
        int[] baseWords = new int[18];
        baseWords[2] = 6; // GREATER_THAN_OR_EQUAL
        baseWords[3] = 0; // !writeDepth
        baseWords[4] = Float.floatToIntBits(10.0F);
        baseWords[5] = Float.floatToIntBits(1.0F);
        baseWords[8] = 1;
        baseWords[9] = NativeTexture.Format.RGBA8.ordinal();
        baseWords[10] = 15;
        baseWords[11] = 1;
        baseWords[12] = 6; // DST_COLOR
        baseWords[13] = 2; // SRC_COLOR
        baseWords[14] = 0; // ADD
        baseWords[15] = 1; // ONE
        baseWords[16] = 0; // ZERO
        baseWords[17] = 0; // ADD

        var pass = new LucioraPrograms.MaterialPass("luciora:glsl/crumbling1-test", "luciora:immediate", 0L);
        var program = new LucioraPrograms.Program("Default", Map.of(), Map.of(), 0, pass);
        var artifact = new ShaderProgramCache.Artifact(program, null, null);
        var derived = new CountDownLatch(1);
        var prewarmPrep = new LucioraPrograms.Preparation(
            "Default",
            baseWords,
            List.of(),
            List.of(),
            null,
            null,
            true,
            pass,
            () -> {
                derived.countDown();
                return artifact;
            },
            true);

        // Unproven preparation (crumblingOverlay=false) must veto with UNSUPPORTED_BLEND.
        var unprovenPrep = new LucioraPrograms.Preparation("Default", baseWords, List.of(), List.of(), null, null, false, pass, () -> artifact, false);
        try (var prewarmer = new CanvasPrewarmer(1, 8)) {
            var scope = prewarmer.currentScope();
            var unproven = LucioraPipeline.createForTest(crumblingPipeline, unprovenPrep, 10L, 0L, null, linearOps, prewarmer, scope);
            assertEquals(CanvasVetoReason.UNSUPPORTED_BLEND, unproven.wrapVeto());
            unproven.close();

            var proven = LucioraPipeline.createForTest(crumblingPipeline, prewarmPrep, 11L, 0L, null, linearOps, prewarmer, scope);
            assertEquals(CanvasVetoReason.NONE, proven.wrapVeto());
            assertTrue(proven.crumblingOverlay);
            assertTrue(derived.await(5L, TimeUnit.SECONDS));
            long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5L);
            while (prewarmer.drainCompleted(() -> true) == 0 && System.nanoTime() < deadline) {
                Thread.onSpinWait();
            }
            long handle = proven.linear(false);
            assertTrue(handle >= 901L);
            int[] words = capturedWords.get();
            assertNotNull(words);
            assertEquals(27, words.length);
            assertEquals(2, words[8]);
            // Depth state preserved (GEQUAL, !writeDepth, bias 10.0 / 1.0).
            assertEquals(6, words[2]);
            assertEquals(0, words[3]);
            assertEquals(Float.floatToIntBits(10.0F), words[4]);
            assertEquals(Float.floatToIntBits(1.0F), words[5]);
            // Target 0 (hdrColor RGBA16F): RGB Zero*Src + SrcColor*DstColor, Alpha Zero*Src + One*DstAlpha.
            assertEquals(NativeTexture.Format.RGBA16F.ordinal(), words[9]);
            assertEquals(15, words[10]);
            assertEquals(1, words[11]);
            assertEquals(0, words[12]); // ZERO
            assertEquals(2, words[13]); // SRC_COLOR
            assertEquals(0, words[14]); // ADD
            assertEquals(0, words[15]); // ZERO
            assertEquals(1, words[16]); // ONE
            assertEquals(0, words[17]); // ADD
            // Target 1 (reactive R8): BlendOp::Max preserving higher existing reactivity.
            assertEquals(NativeTexture.Format.R8.ordinal(), words[18]);
            assertEquals(1, words[19]);
            assertEquals(1, words[20]);
            assertEquals(1, words[21]); // ONE
            assertEquals(1, words[22]); // ONE
            assertEquals(4, words[23]); // MAX
            assertEquals(1, words[24]); // ONE
            assertEquals(1, words[25]); // ONE
            assertEquals(4, words[26]); // MAX
            proven.close();
        }
    }

    private static GpuBuffer dummyBuffer() {
        return (GpuBuffer) Proxy.newProxyInstance(
            CanvasPolicyTest.class.getClassLoader(),
            new Class<?>[]{GpuBuffer.class},
            (proxy, method, args) -> switch (method.getName()) {
                case "size" -> 4096L;
                case "usage" -> GpuBuffer.USAGE_UNIFORM | GpuBuffer.USAGE_COPY_DST;
                case "isClosed" -> false;
                default -> throw new AssertionError(method);
            });
    }

    @Test
    void unmanagedCanvasSerializesDomainAlphaAndSemanticMetadataForAllDraws() throws Exception {
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var pass = worldPass(color, depth);
        var projection = new GpuBufferSlice(null, 0, 64);

        var opaqueSpec = new TestRenderPipeline("minecraft:pipeline/solid_block", new ColorTargetState(Optional.empty(), 15));
        var glassSpec = new TestRenderPipeline("minecraft:pipeline/translucent_glass", new ColorTargetState(BlendFunction.TRANSLUCENT));
        var crumblingSpec = vanillaCrumblingPipeline();

        var nextHandle = new AtomicInteger(1000);
        var linearOps = new LucioraPipeline.LinearPipelineOps() {
            @Override
            public long registerMaterialPipeline(NativeProgram pack, String shader, String mode, String program, long mask, int[] words) {
                return nextHandle.incrementAndGet();
            }

            @Override
            public void destroyPipeline(long handle) {}
        };
        int[] baseWords = new int[18];
        baseWords[8] = 1;
        baseWords[9] = NativeTexture.Format.RGBA8.ordinal();
        baseWords[10] = 15;
        var passInfo = new LucioraPrograms.MaterialPass("luciora:glsl/test", "luciora:immediate", 0L);
        var program = new LucioraPrograms.Program("Default", Map.of(), Map.of(), 0, passInfo);
        var artifact = new ShaderProgramCache.Artifact(program, null, null);
        var ordinaryPrep = new LucioraPrograms.Preparation("Default", baseWords, List.of(), List.of(), null, null, true, passInfo, () -> artifact, false);
        var crumblingPrep = new LucioraPrograms.Preparation("Default", baseWords, List.of(), List.of(), null, null, true, passInfo, () -> artifact, true);

        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});
        try (var prewarmer = new CanvasPrewarmer(1, 8);
             var tape = new CommandTape(null, null)) {
            var scope = prewarmer.currentScope();
            var opaquePipe = LucioraPipeline.createForTest(opaqueSpec, ordinaryPrep, 10L, 0L, null, linearOps, prewarmer, scope);
            var glassPipe = LucioraPipeline.createForTest(glassSpec, ordinaryPrep, 20L, 0L, null, linearOps, prewarmer, scope);
            var crumblingPipe = LucioraPipeline.createForTest(crumblingSpec, crumblingPrep, 30L, 0L, null, linearOps, prewarmer, scope);
            assertEquals(0, opaquePipe.alphaMode);
            assertEquals(2, glassPipe.alphaMode);
            assertEquals(2, crumblingPipe.alphaMode);
            assertTrue(crumblingPipe.crumblingOverlay);

            long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5L);
            while ((opaquePipe.linear(false) == 0L || glassPipe.linear(false) == 0L || crumblingPipe.linear(false) == 0L)
                && System.nanoTime() < deadline) {
                prewarmer.drainCompleted(() -> true);
                Thread.onSpinWait();
            }
            long opaqueLin = opaquePipe.linear(false);
            long glassLin = glassPipe.linear(false);
            long crumblingLin = crumblingPipe.linear(false);
            assertTrue(opaqueLin > 1000L && glassLin > 1000L && crumblingLin > 1000L);

            tape.canvas(color.textureView().texture(), depth.textureView().texture(), projection);
            var canvasField = CommandTape.class.getDeclaredField("canvas");
            canvasField.setAccessible(true);
            var policy = (CanvasPolicy) canvasField.get(tape);
            var storageField = CommandTape.class.getDeclaredField("storage");
            storageField.setAccessible(true);
            var storage = (CommandTape.Storage) storageField.get(tape);
            var rasterOpenField = CommandTape.class.getDeclaredField("rasterOpen");
            rasterOpenField.setAccessible(true);

            long passOffset = storage.commands.reserve(8);
            storage.commands.contents().set(JAVA_INT, passOffset, 12);
            policy.begin(pass, passOffset, false);
            rasterOpenField.setBoolean(tape, true);

            // Emit all 3 draws with managedWorldMode = false (unmanaged Titan canvas).
            long opaqueMarkPos = storage.commands.position();
            tape.beginDraw(opaquePipe, false, 0, 0, 6, 1, 0, 0, 0, 0, 0, 64, 64, 0, new byte[0], 0, null, false);
            long glassMarkPos = storage.commands.position();
            tape.beginDraw(glassPipe, false, 0, 0, 6, 1, 0, 0, 0, 0, 0, 64, 64, 0, new byte[0], 0, null, false);
            long crumblingMarkPos = storage.commands.position();
            tape.beginDraw(crumblingPipe, false, 0, 0, 6, 1, 0, 0, 0, 0, 0, 64, 64, 0, new byte[0], 0, null, false);
            rasterOpenField.setBoolean(tape, false);

            var bytes = storage.commands.contents();
            // Every draw inside an unmanaged canvas MUST emit Opcode::Domain (27) with accurate semantic + alphaMode!
            assertEquals(27, bytes.get(JAVA_INT, opaqueMarkPos));
            assertEquals(0 | (0 << 8), bytes.get(JAVA_INT, opaqueMarkPos + 28));
            assertEquals(27, bytes.get(JAVA_INT, glassMarkPos));
            assertEquals(0 | (2 << 8), bytes.get(JAVA_INT, glassMarkPos + 28));
            assertEquals(27, bytes.get(JAVA_INT, crumblingMarkPos));
            assertEquals(5 | (2 << 8), bytes.get(JAVA_INT, crumblingMarkPos + 28));

            policy.finish(bytes);
            assertEquals(CanvasVetoReason.NONE, policy.vetoReason());
            assertEquals(28, bytes.get(JAVA_INT, passOffset));
            // Verify patched linear handles and SAFE_CANVAS_WRAP capabilities for all three draws.
            assertEquals(opaqueLin, bytes.get(JAVA_LONG, opaqueMarkPos + 64 + 8));
            assertEquals(glassLin, bytes.get(JAVA_LONG, glassMarkPos + 64 + 8));
            assertEquals(crumblingLin, bytes.get(JAVA_LONG, crumblingMarkPos + 64 + 8));
            assertEquals(Capabilities.SAFE_CANVAS_WRAP, bytes.get(JAVA_INT, opaqueMarkPos + 24));
            assertEquals(Capabilities.SAFE_CANVAS_WRAP, bytes.get(JAVA_INT, glassMarkPos + 24));
            assertEquals(Capabilities.SAFE_CANVAS_WRAP, bytes.get(JAVA_INT, crumblingMarkPos + 24));

            opaquePipe.close();
            glassPipe.close();
            crumblingPipe.close();
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }

    @Test
    void canvasPolicyVetoesWhenCrumblingTextureOrOverlappingBufferMutatesAfterDraw() {
        var color = attachment(GpuFormat.RGBA8_UNORM);
        var depth = attachment(GpuFormat.D32_FLOAT);
        var pass = worldPass(color, depth);
        var crackTex = attachment(GpuFormat.RGBA8_UNORM);
        var otherTex = attachment(GpuFormat.RGBA8_UNORM);
        var offscreenWritingCrack = new RenderPassDescriptor(
            () -> "offscreen",
            RenderPassLayout.simple("offscreen", GpuFormat.RGBA8_UNORM),
            List.of(crackTex),
            null);
        var ubo = dummyBuffer();
        var otherBuf = dummyBuffer();
        var projection = new GpuBufferSlice(null, 0, 64);
        var previousSink = LucioraDiagnostics.register((warning, message, cause) -> {});
        try {
            // 1. Writes BEFORE crumbling draw, unrelated textures, and non-overlapping buffer slices MUST NOT veto.
            try (var commands = new CommandTape.Stream(128)) {
                var policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
                policy.textureWrite(crackTex.textureView().texture(), "uploadTexture");
                policy.bufferWrite(ubo, 64L, 128L, "writeBuffer");
                policy.begin(pass, commands.reserve(8), false);
                policy.trackCrumblingTexture(crackTex.textureView().texture());
                policy.trackCrumblingBuffer(ubo, 64L, 128L);
                policy.textureWrite(otherTex.textureView().texture(), "uploadTexture");
                policy.bufferWrite(ubo, 0L, 64L, "writeBuffer");
                policy.bufferWrite(ubo, 192L, 64L, "writeBuffer");
                policy.bufferWrite(otherBuf, 64L, 128L, "writeBuffer");
                policy.finish(commands.contents());
                assertEquals(CanvasVetoReason.NONE, policy.vetoReason());
            }

            // 2. Texture upload overwriting crumbling draw's texture AFTER draw MUST veto with RESOURCE_HAZARD.
            try (var commands = new CommandTape.Stream(128)) {
                var policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
                policy.begin(pass, commands.reserve(8), false);
                policy.trackCrumblingTexture(crackTex.textureView().texture());
                policy.textureWrite(crackTex.textureView().texture(), "uploadTexture");
                policy.finish(commands.contents());
                assertEquals(CanvasVetoReason.RESOURCE_HAZARD, policy.vetoReason());
                assertTrue(policy.vetoDetail().contains("uploadTexture"));
            }

            // 3. Offscreen render pass writing into crumbling draw's texture AFTER draw MUST veto with RESOURCE_HAZARD.
            try (var commands = new CommandTape.Stream(128)) {
                var policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
                policy.begin(pass, commands.reserve(8), false);
                policy.trackCrumblingTexture(crackTex.textureView().texture());
                policy.begin(offscreenWritingCrack, commands.reserve(8), false);
                policy.finish(commands.contents());
                assertEquals(CanvasVetoReason.RESOURCE_HAZARD, policy.vetoReason());
                assertTrue(policy.vetoDetail().contains("offscreen render pass"));
            }

            // 4. Overlapping buffer write overwriting crumbling draw's uniform/vertex range AFTER draw MUST veto.
            try (var commands = new CommandTape.Stream(128)) {
                var policy = new CanvasPolicy(color.textureView().texture(), depth.textureView().texture(), projection);
                policy.begin(pass, commands.reserve(8), false);
                policy.trackCrumblingBuffer(ubo, 64L, 128L);
                policy.bufferWrite(ubo, 128L, 128L, "writeBuffer");
                policy.finish(commands.contents());
                assertEquals(CanvasVetoReason.RESOURCE_HAZARD, policy.vetoReason());
                assertTrue(policy.vetoDetail().contains("writeBuffer"));
            }
        } finally {
            WorldScene.canvasMode(false);
            LucioraDiagnostics.register(previousSink);
        }
    }
}
