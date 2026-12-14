package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import com.google.gson.JsonParser;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.device.GpuDeviceLossException;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import dev.luciora.diagnostics.LucioraTelemetry;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.concurrent.atomic.AtomicLong;
import java.util.function.Consumer;
import java.util.function.ObjLongConsumer;
/** Owner-thread frontend for the renderer and its asynchronous submission stream. */
public final class NativeRenderer implements AutoCloseable {
    public static final int WORLD_FRAME_BYTES = 240;
    public static final int WORLD_VOLUME_BYTES = (7 * 7 * 7 * (128 + 64 + 2) + 8 * 25 + 5) * Integer.BYTES;
    public static final int WORLD_DETAIL_COUNT_OFFSET = WORLD_VOLUME_BYTES - (7 * 7 * 7 + 5) * Integer.BYTES;
    public static final int WORLD_REFLECTION_FACE_WORDS = 3;
    public static final int WATER_SECTION_BYTES = (512 + 64 + 64 + 4) * Integer.BYTES;
    public static final int WORLD_PART_BYTES = 64;
    public static final int WORLD_LIGHT_BYTES = 32;
    public static final int WORLD_LIGHT_BLACKBODY = 1 << 10;
    public static final int WORLD_LIGHT_ORIENTED = 1 << 11;
    public static final int WORLD_LIGHT_DISK_SEED_MASK = 0x0ffff000;
    /** Renderer creation policy; auto requires native multi-record indirect and nonzero firstInstance. */
    public enum SubmissionMode {
        AUTO(0, "auto"),
        DIRECT(1, "direct"),
        INDIRECT(2, "indirect");

        private final int flags;
        private final String propertyValue;

        SubmissionMode(int flags, String propertyValue) {
            this.flags = flags;
            this.propertyValue = propertyValue;
        }

        int flags() {
            return flags;
        }

        public String propertyValue() {
            return propertyValue;
        }

        public static SubmissionMode fromProperty(String value) {
            return switch (value) {
                case "auto" -> AUTO;
                case "direct" -> DIRECT;
                case "indirect" -> INDIRECT;
                default -> throw new IllegalArgumentException(
                    "Invalid luciora.terrain.submission='" + value + "'; expected auto, direct or indirect");
            };
        }
    }

    public static final int RGSS = 1, IMPROVED_TRANSPARENCY = 4, WIREFRAME = 128, REUSE_VISIBLE = 256, REUSE_INSTANCES = 512, INSTANCE_POOL = 1024, TERRAIN_CASTERS = 262144;
    public record SurfaceState(int width, int height, int flags, int backBufferCount, int minimumIntervalUs) {
        public SurfaceState(int width, int height, int flags, int backBufferCount) {
            this(width, height, flags, backBufferCount, 0);
        }
        public SurfaceState(int width, int height, int flags) {
            this(width, height, flags, 0);
        }
        public boolean requestsPacing() {
            return (flags & DISABLE_PACING) == 0 && (flags & (VSYNC | LOW_LATENCY | REFLEX | REFLEX_BOOST)) != 0;
        }
        void writeTo(MemorySegment memory, long offset) {
            memory.set(JAVA_INT, offset, width);
            memory.set(JAVA_INT, offset + 4, height);
            memory.set(JAVA_INT, offset + 8, flags);
            memory.set(JAVA_INT, offset + 12, backBufferCount);
            memory.set(JAVA_INT, offset + 16, minimumIntervalUs);
        }
        public static final int DISPLAY_CHANGED = 512;
        public static final int LOW_LATENCY = 32, DISABLE_PACING = 64, REFLEX = 128, REFLEX_BOOST = 256;
        public static final int VISIBLE = 1, VSYNC = 2, ALLOW_TEARING = 4, RECREATE = 8, HIDDEN = 16;
    }

    public record Progress(long consumed, long submitted, long completed, long presented, int flags) {
        static Progress read(MemorySegment memory, long offset) {
            return new Progress(memory.get(JAVA_LONG, offset), memory.get(JAVA_LONG, offset + 8),
                                memory.get(JAVA_LONG, offset + 16), memory.get(JAVA_LONG, offset + 24), memory.get(JAVA_INT, offset + 32));
        }
    }
    public record SubmitResult(long sequence, boolean success, Progress progress) {
        public boolean deviceLost() {
            return (progress.flags() & 1) != 0;
        }
    }
    public record WaitResult(long completedSequence, boolean success, boolean deviceLost) {}
    /** Owner-thread lease on one native submission result, including across reentrant callbacks. */
    public final class PendingSubmit implements AutoCloseable {
        private final MemorySegment result = MemorySegment.ofArray(new long[NativeBindings.SUBMIT_BYTES / Long.BYTES]);
        private boolean success, leased;
        private PendingSubmit() {}
        public long sequence() {
            return result.get(JAVA_LONG, 0);
        }
        public boolean success() {
            return success;
        }
        public SubmitResult snapshot() {
            return new SubmitResult(sequence(), success, Progress.read(result, 8));
        }
        private long nativeEnqueueNs;
        public long nativeEnqueueNs() {
            return nativeEnqueueNs;
        }
        public void reclaimStorage() {
            long consumed = result.get(JAVA_LONG, 8);
            for (var batch : inFlightBatches) {
                if (batch.sequence > consumed)
                    break;
                if (batch.recordingStorage && batch.release != null) {
                    Runnable release = batch.release;
                    batch.release = null;
                    release.run();
                }
            }
        }
        public void publish() {
            syncWorkerState(result, 8);
            if (!success)
                throw new IllegalStateException("Frame packet rejected");
        }
        @Override
        public void close() {
            if (!leased)
                return;
            leased = false;
            if (!isClosed())
                freeSubmits.addFirst(this);
        }
    }
    public static class Frame {
        public long epoch = 1, outputSequence;
        public int flags, fadeNowMs, fadeDurationMs;
        public float[] projection = identity(), view = identity(), cameraFraction = new float[3], fogColor = new float[4], fogDistances = {1000, 2000, 1000, 2000};
        public int[] cameraBlock = new int[3];
        private static float[] identity() {
            return new float[] {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        }
    }
    private static final AtomicLong GENERATIONS = new AtomicLong();
    private final NativeRuntime owner;
    final NativeBindings bindings;
    private MemorySegment handle = MemorySegment.NULL;
    private long completedSequence;
    private boolean poisoned, terminalSettling;
    private long observedPresented;
    private final ArrayDeque<InFlightBatch> inFlightBatches = new ArrayDeque<>();
    private final ArrayDeque<PendingSubmit> freeSubmits = new ArrayDeque<>();
    private long consumedSequence, submittedSequence;
    private boolean dispatching;
    private int terminalFlags;
    private static final class InFlightBatch {
        long sequence;
        boolean recordingStorage;
        Runnable release, fail;
        List<Runnable> submitted, completed, recyclers;
    }
    public static final class BatchCallbacks {
        public final ArrayList<Runnable> submitted = new ArrayList<>(), completed = new ArrayList<>(), recyclers = new ArrayList<>();
        public void clear() {
            submitted.clear();
            completed.clear();
            recyclers.clear();
        }
    }

