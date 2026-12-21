package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HexFormat;
import java.util.List;

import org.junit.jupiter.api.Test;

final class FaceBucketsTest {
    private static final int[] REFS = {7, 2, 4, 0, 1, 3, 4, 0, 6, 5, 3, 6, 2, 4};
    private static final int PREFIX = REFS.length * 32;

    private static ByteBuffer mesh() {
        var data = ByteBuffer.allocateDirect(PREFIX + 128 * 8).order(ByteOrder.nativeOrder());
        for (int i = 0; i < data.capacity(); i++) {
            data.put(i, (byte) (i * 31 + 17));
        }
        for (int i = 0; i < REFS.length; i++) {
            int header = i * 32;
            data.putInt(header, 0x070707 + i * 15);
            data.putInt(header + 20, REFS[i]);
            FaceBuckets.initialize(MemorySegment.ofBuffer(data).address() + header);
        }
        for (int index = 0; index < 8; index++) {
            int axis = index < 6 ? index / 2 : 1;
            for (int corner = 0; corner < 4; corner++) {
                int base = PREFIX + index * 128 + corner * 32;
                int position = index == 6 ? 0 : index % 2 == 0 ? corner : 3 - corner;
                data.putFloat(base + axis * 4, index == 7 ? position / 4.0F : 0);
                data.putFloat(base + (axis + 1) % 3 * 4, position == 1 || position == 2 ? 1 : 0);
                data.putFloat(base + (axis + 2) % 3 * 4, position >= 2 ? 1 : 0);
            }
        }
        return data;
    }

    private static List<String> mappings(ByteBuffer data) {
        List<String> result = new ArrayList<>();
        for (int i = 0; i < PREFIX; i += 32) {
            byte[] pair = new byte[160];
            data.get(i, pair, 0, 32);
            data.get(PREFIX + data.getInt(i + 20) * 128, pair, 32, 128);
            result.add(HexFormat.of().formatHex(pair));
        }
        Collections.sort(result);
        return result;
    }

    @Test
    void conservesEveryHeaderAndDictionaryByteAcrossCycles() {
        ByteBuffer data = mesh();
        int size = data.remaining();
        byte[] dictionary = new byte[size - PREFIX];
        data.get(PREFIX, dictionary);
        List<String> before = mappings(data);
        int[] ranges = FaceBuckets.analyze(data, REFS.length, true, FaceBuckets.emptyBounds());
        assertEquals(size, data.remaining());
        assertEquals(0, data.position());
        assertEquals(before, mappings(data));
        byte[] after = new byte[dictionary.length];
        data.get(PREFIX, after);
        assertArrayEquals(dictionary, after);
        int total = 0;
        for (int bucket = 0; bucket < 7; bucket++) {
            assertEquals(total, ranges[bucket * 2]);
            int count = ranges[bucket * 2 + 1];
            for (int i = 0; i < count; i++) {
                int start = (total + i) * 32;
                assertEquals(bucket, Math.min(6, data.getInt(start + 20)));
                assertEquals(0, data.getInt(start + 24));
                assertEquals(-1, data.getInt(start + 28));
            }
            total += count;
        }
        assertEquals(REFS.length, total);
        assertEquals(3, ranges[13]);
    }

    @Test
    void preservesTranslucentOrderAndRejectsBadReferencesBeforeSwapping() {
        var data = mesh();
        byte[] before = new byte[data.remaining()];
        data.get(0, before);
        int[] ranges = FaceBuckets.analyze(data, REFS.length, false, FaceBuckets.emptyBounds());
        assertEquals(REFS.length, ranges[13]);
        assertEquals(-1, data.mismatch(ByteBuffer.wrap(before)));
        data.putInt(PREFIX - 12, Integer.MAX_VALUE);
        data.get(0, before);
        assertThrows(IllegalArgumentException.class, () ->
                FaceBuckets.analyze(data, REFS.length, true, FaceBuckets.emptyBounds()));
        assertEquals(-1, data.mismatch(ByteBuffer.wrap(before)));
    }

    @Test
    void decodesGridAndThinLocalBounds() {
        var data = ByteBuffer.allocate(160).order(ByteOrder.nativeOrder());
        data.putInt(0, 7 + 2 * 15 | (7 + 3 * 15) << 8 | (7 + 4 * 15) << 16);
        for (int i = 0; i < 4; i++) {
            data.putFloat(32 + i * 32, i & 1);
            data.putFloat(36 + i * 32, i >= 2 ? 0.0625F : 0);
        }
        float[] bounds = FaceBuckets.emptyBounds();
        FaceBuckets.analyze(data, 1, true, bounds);
        assertArrayEquals(new float[]{2, 3, 4, 3, 3.0625F, 4}, bounds);
    }
}
