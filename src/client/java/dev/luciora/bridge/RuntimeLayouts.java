package dev.luciora.bridge;

import java.lang.foreign.Arena;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.util.Set;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

public final class RuntimeLayouts {
    public enum BorrowFlag {
        VULKAN_VALIDATION(1 << 0),
        RHI_VALIDATION(1 << 1),
        PCL_STATS(1 << 2);

        private final int bit;

        BorrowFlag(int bit) {
            this.bit = bit;
        }

        public int bit() {
            return bit;
        }
    }

    public record Queue(long handle, int type, int family, int index) {}
    public record Device(long instance, long loader, long physical, long device, Queue[] queues,
                         Set<String> instanceExtensions, Set<String> deviceExtensions, Set<BorrowFlag> flags, boolean[] features) {}

    static final MemoryLayout QUEUE = MemoryLayout.structLayout(ADDRESS, JAVA_INT, JAVA_INT, JAVA_INT, JAVA_INT);
    static final MemoryLayout DESC = MemoryLayout.structLayout(JAVA_INT, JAVA_INT, ADDRESS, ADDRESS, ADDRESS, ADDRESS,
            ADDRESS, ADDRESS, ADDRESS, JAVA_INT, JAVA_INT, JAVA_INT, JAVA_INT, MemoryLayout.sequenceLayout(12, JAVA_INT));
    static final MemoryLayout SAMPLE = MemoryLayout.sequenceLayout(14, JAVA_LONG);

    private RuntimeLayouts() {}

    static MemorySegment encode(Arena arena, Device device) {
        if (device.features.length != 12) throw new IllegalArgumentException("Expected ABI v1 features");
        MemorySegment desc = arena.allocate(DESC);
        desc.set(JAVA_INT, 0, Math.toIntExact(DESC.byteSize()));
        desc.set(JAVA_INT, 4, 1);
        desc.set(ADDRESS, 8, MemorySegment.ofAddress(device.instance));
        desc.set(ADDRESS, 16, MemorySegment.ofAddress(device.loader));
        desc.set(ADDRESS, 24, MemorySegment.ofAddress(device.physical));
        desc.set(ADDRESS, 32, MemorySegment.ofAddress(device.device));
        MemorySegment queues = arena.allocate(QUEUE, device.queues.length);
        for (int i = 0; i < device.queues.length; i++) {
            Queue q = device.queues[i];
            long offset = QUEUE.byteSize() * i;
            queues.set(ADDRESS, offset, MemorySegment.ofAddress(q.handle));
            queues.set(JAVA_INT, offset + 8, q.type);
            queues.set(JAVA_INT, offset + 12, q.family);
            queues.set(JAVA_INT, offset + 16, q.index);
        }
        desc.set(ADDRESS, 40, queues);
        desc.set(ADDRESS, 48, names(arena, device.instanceExtensions));
        desc.set(ADDRESS, 56, names(arena, device.deviceExtensions));
        desc.set(JAVA_INT, 64, device.queues.length);
        desc.set(JAVA_INT, 68, device.instanceExtensions.size());
        desc.set(JAVA_INT, 72, device.deviceExtensions.size());
        int flags = 0;
        for (BorrowFlag flag : device.flags) flags |= flag.bit();
        desc.set(JAVA_INT, 76, flags);
        for (int i = 0; i < 12; i++) desc.set(JAVA_INT, 80 + 4L * i, device.features[i] ? 1 : 0);
        return desc;
    }

    private static MemorySegment names(Arena arena, Set<String> names) {
        MemorySegment addresses = arena.allocate(ADDRESS, names.size());
        int index = 0;
        for (String name : names) addresses.setAtIndex(ADDRESS, index++, arena.allocateFrom(name));
        return addresses;
    }
}