    private Runnable releaseAcquiredSurface;
    private final Set<NativeBuffer> buffers = new HashSet<>();
    private final List<NativeBuffer> writableBuffers = new ArrayList<>();
    private final Arena scratch = Arena.ofConfined();
    private final MemorySegment waitResult = scratch.allocate(NativeBindings.WAIT_BYTES, 8), batchDesc = scratch.allocate(NativeBindings.BATCH_BYTES, 8), submitResult = scratch.allocate(NativeBindings.SUBMIT_BYTES, 8);
    public static final int TELEMETRY_HEADER_BYTES = 240, GPU_PASS_BYTES = 48, GPU_PASS_CAPACITY = 96;
    public static final int TELEMETRY_BYTES = TELEMETRY_HEADER_BYTES + GPU_PASS_BYTES * GPU_PASS_CAPACITY;
    private static final int TELEMETRY_CAPACITY = 32;
    private final MemorySegment telemetryCount = scratch.allocate(JAVA_INT);
    private MemorySegment telemetry;
    final MemorySegment bufferDesc = scratch.allocate(24, 8), bufferResult = scratch.allocate(16, 8);
    private final MemorySegment pacingState = scratch.allocate(20, 4), pacingResult = scratch.allocate(16, 8);
    private long latencyFrameId;
    public enum LatencyMarker {
        SIMULATION_END(1),
        INPUT_SAMPLE(6),
        TRIGGER_FLASH(7);
        private final int wire;
        LatencyMarker(int wire) {
            this.wire = wire;
        }
    }
    private final Records dirtyRanges = new Records(24);

    private static final class Records implements AutoCloseable {
        final int stride;
        Arena arena;
        MemorySegment memory;
        int capacity, lowUse;
        Records(int stride) {
            this.stride = stride;
        }
        MemorySegment reserve(int count) {
            if (count <= capacity / 4 && capacity > 4)
                ++lowUse;
            else
                lowUse = 0;
            if (count > capacity || lowUse >= 120) {
                close();
                lowUse = 0;
                if (count == 0)
                    return MemorySegment.NULL;
                capacity = Math.max(4, Math.multiplyExact(Integer.highestOneBit(Math.max(count - 1, 1)), 2));
                arena = Arena.ofConfined();
                memory = arena.allocate((long)capacity * stride, 8);
            }
            return count == 0 ? MemorySegment.NULL : memory;
        }
        public void close() {
            if (arena != null)
                arena.close();
            arena = null;
            memory = null;
            capacity = 0;
        }
    }
    private NativeSurface attachedSurface;
    private final NativeShaderPack initialSrpPack;
    private volatile Boolean urpOit;
    private volatile boolean urpMotion = true;
    private volatile boolean urpWaterInteractions = true;
    private volatile boolean urpWaterReflections = true;
    private volatile boolean urpColoredShadows = true;
    private NativeRenderer(NativeRuntime owner, NativeBindings bindings, NativeShaderPack initialSrpPack) {
        this.owner = owner;
        this.bindings = bindings;
        this.initialSrpPack = initialSrpPack;
    }
    public NativeEnvironment.Backend backend() {
        return owner.backend();
    }
    public NativeShaderPack initialSrpPack() {
        return initialSrpPack;
    }
    static NativeRenderer create(NativeRuntime owner, NativeBindings bindings, MemorySegment runtime, NativeShaderPack defaultSrp, SubmissionMode submission) {
        var renderer = new NativeRenderer(owner, bindings, defaultSrp);
        try (var arena = Arena.ofConfined()) {
            var desc = arena.allocate(24, 8);
            desc.set(JAVA_INT, 0, 24);
            desc.set(JAVA_INT, 4, submission.flags());
            desc.set(ADDRESS, 8, defaultSrp.borrow(arena));
            desc.set(JAVA_LONG, 16, defaultSrp.size());
            var output = arena.allocate(ADDRESS);
            NativeBindings.call(bindings.createRenderer, "create renderer", runtime, desc, output);
            renderer.handle = output.get(ADDRESS, 0);
            return renderer;
        } catch (RuntimeException | Error failure) {
            renderer.scratch.close();
            throw failure;
        }
    }
    public void replaceShaderPacks(List<NativeShaderPack> packs) {
        checkOpen();
        try (var arena = Arena.ofConfined()) {
            var table = arena.allocate(16L * packs.size(), 8);
            for (int i = 0; i < packs.size(); ++i) {
                var pack = packs.get(i);
                table.set(ADDRESS, 16L * i, pack.borrow(arena));
                table.set(JAVA_LONG, 16L * i + 8, pack.size());
            }
            NativeBindings.call(bindings.replaceShaderPacks, "replace shader packs", handle, table, packs.size());
        }
    }

