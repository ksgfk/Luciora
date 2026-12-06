package dev.luciora.client.renderpearl;

import java.lang.foreign.MemorySegment;

public interface WorldFrameData {
    int BYTES = 352;
    void writeTo(MemorySegment destination);

    interface Attachment {
        int ordinal();
        boolean depth();
    }
}
