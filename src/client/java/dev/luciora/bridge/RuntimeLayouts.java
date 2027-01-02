package dev.luciora.bridge;

import java.lang.foreign.Arena;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.util.Set;

import static java.lang.foreign.MemoryLayout.sequenceLayout;
import static java.lang.foreign.MemoryLayout.structLayout;
import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

public final class RuntimeLayouts {
    public enum RuntimeFlag {
        VALIDATION(1), PCL_STATS(2);

        private final int bit;
        RuntimeFlag(int bit) { this.bit = bit; }
    }

    public record DeviceInfoData(String gpuName, String driverVersion, long maxBufferSize, long deviceLocalBytes,
                                 int vendorId, int deviceType, int maxTextureSize, int minUniformOffsetAlignment,
                                 int maxAnisotropy, int maxDrawIndirectCount, boolean lowLatencySupported) {}

    static final MemoryLayout RUNTIME_DESC = structLayout(ADDRESS, JAVA_INT, JAVA_INT);
    static final MemoryLayout DEVICE_INFO = structLayout(sequenceLayout(256, JAVA_BYTE), sequenceLayout(128, JAVA_BYTE),
            JAVA_LONG, JAVA_LONG, sequenceLayout(8, JAVA_INT));

    private RuntimeLayouts() {}

    static MemorySegment encode(Arena arena, long compatibleHwnd, Set<RuntimeFlag> flags, GraphicsBackend backend) {
        MemorySegment desc = arena.allocate(RUNTIME_DESC);
        desc.set(ADDRESS, 0, MemorySegment.ofAddress(compatibleHwnd));
        int mask = 0;
        for (RuntimeFlag flag : flags) mask |= flag.bit;
        desc.set(JAVA_INT, 8, mask);
        desc.set(JAVA_INT, 12, backend.nativeId);
        return desc;
    }

    static DeviceInfoData decode(MemorySegment info) {
        return new DeviceInfoData(info.asSlice(0, 256).getString(0), info.asSlice(256, 128).getString(0),
                info.get(JAVA_LONG, 384), info.get(JAVA_LONG, 392), info.get(JAVA_INT, 400), info.get(JAVA_INT, 404),
                info.get(JAVA_INT, 408), info.get(JAVA_INT, 412), info.get(JAVA_INT, 416), info.get(JAVA_INT, 420),
                info.get(JAVA_INT, 424) != 0);
    }
}