    public record DisplayStatus(int outputMode, boolean hdrSupported, float whiteNits, float peakNits,
                                float effectivePaperWhiteNits, float effectivePeakNits, float effectiveUiNits) {}

    public void setHdrConfig(int mode, int peakNits, int paperWhiteNits, int uiNits) {
        checkOpen();
        try (var arena = Arena.ofConfined()) {
            var config = arena.allocate(16, 4);
            config.set(JAVA_INT, 0, mode);
            config.set(JAVA_FLOAT, 4, peakNits);
            config.set(JAVA_FLOAT, 8, paperWhiteNits);
            config.set(JAVA_FLOAT, 12, uiNits);
            NativeBindings.call(bindings.setHdrConfig, "configure HDR", handle, config);
        }
    }

    public DisplayStatus displayStatus() {
        checkOpen();
        try (var arena = Arena.ofConfined()) {
            var status = arena.allocate(28, 4);
            NativeBindings.call(bindings.getDisplayStatus, "query display", handle, status);
            return new DisplayStatus(status.get(JAVA_INT, 0), status.get(JAVA_INT, 4) != 0, status.get(JAVA_FLOAT, 8),
                                     status.get(JAVA_FLOAT, 12), status.get(JAVA_FLOAT, 16), status.get(JAVA_FLOAT, 20), status.get(JAVA_FLOAT, 24));
        }
    }

    public void configureWorldRenderer(String id, String json) {
        checkOpen();
        if (id.indexOf('\0') >= 0 || json.indexOf('\0') >= 0)
            throw new IllegalArgumentException("Embedded NUL in renderer configuration");
        try (var arena = Arena.ofConfined()) {
            NativeBindings.call(bindings.configureWorldRenderer, "configure world renderer", handle, arena.allocateFrom(id), arena.allocateFrom(json));
        }
        // The collector must select the matching Minecraft queues before any pipeline is bound.
        if ("luciora:urp".equals(id)) {
            var settings = JsonParser.parseString(json).getAsJsonObject();
            urpColoredShadows = !settings.has("coloredShadows") || settings.get("coloredShadows").getAsBoolean();
            urpWaterReflections = !settings.has("waterReflections") || settings.get("waterReflections").getAsBoolean();
            urpWaterInteractions = !settings.has("waterInteractions") || settings.get("waterInteractions").getAsBoolean();
            String debug = settings.has("debugView") ? settings.get("debugView").getAsString() : "off";
            urpMotion = switch (debug) {
                case "motionVectors", "reactiveMask" -> true;
                case "off" -> (!settings.has("antiAliasing") || settings.get("antiAliasing").getAsBoolean()) &&
                    (!settings.has("temporalAntiAliasing") || settings.get("temporalAntiAliasing").getAsBoolean());
                default -> false;
            };
            var mode = settings.get("translucencyMode");
            urpOit = mode == null || "auto".equals(mode.getAsString()) ? null : Boolean.valueOf("tiled_oit".equals(mode.getAsString()));
        }
    }

    public boolean urpColoredShadows() {
        return urpColoredShadows;
    }

    public boolean urpWaterReflections() {
        return urpWaterReflections;
    }

    public boolean urpWaterInteractions() {
        return urpWaterInteractions;
    }

    public boolean urpMotion() {
        return urpMotion;
    }

    public boolean urpUsesOit(boolean gameSetting) {
        var policy = urpOit;
        return policy == null ? gameSetting : policy;
    }

    public void setActiveWorldRenderer(String id) {
        checkOpen();
        if (id.indexOf('\0') >= 0)
            throw new IllegalArgumentException("Embedded NUL in renderer ID");
        try (var arena = Arena.ofConfined()) {
            NativeBindings.call(bindings.setActiveWorldRenderer, "select world renderer", handle, arena.allocateFrom(id));
        }
    }

    /** Registers the staged shader definition, keeping this version available through later pack replacements. */
    public NativeMaterial registerMaterial(String shaderId) {
        checkOpen();
        if (shaderId.isEmpty() || shaderId.indexOf('\0') >= 0)
            throw new IllegalArgumentException("Invalid material shader ID");
        try (var arena = Arena.ofConfined()) {
            var out = arena.allocate(JAVA_LONG);
            NativeBindings.call(bindings.registerMaterial, "register material", handle, arena.allocateFrom(shaderId), out);
            return new NativeMaterial(this, out.get(JAVA_LONG, 0));
        }
    }

    void destroyMaterial(long id) {
        checkThread();
        if (!isClosed())
            NativeBindings.call(bindings.destroyMaterial, "destroy material", handle, id);
    }

    public void attachSurface(NativeSurface surface, Runnable releaseAcquired) {
        checkOpen();
        if (attachedSurface != null)
            throw new IllegalStateException("Renderer already has an attached surface");
        try (var arena = Arena.ofConfined()) {
            var descriptor = arena.allocate(24, 8);
            surface.write(descriptor);
            NativeBindings.call(bindings.attachSurface, "attach surface", handle, descriptor);
        }
        attachedSurface = surface;
        releaseAcquiredSurface = releaseAcquired;
    }

    public void detachSurface() {
        checkThread();
        if (attachedSurface == null)
            return;
        NativeBindings.call(bindings.detachSurface, "detach surface", handle);
        attachedSurface = null;
        releaseAcquiredSurface = null;
    }

