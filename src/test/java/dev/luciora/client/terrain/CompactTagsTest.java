package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.util.Arrays;
import java.util.List;

import dev.luciora.client.terrain.sodium.CompactTags;
import org.junit.jupiter.api.Test;

final class CompactTagsTest {
    @Test
    void comparesBothWordsAcrossEveryFace() {
        assertEquals(true, CompactTags.constant(new long[]{1, 2}));
        assertEquals(true, CompactTags.constant(new long[]{1, 2, 1, 2}));
        assertEquals(false, CompactTags.constant(new long[]{1, 2, 1, 3}));
        assertEquals(false, CompactTags.constant(new long[]{1, 2, 3, 2}));
    }

    private record Update(int index, long tag) implements CompactTags.Split {
        @Override
        public long luciora$tag() {
            return tag;
        }

        @Override
        public void luciora$tag(long value) {
            throw new UnsupportedOperationException();
        }

        @Override
        public int luciora$color(int vertex) {
            return index == 4 ? 0xABCDEF : 0x101010 * vertex;
        }

        @Override
        public int luciora$writeToIndex() {
            return index;
        }
    }

    @Test
    void mapsSignedAxesAndPacksUnsignedChannels() {
        int[] expected = {0, 2, 4, 1, 3, 5, 6};
        for (int i = 0; i < expected.length; i++) {
            assertEquals(expected[i], CompactTags.bucket(i));
        }
        assertEquals(0xFF332211_0003FFFFL, CompactTags.pack(-1, 3, 0xFF332211));
    }

    @Test
    void preservesUniformRgbAndBoundsQuantizationPerChannel() {
        CompactTags[] streams = new CompactTags[7];
        Arrays.setAll(streams, i -> new CompactTags());
        int[] colors = {0xFF0102FF, 0xAAFFFF00, 0xABCDEF, 0x010203};
        streams[0].push(3, 0xFF123456, 0x123456, 0x77123456, 0x123456);
        streams[0].push(0x70001, colors[0], colors[1], colors[2], colors[3]);
        var tags = CompactTags.merge(streams, null, true, 2, null);
        assertEquals(0x40003, tags[0]);
        assertEquals(0x123456, tags[1]);
        assertEquals(0x30001, tags[2]);
        for (int vertex = 0; vertex < 4; vertex++) {
            int packed = (int) (tags[3] >>> (vertex * 16));
            assertEquals(colors[vertex] & 0xF8, (packed & 31) * 8);
            assertEquals(colors[vertex] >>> 8 & 0xFC, (packed >>> 5 & 63) * 4);
            assertEquals(colors[vertex] >>> 16 & 0xF8, (packed >>> 11 & 31) * 8);
        }
    }

    @Test
    void followsPhysicalMergeAndSplitWriteOrderAcrossBuilderReuse() {
        CompactTags[] streams = new CompactTags[7];
        Arrays.setAll(streams, i -> new CompactTags());
        streams[2].push(1, 255, 0, 0, 0);
        streams[2].push(2, 255, 0, 0, 0);
        streams[6].push(3, 255, 0, 0, 0);
        streams[0].push(4, 255, 0, 0, 0);
        int[] segments = {4, 6, 8, 2, 0, 4, 0, 5, 0, 1, 0, 3, 4, 0};
        assertArrayEquals(new long[]{3, 31, 1, 31, 2, 31, 4, 31}, CompactTags.merge(streams, segments, false, 4, null));
        var updates = List.of(new Update(4, 1), new Update(0, 0x40002), new Update(-1, 7), new Update(5, 3));
        assertArrayEquals(new long[]{2, 0x3186_2104_1082_0000L, 1, 31, 2, 31, 3, 31, 0x40001, 0xABCDEF, 3, 0x3186_2104_1082_0000L}, CompactTags.merge(streams, segments, true, 6, updates));
        streams[2].reset();
        assertThrows(IllegalStateException.class, () -> CompactTags.merge(streams, segments, false, 4, null));
        assertArrayEquals(new long[]{4, 31, 3, 31}, CompactTags.merge(streams, segments, true, 2, null));
    }
}
