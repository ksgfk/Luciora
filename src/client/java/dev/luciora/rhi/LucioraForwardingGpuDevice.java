package dev.luciora.rhi;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.commands.CommandEncoder;
import com.mojang.renderpearl.api.commands.GpuQueryPool;
import com.mojang.renderpearl.api.device.DeviceFeatures;
import com.mojang.renderpearl.api.device.DeviceInfo;
import com.mojang.renderpearl.api.device.DeviceLimits;
import com.mojang.renderpearl.api.device.DeviceType;
import com.mojang.renderpearl.api.device.GpuDevice;
import com.mojang.renderpearl.api.device.GpuSurface;
import com.mojang.renderpearl.api.device.HintsAndWorkarounds;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.SpvModule;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import com.mojang.renderpearl.api.textures.GpuSampler;
import com.mojang.renderpearl.api.textures.GpuTexture;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.bridge.GraphicsBackend;
import dev.luciora.bridge.NativeRuntime;
import dev.luciora.bridge.ResourceLayouts.TextureKind;
import dev.luciora.bridge.RuntimeLayouts.DeviceInfoData;
import dev.luciora.latency.LatencyController;
import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.List;
import java.util.OptionalDouble;
import java.util.OptionalLong;
import java.util.Set;
import java.util.function.BooleanSupplier;
import java.util.function.Consumer;
import java.util.function.Supplier;
import org.lwjgl.system.MemoryUtil;

/** Pixel assets use the runtime. Vanilla render targets and geometry only need metadata. */
public final class LucioraForwardingGpuDevice implements GpuDevice {
    private final GraphicsBackend backend;
    private final LatencyController latency;
    private final Consumer<LucioraForwardingGpuDevice> onClose;
    private final DeviceInfo info;
    private final boolean debugging;
    private final CommandEncoder encoder = new LucioraNoopCommandEncoder(this);
    final NativeRuntime runtime;
    private LucioraGpuSurface surface;

    public LucioraForwardingGpuDevice(GraphicsBackend backend, DeviceInfoData data, boolean debugging, NativeRuntime runtime,
                                     LatencyController latency, Consumer<LucioraForwardingGpuDevice> onClose) {
        this.backend = backend;
        this.latency = latency;
        this.onClose = onClose;
        this.runtime = runtime;
        this.debugging = debugging;
        String vendor = switch (data.vendorId()) {
            case 0x10de -> "NVIDIA";
            case 0x1002 -> "AMD";
            case 0x8086 -> "Intel";
            default -> "0x" + Integer.toHexString(data.vendorId());
        };
        long maxBytes = data.maxBufferSize() < 0 ? Long.MAX_VALUE : data.maxBufferSize();
        int indirect = data.maxDrawIndirectCount() < 0 ? Integer.MAX_VALUE : data.maxDrawIndirectCount();
        var limits = new DeviceLimits(data.maxAnisotropy(), data.minUniformOffsetAlignment(), data.maxTextureSize(),
                maxBytes, 1, indirect, (int) Math.min(maxBytes / 16, 1L << 27));
        var features = new DeviceFeatures(backend.usesDxgi(), false, true, false, false, indirect > 1, indirect > 0, true, true);
        String latencyApi = backend == GraphicsBackend.VULKAN ? "VK_NV_low_latency2" : "NVAPI Reflex";
        info = new DeviceInfo(data.gpuName(), vendor, data.driverVersion(), true, "Luciora " + backend.displayName() + " (RadRay)", 1.0f,
                limits, features, data.lowLatencySupported() ? Set.of(latencyApi) : Set.of(),
                new HintsAndWorkarounds(false, false, false, false), DeviceType.values()[data.deviceType()]);
    }

    @Override public DeviceInfo getDeviceInfo() { return info; }
    @Override public List<String> getLastDebugMessages() { return List.of(); }
    @Override public boolean isDebuggingEnabled() { return debugging; }
    @Override public CommandEncoder createCommandEncoder() { return encoder; }

    @Override
    public GpuSurface createSurface(long windowHandle, BooleanSupplier isIconified, boolean dxgi) {
        // The active backend determines presentation independently of Minecraft's Vulkan/DXGI preference.
        if (runtime == null || !runtime.isOpen()) throw new IllegalStateException("Device closed");
        surface = new LucioraGpuSurface(runtime, latency, LucioraGpuBackend.hwnd(windowHandle), isIconified, backend.usesDxgi());
        return surface;
    }

    @Override
    public GpuBuffer createBuffer(Supplier<String> label, int usage, long size) {
        return new LucioraGpuBuffer(usage, size);
    }

    @Override
    public GpuBuffer createBuffer(Supplier<String> label, int usage, ByteBuffer data) {
        if ((usage & (GpuBuffer.USAGE_COPY_SRC | GpuBuffer.USAGE_MAP_WRITE)) != 0) {
            var buffer = new LucioraGpuBuffer(usage, data.remaining());
            buffer.bytes(0, data.remaining()).put(data.duplicate());
            return buffer;
        }
        return createBuffer(label, usage, data.remaining());
    }

