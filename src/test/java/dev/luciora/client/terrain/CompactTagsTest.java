package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.util.Arrays;
import java.util.List;

import dev.luciora.client.terrain.sodium.CompactTags;
import org.junit.jupiter.api.Test;

final class CompactTagsTest {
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
    void followsPhysicalMergeAndSplitWriteOrderAcrossBuilderReuse() {
        CompactTags[] streams = new CompactTags[7];
        Arrays.setAll(streams, i -> new CompactTags());
        streams[2].push(1);
        streams[2].push(2);
        streams[6].push(3);
        streams[0].push(4);
        int[] segments = {4, 6, 8, 2, 0, 4, 0, 5, 0, 1, 0, 3, 4, 0};
        assertArrayEquals(new long[]{3, 1, 2, 4}, CompactTags.merge(streams, segments, false, 4, null));
        var updates = List.of(new Update(4, 1), new Update(0, 2), new Update(-1, 7), new Update(5, 3));
        assertArrayEquals(new long[]{2, 1, 2, 3, 1, 3}, CompactTags.merge(streams, segments, true, 6, updates));
        streams[2].reset();
        assertThrows(IllegalStateException.class, () -> CompactTags.merge(streams, segments, false, 4, null));
        assertArrayEquals(new long[]{4, 3}, CompactTags.merge(streams, segments, true, 2, null));
    }
}
