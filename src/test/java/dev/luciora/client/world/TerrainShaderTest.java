package dev.luciora.client.world;

import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.List;

import org.junit.jupiter.api.Test;

final class TerrainShaderTest {
    private static final String VERTEX = "minecraft:shaders/core/terrain.vsh";
    private static final String INCLUDE = "minecraft:shaders/include/";

    @Test
    void equivalentTerrainRequiresTheExactVertexSourceAndVanillaImports() throws IOException {
        var origins = new ShaderOrigins();
        for (var name : List.of("fog", "globals", "projection", "sample_lightmap", "terrainglobals", "chunksection")) {
            origins.record(INCLUDE + name + ".glsl", "vanilla", "");
        }
        var resources = getClass().getClassLoader().getResources("assets/minecraft/shaders/core/terrain.vsh");
        boolean found = false;
        while (resources.hasMoreElements()) {
            try (var stream = resources.nextElement().openStream()) {
                var source = new String(stream.readAllBytes(), StandardCharsets.UTF_8);
                if (!source.contains("C_EXTENDED_TERRAIN_VERTEX_COLORS")) {
                    continue;
                }
                found = true;
                origins.record(VERTEX, "fabric-renderer-api-v1", source);
                assertNull(origins.terrainEvidence(VERTEX, true));
                assertFalse(origins.vanilla(VERTEX));
                origins.record(VERTEX, "fabric-renderer-api-v1", source + "// modified");
                assertNotNull(origins.terrainEvidence(VERTEX, true));
                origins.record(VERTEX, "fabric-renderer-api-v1", source);
                origins.record(INCLUDE + "fog.glsl", "custom", "");
                assertNotNull(origins.terrainEvidence(VERTEX, true));
                origins.record(INCLUDE + "fog.glsl", "vanilla", "");
            }
        }
        assertTrue(found, "Missing extended terrain vertex fixture");
    }
}
