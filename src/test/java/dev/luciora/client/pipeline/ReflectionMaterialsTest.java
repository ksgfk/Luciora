package dev.luciora.client.pipeline;

import dev.luciora.bridge.NativeRenderer;
import java.lang.foreign.ValueLayout;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;

final class ReflectionMaterialsTest {
    @Test
    void blockTintAndEmissionAreIndependentOfTheMaterialIndex() {
        assertEquals(0xffffffff, ReflectionMaterials.pack(16383, 15, -1));
        assertEquals(0xc0000000 | 5 << 26 | 0x418 << 14 | 711, ReflectionMaterials.pack(711, 5, 0x491d82));
    }

    @Test
    void allEightOrientationsRoundTripAndShearedFacesFallBack() {
        for (int flags = 0; flags < 8; ++flags) {
            int[] uv = new int[4];
            for (int corner = 0; corner < 4; ++corner) {
                int swap = (corner >> 1) | (corner & 1) << 1;
                uv[corner] = ((flags & 1) == 0 ? corner : swap) ^ (flags >> 1);
            }
            assertEquals(flags, ReflectionMaterials.orientation(uv[0], uv[1], uv[2], uv[3]));
        }
        assertEquals(-1, ReflectionMaterials.orientation(0, 3, 1, 2));
        assertEquals(-1, ReflectionMaterials.orientation(0, 0, 3, 3));
        assertEquals(-1, ReflectionMaterials.orientation(0, 1, 2, 1));
    }

    @Test
    void onlyOccupiedSectionsExposeMaterialRecords() {
        var volume = new LightVolume();
        int[] table = new int[36];
        table[17] = 0x601234;
        volume.beginVolume();
        volume.reserveReflection(5);
        volume.appendMaterials(table, ReflectionMaterials.WORDS);
        volume.finishVolume();
        int header = NativeRenderer.WORLD_VOLUME_BYTES;
        assertEquals(header + (4096 + 18) * Integer.BYTES, volume.snapshot().byteSize());
        long last = volume.snapshot().byteSize() - Integer.BYTES;
        assertEquals(0x601234, volume.snapshot().get(ValueLayout.JAVA_INT, last));
        volume.beginVolume();
        volume.appendMaterials(table, ReflectionMaterials.WORDS);
        volume.finishVolume();
        assertEquals(header, volume.snapshot().byteSize());
    }
}