    public NativeTexture createTexture(int width, int height, int mips, NativeTexture.Format format) {
        return createTexture(width, height, mips, 1, format);
    }
    public NativeTexture createTexture(int width, int height, int mips, int layers, NativeTexture.Format format) {
        return createTexture(width, height, mips, layers, format, 0);
    }
    public NativeTexture createTexture(int width, int height, int mips, int layers, NativeTexture.Format format, int flags) {
        int usage = NativeTexture.USAGE_COPY_DST | NativeTexture.USAGE_TEXTURE_BINDING;
        if ((flags & NativeTexture.ATTACHMENT) != 0)
            usage |= NativeTexture.USAGE_RENDER_ATTACHMENT;
        if ((flags & NativeTexture.READBACK) != 0)
            usage |= NativeTexture.USAGE_COPY_SRC;
        if ((flags & NativeTexture.CUBE) != 0)
            usage |= NativeTexture.USAGE_CUBEMAP_COMPATIBLE;
        return createTexture(width, height, mips, layers, format, flags, usage, "");
    }
    public NativeTexture createTexture(String label, int usage, GpuFormat format, int width, int height, int layers, int mips) {
        if (usage == 0 || (usage & ~31) != 0)
            throw new IllegalArgumentException("Invalid texture usage");
        int flags = ((usage & NativeTexture.USAGE_RENDER_ATTACHMENT) != 0 ? NativeTexture.ATTACHMENT : 0) |
                    ((usage & NativeTexture.USAGE_COPY_SRC) != 0 ? NativeTexture.READBACK : 0) |
                    ((usage & NativeTexture.USAGE_CUBEMAP_COMPATIBLE) != 0 ? NativeTexture.CUBE : 0);
        return createTexture(width, height, mips, layers, NativeTexture.Format.from(format), flags, usage, label);
    }
    private NativeTexture createTexture(int width, int height, int mips, int layers, NativeTexture.Format format, int flags, int usage, String label) {
        checkOpen();
        try (var arena = Arena.ofConfined()) {
            var desc = arena.allocate(32, 4);
            desc.set(JAVA_INT, 0, 32);
            desc.set(JAVA_INT, 4, width);
            desc.set(JAVA_INT, 8, height);
            desc.set(JAVA_INT, 12, mips);
            desc.set(JAVA_INT, 16, Objects.requireNonNull(format).ordinal());
            desc.set(JAVA_INT, 20, layers);
            desc.set(JAVA_INT, 24, flags);
            var out = arena.allocate(JAVA_LONG);
            NativeBindings.call(bindings.createTexture, "create texture", handle, desc, out);
            return new NativeTexture(this, out.get(JAVA_LONG, 0), width, height, mips, layers, format, flags, usage, label);
        }
    }
    void uploadTexture(MemorySegment descriptor) {
        checkOpen();
        NativeBindings.call(bindings.uploadTexture, "upload texture", handle, descriptor);
    }
    void destroyTexture(long id) {
        owner.checkOpen();
        NativeBindings.call(bindings.destroyTexture, "destroy texture", handle, id);
    }
    public int upsertModelMesh(int meshId, byte[] vertices, int vertexCount, int indexCount) {
        checkOpen();
        if (meshId < 16 || vertices == null || vertices.length == 0)
            throw new IllegalArgumentException("Invalid model mesh upsert");
        try (var arena = Arena.ofConfined()) {
            var nativeBytes = arena.allocateFrom(JAVA_BYTE, vertices);
            return upsertModelMesh(meshId, nativeBytes, vertexCount, indexCount);
        }
    }
    public int upsertModelMesh(int meshId, MemorySegment vertices, int vertexCount, int indexCount) {
        checkOpen();
        if (meshId < 16 || vertices == null || !vertices.isNative() || vertices.byteSize() <= 0 || vertices.byteSize() > Integer.MAX_VALUE)
            throw new IllegalArgumentException("Invalid native model mesh upsert");
        try (var arena = Arena.ofConfined()) {
            var page = arena.allocate(JAVA_INT);
            NativeBindings.call(bindings.upsertModelMesh, "upsert model mesh", handle, meshId, vertices, (int)vertices.byteSize(), vertexCount, indexCount, page);
            return page.get(JAVA_INT, 0);
        }
    }
    public void removeModelMesh(int meshId) {
        checkThread();
        if (meshId < 16)
            throw new IllegalArgumentException("Invalid model mesh id");
        if (!isClosed())
            NativeBindings.call(bindings.removeModelMesh, "remove model mesh", handle, meshId);
    }
    public boolean waitPacing(SurfaceState surface, long timeoutNs) {
        checkOpen();
        surface.writeTo(pacingState, 0);
        NativeBindings.call(bindings.waitPacing, "wait for presentation", handle, pacingState, timeoutNs, pacingResult);
        latencyFrameId = (surface.flags() & (SurfaceState.REFLEX | SurfaceState.REFLEX_BOOST)) != 0 ? pacingResult.get(JAVA_LONG, 0) : 0;
        return (pacingResult.get(JAVA_INT, 8) & 1) != 0;
    }
    public void markLatency(LatencyMarker marker) {
        if (latencyFrameId == 0)
            return;
        NativeBindings.call(bindings.markLatency, "mark latency", handle, latencyFrameId, marker.wire);
        if (marker == LatencyMarker.SIMULATION_END)
            latencyFrameId = 0;
    }
    public static long nextFrameId() {
        return GENERATIONS.incrementAndGet();
    }
    public long nextEpoch() {
        checkOpen();
        return GENERATIONS.incrementAndGet();
    }
    private final Map<RenderPassLayout, Long> passLayouts = new HashMap<>();

