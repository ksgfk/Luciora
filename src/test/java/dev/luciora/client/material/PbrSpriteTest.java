package dev.luciora.client.material;

import static dev.luciora.client.material.PbrMap.NORMAL;
import static dev.luciora.client.material.PbrMap.SPECULAR;
import static dev.luciora.client.material.PbrMap.rgba;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;

import net.minecraft.client.resources.metadata.animation.AnimationMetadataSection;
import net.minecraft.network.chat.Component;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.PackLocationInfo;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.PathPackResources;
import net.minecraft.server.packs.repository.PackSource;
import net.minecraft.server.packs.resources.MultiPackResourceManager;
import net.minecraft.server.packs.resources.ResourceMetadata;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

final class PbrSpriteTest {
    private static Optional<AnimationMetadataSection> metadata(String json) throws IOException {
        return ResourceMetadata.fromJsonStream(new ByteArrayInputStream(json.getBytes(StandardCharsets.UTF_8)))
                .getSection(AnimationMetadataSection.TYPE);
    }

    @Test
    void excludesOnlyPairedCompanionsFromVanillaColorFiltering(@TempDir Path root) throws IOException {
        Path directory = Files.createDirectories(root.resolve("assets/blocks/textures/block"));
        Files.createFile(directory.resolve("stone.png"));
        var location = new PackLocationInfo("blocks", Component.empty(), PackSource.DEFAULT, Optional.empty());
        var pack = new PathPackResources(location, root);
        try (var resources = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of(pack))) {
            var colors = new ArrayList<String>();
            var loader = PbrAtlases.colors((id, resource) -> {
                colors.add(id.toString());
                return null;
            }, resources);
            var file = resources.getResourceOrThrow(Identifier.parse("blocks:textures/block/stone.png"));
            for (String name : List.of("stone", "stone_n", "stone_s", "sign_s", "stone_side")) {
                loader.loadSprite(Identifier.parse("blocks:block/" + name), file);
            }
            assertEquals(List.of("blocks:block/stone", "blocks:block/sign_s", "blocks:block/stone_side"), colors);
        }
    }

    @Test
    void staticCompanionUsesEntireSheetEvenWithAnAnimatedBase() throws IOException {
        int[] sheet = {NORMAL.fill, rgba(128, 128, 5, 3)};
        var still = new PbrSprite(NORMAL, false, sheet, 1, 2, metadata("{}"), 16, 16, 5);
        assertFalse(still.animated());
        assertEquals(sheet[0], still.first()[0][0]);
        assertEquals(sheet[1], still.first()[0][255]);
        for (int tick = 0; tick < 100; tick++) {
            assertNull(still.tick());
        }
    }

    @Test
    void usesCompanionOrderDurationsAndInterpolatesEveryMipInPhysicalSpace() throws IOException {
        var animation = metadata("""
                {"animation":{"frametime":4,"frames":[1,{"index":0,"time":2}],"interpolate":true}}
                """);
        int[] sheet = {rgba(255, 128, 0, 255), rgba(128, 128, 240, 15)};
        var sprite = new PbrSprite(NORMAL, false, sheet, 1, 2, animation, 4, 4, 3);
        assertTrue(sprite.animated());
        assertEquals(sheet[1], sprite.first()[0][0]);
        for (int cycle = 0; cycle < 3; cycle++) {
            assertEquals(rgba(168, 128, 180, 75), sprite.tick()[0][0]);
            int[][] half = sprite.tick();
            for (int[] mip : half) {
                for (int pixel : mip) {
                    assertEquals(rgba(218, 128, 120, 135), pixel);
                }
            }
            assertEquals(rgba(248, 128, 60, 195), sprite.tick()[1][0]);
            assertEquals(sheet[0], sprite.tick()[0][0]);
            assertEquals(rgba(218, 128, 120, 135), sprite.tick()[2][0]);
            assertEquals(sheet[1], sprite.tick()[2][0]);
        }
    }

    @Test
    void interpolatesDecodedEmissionAndSkipsRepeatedFrames() throws IOException {
        int[] sheet = {rgba(38, 10, 0, 255), rgba(38, 230, 0, 16)};
        var blend = new PbrSprite(SPECULAR, false, sheet, 2, 1,
                metadata("""
                        {"animation":{"frametime":2,"interpolate":true}}
                        """), 1, 1, 1);
        assertEquals(rgba(217, 128, 71, 8), blend.tick()[0][0]);
        var steps = new PbrSprite(SPECULAR, false, sheet, 2, 1,
                metadata("""
                        {"animation":{"width":1,"height":1,"frames":[1,1,0],"frametime":2}}
                        """), 1, 1, 1);
        assertEquals(16, steps.first()[0][0] >>> 24);
        assertNull(steps.tick());
        assertNull(steps.tick());
        assertNull(steps.tick());
        assertEquals(SPECULAR.fill, steps.tick()[0][0]);
        assertNull(steps.tick());
        assertEquals(16, steps.tick()[0][0] >>> 24);
    }

    @Test
    void handlesGridCroppingAndRejectsInvalidTilesBeforeUpload() throws IOException {
        int[] sheet = {NORMAL.fill, NORMAL.fill, rgba(128, 128, 7, 8), NORMAL.fill};
        var tile = new PbrSprite(NORMAL, false, sheet, 2, 2, metadata("""
                {"animation":{"width":1,"height":1,"frames":[2]}}
                """), 1, 1, 1);
        assertFalse(tile.animated());
        assertEquals(sheet[2], tile.first()[0][0]);
        assertThrows(IllegalArgumentException.class, () -> new PbrSprite(NORMAL, false, sheet, 2, 2,
                metadata("{\"animation\":{\"frames\":[0,1]}}"), 1, 1, 1));
        assertThrows(IllegalArgumentException.class, () -> new PbrSprite(NORMAL, false, sheet, 2, 2,
                metadata("{\"animation\":{\"width\":3}}"), 1, 1, 1));
    }
}
