package dev.luciora.client.world;

import static org.junit.jupiter.api.Assertions.assertEquals;

import org.junit.jupiter.api.Test;

class ParticleOpticsTest {
    @Test
    void preservesLightAndCustomChannels() {
        for (int value : new int[] {0, 0x00f00000, 0x00f000f0, 0x000000f0}) {
            assertEquals(value, ParticleOptics.encode(value, 0));
            for (int kind = 1; kind <= ParticleOptics.SNOW_COLUMN; ++kind) {
                int packed = ParticleOptics.encode(value, kind);
                assertEquals(value, packed & 0xff00ff);
                assertEquals(80 + kind, packed >>> 8 & 255);
            }
        }
        assertEquals(0x400000, ParticleOptics.encode(0x400000, 0));
        assertEquals(0xff000002, ParticleOptics.encode(0xff000002, 6));
        assertEquals(0x0100, ParticleOptics.encode(0x0100, 4));
    }
}
