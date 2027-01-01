package dev.luciora.client.renderpearl;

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
import dev.luciora.bridge.RuntimeLayouts.DeviceInfoData;
import dev.luciora.client.LucioraClient;
import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.List;
import java.util.Objects;
import java.util.OptionalDouble;
import java.util.OptionalLong;
import java.util.Set;
import java.util.function.BooleanSupplier;
import java.util.function.Supplier;

/** RenderPearl metadata for startup, resource reload and shutdown. Only the surface presents GPU work. */
public final class LucioraForwardingGpuDevice implements GpuDevice {
    private final LucioraClient client;
    private final DeviceInfo info;
    private final boolean debugging;
    private final CommandEncoder encoder = new LucioraNoopCommandEncoder();
    private LucioraGpuSurface surface;

    public LucioraForwardingGpuDevice(LucioraClient client, DeviceInfoData data, boolean debugging) {
        this.client = client;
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
        var backend = client.config().graphics().active();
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
        surface = client.createSurface(this, LucioraGpuBackend.hwnd(windowHandle), isIconified);
        return surface;
    }

    @Override
    public GpuBuffer createBuffer(Supplier<String> label, int usage, long size) {
        return new LucioraNoopBuffer(usage, size);
    }

    @Override
    public GpuBuffer createBuffer(Supplier<String> label, int usage, ByteBuffer data) {
        return createBuffer(label, usage, data.remaining());
    }

    @Override
    public GpuTexture createTexture(Supplier<String> label, int usage, GpuFormat format, int width, int height, int layers, int mips) {
        return createTexture(label == null ? null : label.get(), usage, format, width, height, layers, mips);
    }

    @Override
    public GpuTexture createTexture(String label, int usage, GpuFormat format, int width, int height, int layers, int mips) {
        return new GpuTexture() {
            private boolean closed;
            @Override public int getWidth(int mip) { return Math.max(1, width >> mip); }
            @Override public int getHeight(int mip) { return Math.max(1, height >> mip); }
            @Override public int getDepthOrLayers() { return layers; }
            @Override public int getMipLevels() { return mips; }
            @Override public GpuFormat getFormat() { return format; }
            @Override public int usage() { return usage; }
            @Override public String getLabel() { return Objects.requireNonNullElse(label, ""); }
            @Override public boolean isClosed() { return closed; }
            @Override public void close() { closed = true; }
        };
    }

    @Override public GpuTextureView createTextureView(GpuTexture texture) { return createTextureView(texture, 0, texture.getMipLevels()); }

    @Override
    public GpuTextureView createTextureView(GpuTexture texture, int base, int mips) {
        return new GpuTextureView() {
            private boolean closed;
            @Override public GpuTexture texture() { return texture; }
            @Override public int baseMipLevel() { return base; }
            @Override public int mipLevels() { return mips; }
            @Override public int getWidth(int level) { return texture.getWidth(base + level); }
            @Override public int getHeight(int level) { return texture.getHeight(base + level); }
            @Override public boolean isClosed() { return closed || texture.isClosed(); }
            @Override public void close() { closed = true; }
        };
    }

    @Override
    public GpuSampler createSampler(AddressMode u, AddressMode v, FilterMode min, FilterMode mag, int anisotropy, OptionalDouble lod) {
        return new GpuSampler() {
            private boolean closed;
            @Override public AddressMode getAddressModeU() { return u; }
            @Override public AddressMode getAddressModeV() { return v; }
            @Override public FilterMode getMinFilter() { return min; }
            @Override public FilterMode getMagFilter() { return mag; }
            @Override public int getMaxAnisotropy() { return anisotropy; }
            @Override public OptionalDouble getMaxLod() { return lod; }
            @Override public boolean isClosed() { return closed; }
            @Override public void close() { closed = true; }
        };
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
        return new LucioraNoopSpvModule(name, spv, type, entryPoint);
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
        if (surface != null) surface.close();
        client.closeDevice(this);
    }
}