    public long passLayout(RenderPassLayout layout) {
        checkOpen();
        if (layout.subpasses().size() == 1 && layout.subpass(0).inputAttachments().isEmpty())
            return 0;
        return passLayouts.computeIfAbsent(layout, this::createPassLayout);
    }

    private static MemorySegment attachmentRefs(Arena arena, List<Byte> slots) {
        if (slots.isEmpty())
            return MemorySegment.NULL;
        var refs = arena.allocate(16L * slots.size(), 4);
        for (int i = 0; i < slots.size(); i++)
            refs.set(JAVA_INT, 16L * i, slots.get(i));
        return refs;
    }

    private long createPassLayout(RenderPassLayout layout) {
        try (var arena = Arena.ofConfined()) {
            var formats = layout.attachmentFormats();
            var attachments = arena.allocate(8L * formats.size(), 4);
            for (int i = 0; i < formats.size(); ++i) {
                attachments.set(JAVA_INT, 8L * i, NativeTexture.Format.from(formats.get(i)).ordinal());
                attachments.set(JAVA_INT, 8L * i + 4, 1);
            }
            var stages = arena.allocate(64L * layout.subpasses().size(), 8);
            for (var subpass : layout.subpasses()) {
                long at = 64L * subpass.index();
                stages.set(ADDRESS, at, attachmentRefs(arena, subpass.colorAttachments()));
                stages.set(ADDRESS, at + 16, attachmentRefs(arena, subpass.inputAttachments()));
                stages.set(JAVA_INT, at + 32, subpass.colorAttachments().size());
                stages.set(JAVA_INT, at + 36, subpass.inputAttachments().size());
                stages.set(JAVA_INT, at + 48, subpass.depthStencilAttachment());
            }
            var desc = arena.allocate(32, 8);
            desc.set(JAVA_INT, 0, 32);
            desc.set(ADDRESS, 8, attachments);
            desc.set(JAVA_INT, 16, formats.size());
            desc.set(JAVA_INT, 20, layout.subpasses().size());
            desc.set(ADDRESS, 24, stages);
            var out = arena.allocate(JAVA_LONG);
            NativeBindings.call(bindings.createPassLayout, "create render pass layout", handle, desc, out);
            return out.get(JAVA_LONG, 0);
        }
    }

    public long registerMaterialPipeline(NativeMaterial material, String mode, String variant, long mask, int[] words) {
        Objects.requireNonNull(material);
        return registerPipeline(variant, words, material, null, mode, variant, mask, null);
    }

    public long registerMaterialPipeline(NativeShaderPack source, String shader, String mode, String variant, long mask, int[] words) {
        return registerMaterialPipeline(source, shader, mode, variant, mask, words, null);
    }

    public long registerMaterialPipeline(NativeShaderPack source, String shader, String mode, String variant, long mask, int[] words,
                                         RenderPassLayout.Subpass subpass) {
        return registerPipeline(shader, words, null, Objects.requireNonNull(source), mode, variant, mask, subpass);
    }

