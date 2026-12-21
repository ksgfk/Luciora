package dev.luciora.client.material;

import static dev.luciora.client.material.PbrMap.NORMAL;
import static dev.luciora.client.material.PbrMap.SPECULAR;
import static dev.luciora.client.material.PbrMap.rgba;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.Optional;

import org.junit.jupiter.api.Test;

final class PbrMapTest {
    @Test
    void decodesLabSentinelsAndMetalPresetsBeforeFiltering() {
        assertEquals(rgba(217, 0, 10, 0), SPECULAR.fill);
        assertEquals(SPECULAR.fill, SPECULAR.transcode(rgba(38, 10, 65, 255), false));
        assertEquals(rgba(0, 0, 229, 255), SPECULAR.transcode(rgba(255, 229, 0, 254), false));
        assertEquals(rgba(255, 255, 200, 0), SPECULAR.transcode(rgba(0, 231, 0, 0), false));
        assertEquals(rgba(255, 255, 191, 128), SPECULAR.transcode(rgba(0, 234, 0, 127), false));
        assertEquals(rgba(255, 255, 255, 0), SPECULAR.transcode(rgba(0, 255, 0, 255), false));
        int[] pixels = new int[64];
        for (int i = 0; i < pixels.length; i++) {
            pixels[i] = (i & 1) == 0 ? rgba(255, 230, 255, 255) : rgba(0, 10, 0, 16);
        }
        int[][] mips = new PbrSprite(SPECULAR, false, pixels, 8, 8, Optional.empty(), 8, 8, 4).first();
        assertEquals(rgba(0, 255, 131, 0), mips[0][0]);
        assertEquals(rgba(255, 0, 10, 16), mips[0][1]);
        for (int level = 0; level < 4; level++) {
            assertEquals(64 >> (2 * level), mips[level].length);
            for (int pixel : mips[level]) {
                assertTrue((pixel >>> 24) <= 16);
                if (level > 0) {
                    assertEquals(rgba(180, 128, 71, 8), pixel);
                }
            }
        }
    }

    @Test
    void alignsPhysicalPixelsBeforeGeneratingMipsAndClampsUpsamplingEdges() {
        int[] sheet = new int[32 * 32];
        for (int i = 0; i < sheet.length; i++) {
            sheet[i] = (i & 1) == 0 ? rgba(42, 230, 0, 255) : rgba(42, 10, 0, 16);
        }
        int[][] mips = new PbrSprite(SPECULAR, false, sheet, 32, 32, Optional.empty(), 16, 16, 5).first();
        assertEquals(16 * 16, mips[0].length);
        assertEquals(1, mips[4].length);
        for (int[] level : mips) {
            for (int pixel : level) {
                assertEquals(rgba(213, 128, 71, 8), pixel);
            }
        }
        int[] up = new PbrSprite(SPECULAR, false, new int[]{sheet[0], sheet[1]}, 2, 1,
                Optional.empty(), 4, 1, 1).first()[0];
        assertArrayEquals(new int[]{rgba(213, 255, 131, 0), rgba(213, 191, 101, 4),
                rgba(213, 64, 40, 12), rgba(213, 0, 10, 16)}, up);
    }

    @Test
    void renormalizesVectorsSeparatelyFromAoAndHeight() {
        assertEquals(rgba(128, 128, 255, 255), NORMAL.fill);
        int left = rgba(64, 128, 10, 64);
        int right = rgba(192, 128, 70, 128);
        assertEquals(rgba(128, 128, 40, 96), NORMAL.mipmaps(new int[]{left, right, right, left}, 2, 2, 2)[1][0]);
        int horizontal = rgba(255, 128, 0, 32);
        assertEquals(rgba(218, 128, 128, 144), NORMAL.resize(new int[]{horizontal, NORMAL.fill}, 2, 1, 1, 1)[0]);
        assertEquals(rgba(128, 128, 0, 32),
                NORMAL.resize(new int[]{horizontal, rgba(0, 128, 0, 32)}, 2, 1, 1, 1)[0]);
        assertEquals(rgba(218, 218, 31, 9), NORMAL.transcode(rgba(255, 255, 31, 9), false));
    }

    @Test
    void decodesOldPbrZAndEmission() {
        assertEquals(rgba(218, 128, 255, 7), NORMAL.transcode(rgba(192, 128, 192, 7), true));
        assertEquals(NORMAL.fill, NORMAL.transcode(rgba(128, 128, 128, 255), true));
        assertEquals(rgba(41, 230, 10, 32), SPECULAR.transcode(rgba(214, 230, 32, 255), true));
    }

    @Test
    void extendsSpriteBorderInRgbaOrderWithoutMovingUploadCursor() {
        ByteBuffer buffer = ByteBuffer.allocate(4 * 3 * 4).order(ByteOrder.LITTLE_ENDIAN);
        PbrTexture.padded(buffer, new int[]{NORMAL.fill, SPECULAR.fill}, 2, 1, 1);
        assertEquals(0, buffer.position());
        for (int i = 0; i < 12; i++) {
            assertEquals(i % 4 < 2 ? NORMAL.fill : SPECULAR.fill, buffer.getInt(i * 4));
        }
        assertEquals(217, buffer.get(8) & 255);
        assertEquals(0, buffer.get(11));
    }
}
