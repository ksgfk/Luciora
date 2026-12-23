package dev.luciora.client.rhi;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.lang.foreign.MemorySegment;

import org.junit.jupiter.api.Test;

final class IndexedDrawBasesTest {
    @Test
    void onlyBaseVertexMustBeZeroAcrossTheWholeSlice() {
        var memory = MemorySegment.ofArray(new int[]{
                6, 1, 7, -4, 3,
                6, 1, 13, 0, 17,
                24, 2, 31, 0, 42,
                36, 1, 44, 19, 2});
        assertTrue(NativeBuffer.zeroBaseIndexed(memory, 20, 2));
        assertFalse(NativeBuffer.zeroBaseIndexed(memory, 0, 3));
        assertFalse(NativeBuffer.zeroBaseIndexed(memory, 20, 3));
        memory.set(JAVA_INT, 52, -1);
        assertFalse(NativeBuffer.zeroBaseIndexed(memory, 20, 2));
    }

    @Test
    void incompleteOrUnalignedArgumentsCannotProveZeroBase() {
        var memory = MemorySegment.ofArray(new int[10]);
        assertFalse(NativeBuffer.zeroBaseIndexed(memory, 0, 0));
        assertFalse(NativeBuffer.zeroBaseIndexed(memory, -4, 1));
        assertFalse(NativeBuffer.zeroBaseIndexed(memory, 1, 1));
        assertFalse(NativeBuffer.zeroBaseIndexed(memory, 4, 2));
        assertFalse(NativeBuffer.zeroBaseIndexed(memory, 0, Integer.MAX_VALUE));
        assertFalse(NativeBuffer.zeroBaseIndexed(memory, Long.MAX_VALUE - 3, 1));
    }
}