    private long registerPipeline(String program, int[] words, NativeMaterial material, NativeShaderPack source, String mode, String variant,
                                  long mask, RenderPassLayout.Subpass subpass) {
        checkOpen();
        try (var arena = Arena.ofConfined()) {
            var desc = arena.allocate(96, 8);
            var out = arena.allocate(JAVA_LONG);
            desc.set(JAVA_INT, 0, 96);
            if (subpass != null) {
                desc.set(JAVA_INT, 36, subpass.index());
                desc.set(JAVA_LONG, 88, passLayout(subpass.renderPassLayout()));
            }
            desc.set(JAVA_LONG, 56, material == null ? 0 : material.recordingHandle(this));
            desc.set(ADDRESS, 64, arena.allocateFrom(mode));
            desc.set(ADDRESS, 72, arena.allocateFrom(variant));
            desc.set(JAVA_LONG, 80, mask);
            desc.set(JAVA_INT, 4, words.length);
            if (source != null && source != initialSrpPack) {
                var pack = source.borrow(arena);
                desc.set(ADDRESS, 40, pack);
                desc.set(JAVA_LONG, 48, source.size());
                if (subpass != null && !subpass.inputAttachments().isEmpty()) {
                    var reflected = source.reflection(program, mode, mask, variant, backend());
                    if (reflected.pixelLocalWordCount() != 0) {
                        desc.set(ADDRESS, 24, reflected.pixelLocalWords(pack));
                        desc.set(JAVA_INT, 32, reflected.pixelLocalWordCount());
                    }
                }
            }
            desc.set(ADDRESS, 8, arena.allocateFrom(program));
            desc.set(ADDRESS, 16, arena.allocateFrom(JAVA_INT, words));
            NativeBindings.call(bindings.registerPipeline, "register pipeline", handle, desc, out);
            return out.get(JAVA_LONG, 0);
        }
    }
    public void destroyPipeline(long id) {
        checkThread();
        if (!isClosed())
            NativeBindings.call(bindings.destroyPipeline, "destroy pipeline", handle, id);
    }
    public NativeBuffer createBuffer(int usage, long size, ByteBuffer initial, NativeBuffer.StagingWriter stagingWriter) {
        checkOpen();
        if ((usage & ~1023) != 0)
            throw new IllegalArgumentException("Invalid public buffer usage");
        return allocateBuffer(usage, size, initial, stagingWriter, NativeBuffer.WriteSource.HOST_SHADOW);
    }
    public NativeBuffer createFenceRotatedBuffer(int usage, long size, NativeBuffer.StagingWriter stagingWriter, NativeBuffer.WriteSource source) {
        checkOpen();
        if ((usage & ~1023) != 0)
            throw new IllegalArgumentException("Invalid rotating buffer usage");
        if ((usage & (NativeBuffer.USAGE_MAP_WRITE | NativeBuffer.USAGE_COPY_DST)) == NativeBuffer.USAGE_MAP_WRITE)
            usage |= 1024;
        return allocateBuffer(usage, size, null, stagingWriter, source);
    }
    private NativeBuffer allocateBuffer(int usage, long size, ByteBuffer initial, NativeBuffer.StagingWriter stagingWriter, NativeBuffer.WriteSource source) {
        var buffer = NativeBuffer.create(this, handle, usage, size, initial, stagingWriter, source);
        buffers.add(buffer);
        return buffer;
    }
    void bufferReleased(NativeBuffer buffer) {
        buffers.remove(buffer);
    }
    void destroyBuffer(long id) {
        owner.checkThread();
        if (!isClosed())
            NativeBindings.call(bindings.destroyBuffer, "destroy buffer", handle, id);
    }
    void trackWritable(NativeBuffer buffer) {
        writableBuffers.add(buffer);
    }
    public void trackBatch(long sequence, List<Runnable> submitted, List<Runnable> completed, List<Runnable> recyclers, Runnable release, Runnable fail) {
        enqueueBatch(sequence, submitted, completed, recyclers, release, fail);
    }
    /** Transfers these lists to the in-flight batch and returns empty lists for the next recording. */
    public BatchCallbacks trackBatch(long sequence, BatchCallbacks callbacks, Runnable release, Runnable fail) {
        enqueueBatch(sequence, callbacks.submitted, callbacks.completed, callbacks.recyclers, release, fail);
        inFlightBatches.getLast().recordingStorage = true;
        return new BatchCallbacks();
    }
    private void enqueueBatch(long sequence, List<Runnable> submitted, List<Runnable> completed, List<Runnable> recyclers, Runnable release, Runnable fail) {
        var batch = new InFlightBatch();
        batch.sequence = sequence;
        batch.release = release;
        batch.fail = fail;
        batch.submitted = submitted;
        batch.completed = completed;
        batch.recyclers = recyclers;
        inFlightBatches.addLast(batch);
    }
    private static Throwable collectFailure(Throwable first, Throwable next) {
        if (first == null)
            return next;
        if (first != next)
            first.addSuppressed(next);
        return first;
    }
    private static Throwable run(Runnable callback, Throwable failure) {
        try {
            callback.run();
        } catch (Throwable next) {
            return collectFailure(failure, next);
        }
        return failure;
    }
    private static Throwable runAll(List<Runnable> callbacks, Throwable failure) {
        for (int i = 0; i < callbacks.size(); i++)
            failure = run(callbacks.get(i), failure);
        callbacks.clear();
        return failure;
    }
    public void syncWorkerState(Progress p) {
        syncWorkerState(p.consumed(), p.submitted(), p.completed(), p.presented(), p.flags());
    }
    private void syncWorkerState(MemorySegment snapshot, long offset) {
        syncWorkerState(snapshot.get(JAVA_LONG, offset), snapshot.get(JAVA_LONG, offset + 8), snapshot.get(JAVA_LONG, offset + 16),
                        snapshot.get(JAVA_LONG, offset + 24), snapshot.get(JAVA_INT, offset + 32));
    }
    private void syncWorkerState(long consumed, long submitted, long completed, long presented, int flags) {
        if (poisoned)
            return;
        terminalFlags |= flags;
        terminalSettling = terminalFlags != 0;
        consumedSequence = Math.max(consumedSequence, consumed);
        submittedSequence = Math.max(submittedSequence, submitted);
        completedSequence = Math.max(completedSequence, completed);
        if (presented > observedPresented) {
            LucioraTelemetry.onPresentedFrames(presented - observedPresented);
            observedPresented = presented;
        }
        if (dispatching)
            return;
        dispatching = true;
        Throwable failure = null;
        try {
            // Callbacks may submit work or poll a newer snapshot. Restart at the head after dispatch.
            while (!inFlightBatches.isEmpty()) {
                InFlightBatch ready = null;
                for (var batch : inFlightBatches) {
                    if (batch.release != null && batch.sequence <= consumedSequence ||
                        batch.submitted != null && batch.sequence <= submittedSequence ||
                        batch.sequence <= completedSequence || terminalSettling) {
                        ready = batch;
                        break;
                    }
                }
                if (ready == null)
                    break;
                if (ready.release != null && ready.sequence <= consumedSequence) {
                    var release = ready.release;
                    ready.release = null;
                    failure = run(release, failure);
                }
                if (ready.submitted != null && ready.sequence <= submittedSequence) {
                    failure = runAll(ready.submitted, failure);
                    ready.submitted = null;
                }
                if (ready.sequence <= completedSequence || terminalSettling) {
                    inFlightBatches.removeFirst();
                    if (ready.sequence <= completedSequence)
                        failure = runAll(ready.completed, failure);
                    else
                        failure = run(ready.fail, failure);
                    failure = runAll(ready.recyclers, failure);
                }
            }
        } finally {
            dispatching = false;
        }
        if (terminalSettling) {
            poisoned = true;
            terminalSettling = false;
            if (releaseAcquiredSurface != null)
                releaseAcquiredSurface.run();
            Throwable cause = (terminalFlags & 1) != 0 ? new GpuDeviceLossException("Graphics device lost") : new IllegalStateException("Renderer submission failed");
            failure = collectFailure(failure, cause);
        }
        if (failure instanceof Error e)
            throw e;
        if (failure instanceof RuntimeException e)
            throw e;
        if (failure != null)
            throw new IllegalStateException("Completion callback failed", failure);
    }
    public void pollCompleted() {
        waitSubmit(0, 0, false);
    }
    public long createQueryPool(int count) {
        checkOpen();
        if (count <= 0)
            throw new IllegalArgumentException("Query pool must have a positive size");
        try (var arena = Arena.ofConfined()) {
            var id = arena.allocate(JAVA_LONG);
            NativeBindings.call(bindings.createQueryPool, "create query pool", handle, count, id);
            return id.get(JAVA_LONG, 0);
        }
    }
    public void destroyQueryPool(long id) {
        checkThread();
        if (!isClosed())
            NativeBindings.call(bindings.destroyQueryPool, "destroy query pool", handle, id);
    }
    public void syncQueryPool(long id, int first, int count, MemorySegment samples) {
        checkAlive();
        if (first < 0 || count < 0 || !samples.isNative() || samples.byteSize() < (long)count * 16)
            throw new IllegalArgumentException("Invalid query result slice");
        try {
            var result = waitResult;
            int status = (int)bindings.syncQueryPool.invokeExact(handle, id, first, count, samples, result);
            if (status != 0)
                throw new IllegalStateException("Invalid query pool or range");
            syncWorkerState(result, 0);
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException("Cannot sync query pool", failure);
        }
    }
    public SubmitResult submitFrame(MemorySegment commands, MemorySegment uploads, SurfaceState surface) {
        return submitFrame(commands, uploads, MemorySegment.NULL, surface, MemorySegment.NULL, false);
    }
    public SubmitResult submitFrame(MemorySegment commands, MemorySegment uploads, MemorySegment instanceUploads, SurfaceState surface, MemorySegment views, boolean measure) {
        var result = submitFrame(commands, uploads, instanceUploads, surface, views, measure, false);
        syncWorkerState(result.progress());
        return result;
    }
    public SubmitResult submitFrame(MemorySegment commands, MemorySegment uploads, MemorySegment instanceUploads, SurfaceState surface, MemorySegment views, boolean measure, boolean borrow) {
        return submitFrame(commands, uploads, instanceUploads, surface, views, measure, borrow, MemorySegment.NULL);
    }
    public SubmitResult submitFrame(MemorySegment commands, MemorySegment uploads, MemorySegment instanceUploads, SurfaceState surface,
                                    MemorySegment views, boolean measure, boolean borrow,
                                    MemorySegment queries) {
        try (var batch = enqueueFrame(commands, uploads, instanceUploads, surface, views, measure, borrow, queries)) {
            return batch.snapshot();
        }
    }
    public PendingSubmit enqueueFrame(MemorySegment commands, MemorySegment uploads, MemorySegment instanceUploads, SurfaceState surface,
                                      MemorySegment views, boolean measure, boolean borrow,
                                      MemorySegment queries) {
        return enqueueFrame(commands, uploads, instanceUploads, surface, views, measure, borrow, queries, MemorySegment.NULL);
    }
    public PendingSubmit enqueueFrame(MemorySegment commands, MemorySegment uploads, MemorySegment instanceUploads, SurfaceState surface,
                                      MemorySegment views, boolean measure, boolean borrow,
                                      MemorySegment queries, MemorySegment worlds) {
        checkOpen();
        if (surface != null && attachedSurface == null)
            throw new IllegalArgumentException("Invalid submit surface");
        if (views.byteSize() % NativeFrameBuffer.BYTE_SIZE != 0)
            throw new IllegalArgumentException("Invalid terrain view table size");
        if (worlds.byteSize() % WORLD_FRAME_BYTES != 0)
            throw new IllegalArgumentException("Invalid world frame table size");
        var batch = freeSubmits.pollFirst();
        if (batch == null)
            batch = new PendingSubmit();
        batch.leased = true;
        try {
            var desc = batchDesc;
            desc.set(JAVA_INT, 0, NativeBindings.BATCH_BYTES);
            desc.set(JAVA_INT, 4, (measure ? NativeBindings.BATCH_MEASURE : 0) | (borrow ? NativeBindings.BATCH_BORROW_POOLED : 0));
            if (surface != null)
                surface.writeTo(desc, 8);
            else {
                desc.set(JAVA_LONG, 8, 0L);
                desc.set(JAVA_LONG, 16, 0L);
                desc.set(JAVA_INT, 24, 0);
            }
            desc.set(ADDRESS, 112, queries);
            desc.set(JAVA_INT, 120, Math.toIntExact(queries.byteSize() / 16));
            desc.set(ADDRESS, 128, worlds);
            desc.set(JAVA_INT, 136, Math.toIntExact(worlds.byteSize() / WORLD_FRAME_BYTES));
            desc.set(ADDRESS, 96, views);
            desc.set(JAVA_INT, 104, Math.toIntExact(views.byteSize() / NativeFrameBuffer.BYTE_SIZE));
            desc.set(ADDRESS, 32, commands);
            desc.set(JAVA_LONG, 40, commands.byteSize());
            desc.set(ADDRESS, 48, uploads);
            desc.set(JAVA_LONG, 56, uploads.byteSize());
            desc.set(ADDRESS, 64, instanceUploads);
            desc.set(JAVA_LONG, 72, instanceUploads.byteSize());
            int count = 0;
            for (int i = 0; i < writableBuffers.size(); i++)
                count = Math.addExact(count, writableBuffers.get(i).rangeCount());
            var dirty = dirtyRanges.reserve(count);
            long at = 0;
            for (int i = 0; i < writableBuffers.size(); i++)
                at = writableBuffers.get(i).encodeRanges(dirty, at);
            desc.set(ADDRESS, 80, dirty);
            desc.set(JAVA_INT, 88, count);
            long nativeStart = measure ? System.nanoTime() : 0;
            desc.set(JAVA_LONG, 144, nativeStart);
            long frameId = surface != null && (surface.flags() & SurfaceState.VISIBLE) != 0 ? latencyFrameId : 0;
            desc.set(JAVA_LONG, 152, frameId);
            int status = (int)bindings.submitFrame.invokeExact(handle, desc, submitResult);
            if (frameId != 0 && status == 0)
                latencyFrameId = 0;
            batch.nativeEnqueueNs = measure ? System.nanoTime() - nativeStart : 0;
            batch.result.copyFrom(submitResult);
            batch.success = status == 0;
            if (batch.sequence() > 0) {
                if (measure)
                    writableBuffers.forEach(NativeBuffer::measureWrites);
                writableBuffers.removeIf(NativeBuffer::afterSubmit);
            }
            return batch;
        } catch (RuntimeException | Error failure) {
            batch.close();
            throw failure;
        } catch (Throwable failure) {
            batch.close();
            throw new IllegalStateException("Cannot submit command tape", failure);
        }
    }
    public boolean awaitSubmission(long sequence, long timeoutNs) {
        checkOpen();
        if (completedSequence < sequence)
            waitSubmit(sequence, timeoutNs, false);
        return completedSequence >= sequence;
    }
    public Progress flush() {
        checkOpen();
        try {
            int status = (int)bindings.flushRenderer.invokeExact(handle, waitResult);
            var progress = Progress.read(waitResult, 0);
            syncWorkerState(progress);
            if (status != 0)
                throw new IllegalStateException("Renderer flush failed");
            return progress;
        } catch (RuntimeException | Error e) {
            throw e;
        } catch (Throwable e) {
            throw new IllegalStateException("Cannot flush renderer", e);
        }
    }
    /** Decodes a borrowed, retired batch. The GPU timestamps are valid only as a complete set. */
    public static void readGpuPasses(MemorySegment record, ObjLongConsumer<String> consumer) {
        int flags = record.get(JAVA_INT, 8);
        int count = record.get(JAVA_INT, 12);
        if ((flags & 4) != 0 || count < 0 || count > GPU_PASS_CAPACITY)
            throw new IllegalStateException("Incomplete RDG pass timings");
        if ((flags & 1) == 0) return;
        for (int i = 0; i < count; ++i) {
            long offset = TELEMETRY_HEADER_BYTES + (long)i * GPU_PASS_BYTES;
            String name = record.asSlice(offset + Long.BYTES, GPU_PASS_BYTES - Long.BYTES).getString(0);
            consumer.accept(name, record.get(JAVA_LONG, offset));
        }
    }

