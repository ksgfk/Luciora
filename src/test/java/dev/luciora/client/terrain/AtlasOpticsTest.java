package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import org.junit.jupiter.api.Test;

class AtlasOpticsTest {
    @Test
    void furnaceOpeningTracksPositiveEmissionAcrossResolutions() {
        for (int width : new int[]{8, 16, 32, 128}) {
            var aperture = AtlasOptics.aperture(width, width * 2, (u, v) -> u < .5 && v > .75 ? 7 : -3);
            assertEquals(.25, aperture.u(), 1e-6);
            assertEquals(.875, aperture.v(), 1e-6);
            assertEquals(.125, Math.PI * aperture.radius() * aperture.radius(), 1e-6);
            assertNull(AtlasOptics.aperture(width, width, (u, v) -> 0));
        }
        var striped = AtlasOptics.aperture(2, 1, (u, v) -> u < .5 ? 1 : 3);
        assertEquals(.625, striped.u(), 1e-6);
        assertEquals(.8, Math.PI * striped.radius() * striped.radius(), 1e-6);
    }

    @Test
    void diffuseReflectanceStoresTheSquareRootOfTheLinearMean() {
        assertEquals(-1, AtlasOptics.packReflectance(0, 0, 0, 0));
        assertEquals(0xff80b4, AtlasOptics.packReflectance(4, 1, 2, 4));
        assertEquals(0x000000, AtlasOptics.packReflectance(0, 0, 0, 1));
    }

    @Test
    void spectralFlamesKeepTheBrightColouredSampleInLinearLight() {
        int green = 0xff99eb99;
        assertTrue(AtlasOptics.flameEnergy(green) > AtlasOptics.flameEnergy(0xff55452e));
        assertEquals(0f, AtlasOptics.flameEnergy(0xfffdfdfd));
        assertEquals(0f, AtlasOptics.flameEnergy(0x0000ff00));
        assertEquals(0x62ff62, AtlasOptics.flameTint(green));
        assertEquals(0x00ff00, AtlasOptics.flameTint(0xff00c100));
        assertEquals(0xff0037, AtlasOptics.flameTint(0xffff0080));
    }

    @Test
    void holesAreClearAndFaintColorIsNotMultipliedInSrgb() {
        assertEquals(0xffffff, AtlasOptics.filter(0x11007700, 12));
        assertEquals(0xd3d3d3, AtlasOptics.filter(0xffffffff, 12));
        int copper = AtlasOptics.filter(0xffff8000, 12);
        assertEquals(211, copper >> 16);
        assertEquals(46, copper >> 8 & 255);
        assertTrue((copper & 255) > 0 && (copper & 255) < 4);
        int thin = AtlasOptics.filter(0x80ff8000, 12);
        assertTrue((thin >> 8 & 255) > (copper >> 8 & 255));
        assertEquals(copper, AtlasOptics.filter(0xffff8000, 12 | 256));
        assertEquals(35, AtlasOptics.filter(0xffffffff, 12 | 512) >> 16);
        assertEquals(178, AtlasOptics.filter(0xffffffff, 10) >> 16);
        assertEquals(96, AtlasOptics.filter(0xffffffff, 13) >> 16);
        assertEquals(195, AtlasOptics.filter(0xffffffff, 23) >> 16);
    }
}