    @Override
    public GpuTexture createTexture(Supplier<String> label, int usage, GpuFormat format, int width, int height, int layers, int mips) {
        return createTexture(label == null ? null : label.get(), usage, format, width, height, layers, mips);
    }

    @Override
    public GpuTexture createTexture(String label, int usage, GpuFormat format, int width, int height, int layers, int mips) {
        boolean asset = (usage & (GpuTexture.USAGE_TEXTURE_BINDING | GpuTexture.USAGE_COPY_DST)) != 0;
        boolean attachment = (usage & GpuTexture.USAGE_RENDER_ATTACHMENT) != 0;
        boolean cube = (usage & GpuTexture.USAGE_CUBEMAP_COMPATIBLE) != 0;
        boolean supported = (format == GpuFormat.RGBA8_UNORM || format == GpuFormat.R8_UNORM) && (cube || layers == 1);
        long handle = runtime != null && asset && !attachment && supported
                ? runtime.resources().createTexture(width, height, layers, mips, format == GpuFormat.R8_UNORM, cube ? TextureKind.CUBE : TextureKind.IMAGE) : 0;
        return new LucioraGpuTexture(this, label, usage, format, width, height, layers, mips, handle);
    }

    public LucioraGpuTexture createAtlasTexture(String label, int usage, int width, int height, int mips) {
        long handle = runtime.resources().createTexture(width, height, 1, mips, false, TextureKind.ATLAS);
        return new LucioraGpuTexture(this, label, usage, GpuFormat.RGBA8_UNORM, width, height, 1, mips, handle);
    }

    @Override public GpuTextureView createTextureView(GpuTexture texture) { return createTextureView(texture, 0, texture.getMipLevels()); }

    @Override
    public GpuTextureView createTextureView(GpuTexture texture, int base, int mips) {
        return new LucioraGpuTextureView(owned(texture), base, mips, 0, texture.getDepthOrLayers());
    }

    LucioraGpuTexture owned(GpuTexture texture) {
        if (!(texture instanceof LucioraGpuTexture own) || own.device != this) throw new IllegalArgumentException("Foreign texture");
        if (own.isClosed()) throw new IllegalStateException("Texture closed");
        return own;
    }

    @Override
    public GpuSampler createSampler(AddressMode u, AddressMode v, FilterMode min, FilterMode mag, int anisotropy, OptionalDouble lod) {
        return new LucioraGpuSampler(u, v, min, mag, anisotropy, lod);
    }

    @Override
    public GpuQueryPool createTimestampQueryPool(int size) {
        return new GpuQueryPool() {
            @Override public int size() { return size; }
            @Override public OptionalLong getValue(int index) { return OptionalLong.of(0); }
            @Override public OptionalLong[] getValues(int index, int count) {
                var values = new OptionalLong[count];
                Arrays.fill(values, OptionalLong.of(0));
                return values;
            }
            @Override public void close() {}
        };
    }

    @Override
    public SpvModule createSpvModule(String name, ByteBuffer spv, ShaderType type, String entryPoint) {
        return new NoopSpvModule(name, spv, type, entryPoint);
    }

    private static final class NoopSpvModule implements SpvModule {
        private static final Reflection EMPTY = new Reflection() {
            @Override public List<InterfaceVariable> inputs() { return List.of(); }
            @Override public List<InterfaceVariable> outputs() { return List.of(); }
            @Override public List<Descriptor> descriptors(int type) { return List.of(); }
            @Override public List<Descriptor> descriptors() { return List.of(); }
            @Override public List<PushConstant> pushConstants() { return List.of(); }
        };
        private final String name, entryPoint;
        private final ShaderType type;
        private ByteBuffer spv;

        NoopSpvModule(String name, ByteBuffer spv, ShaderType type, String entryPoint) {
            this.name = name;
            this.spv = spv;
            this.type = type;
            this.entryPoint = entryPoint;
        }

        @Override public String name() { return name; }
        @Override public ShaderType type() { return type; }
        @Override public String entryPoint() { return entryPoint; }
        @Override public ByteBuffer spv() { return spv; }
        @Override public Reflection reflect() { return EMPTY; }
        @Override public Reflection getReflectionInfoIfAvailable() { return EMPTY; }
        @Override public void close() {
            // GlslCompiler transfers its memCalloc allocation to the module. A second close must be harmless.
            if (spv != null && spv.isDirect()) MemoryUtil.memFree(spv);
            spv = null;
        }
    }

    @Override public CompiledRenderPipeline.Pending compilePipeline(CompiledRenderPipeline.CreateInfo createInfo) {
        return () -> LucioraNoopPipeline.INSTANCE;
    }

    private enum LucioraNoopPipeline implements CompiledRenderPipeline {
        INSTANCE;
        @Override public boolean isClosed() { return false; }
        @Override public void close() {}
    }

    @Override
    public void close() {
        try {
            if (surface != null) surface.close();
        } finally {
            onClose.accept(this);
        }
    }
}