    public void drainTelemetry(Consumer<MemorySegment> consumer) {
        checkAlive();
        if (telemetry == null) telemetry = scratch.allocate(TELEMETRY_BYTES * TELEMETRY_CAPACITY, 8);
        int count;
        do {
            NativeBindings.call(bindings.drainTelemetry, "drain telemetry", handle, telemetry, TELEMETRY_CAPACITY, telemetryCount);
            count = telemetryCount.get(JAVA_INT, 0);
            for (int i = 0; i < count; i++)
                consumer.accept(telemetry.asSlice((long)i * NativeBindings.TELEMETRY_BYTES, NativeBindings.TELEMETRY_BYTES));
        } while (count == TELEMETRY_CAPACITY);
    }
    public WaitResult waitSubmit(long sequence, long timeoutNs) {
        return waitSubmit(sequence, timeoutNs, true);
    }
    private WaitResult waitSubmit(long sequence, long timeoutNs, boolean returnSnapshot) {
        checkOpen();
        if (sequence < 0)
            throw new IllegalArgumentException("Negative submission sequence");
        try {
            var result = waitResult;
            long start = LucioraTelemetry.syncWaitStart();
            int status = (int)bindings.waitSubmit.invokeExact(handle, sequence, timeoutNs, result);
            var wait = returnSnapshot ? new WaitResult(result.get(JAVA_LONG, 16), status == 0, (result.get(JAVA_INT, 32) & 1) != 0) : null;
            if (start != 0)
                LucioraTelemetry.syncWaitEnd(start);
            syncWorkerState(result, 0);
            return wait;
        } catch (RuntimeException | Error failure) {
            throw failure;
        } catch (Throwable failure) {
            throw new IllegalStateException("Cannot wait for renderer submission", failure);
        }
    }
    public boolean isPoisoned() {
        return poisoned || terminalSettling;
    }
    public void checkAlive() {
        owner.checkOpen();
        if (isClosed())
            throw new IllegalStateException("Renderer is closed");
    }
    public void checkOpen() {
        checkAlive();
        if (isPoisoned())
            throw new IllegalStateException("Renderer in terminal failure");
    }
    void checkThread() {
        owner.checkThread();
    }
    public boolean isClosed() {
        return handle.equals(MemorySegment.NULL);
    }
    @Override
    public void close() {
        checkThread();
        if (handle.equals(MemorySegment.NULL))
            return;
        if (attachedSurface != null)
            throw new IllegalStateException("Close outputs before renderer");
        try {
            if (!isPoisoned() && !inFlightBatches.isEmpty())
                flush();
            if (!isPoisoned()) {
                for (long id : passLayouts.values())
                    NativeBindings.call(bindings.destroyPassLayout, "destroy render pass layout", handle, id);
            }
            passLayouts.clear();
        } finally {
            NativeBindings.call(bindings.destroyRenderer, "destroy renderer", handle);
            handle = MemorySegment.NULL;
            for (var buffer : buffers)
                buffer.endRenderer();
            buffers.clear();
            writableBuffers.clear();
            dirtyRanges.close();
            scratch.close();
            freeSubmits.clear();
            owner.releasedRenderer(this);
        }
    }

    /** FIFO pacing for callers that supply only a drawable extent. */
    public void waitPacing(int width, int height, long timeoutNs) {
        waitPacing(new SurfaceState(width, height, SurfaceState.VISIBLE | SurfaceState.VSYNC), timeoutNs);
    }
}
