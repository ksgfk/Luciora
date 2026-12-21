package dev.luciora.client.material;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.io.StringReader;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Optional;

import dev.luciora.client.material.MaterialRules.Kind;
import dev.luciora.diagnostics.SurfaceMaterial;
import dev.luciora.diagnostics.SurfaceMaterial.Archetype;
import dev.luciora.diagnostics.SurfaceMaterial.Translucency;
import dev.luciora.diagnostics.SurfaceMaterial.Wind;
import net.minecraft.network.chat.Component;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.PackLocationInfo;
import net.minecraft.server.packs.PackType;
import net.minecraft.server.packs.PathPackResources;
import net.minecraft.server.packs.repository.PackSource;
import net.minecraft.server.packs.resources.MultiPackResourceManager;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

final class MaterialRulesTest {
    @Test
    void readsDirectoriesAndPackPriorityAcrossDifferentNamesAndStacks(@TempDir Path root) throws IOException {
        Path builtIn = root.resolve("mod");
        Path lower = root.resolve("low");
        Path upper = root.resolve("high");
        Path game = root.resolve("game");
        rule(builtIn, "assets/luciora/materials/base.json", "\"roughness\":0.9, \"metallic\":0.8, \"subsurface\":0.6");
        rule(lower, "assets/sample/luciora/materials/z.json", "\"roughness\":0.7, \"metallic\":0.6");
        rule(lower, "assets/sample/luciora/materials/shared.json", "\"porosity\":0.3, \"emission\":1");
        rule(upper, "assets/sample/luciora/materials/a.json", "\"roughness\":0.5, \"metallic\":0.4");
        rule(upper, "assets/sample/luciora/materials/shared.json", "\"emission\":2");
        rule(game, "config/luciora/materials/user.json", "\"roughness\":0.2");
        try (var manager = new MultiPackResourceManager(PackType.CLIENT_RESOURCES, List.of(pack(lower), pack(upper)))) {
            var rules = MaterialRules.load(List.of(builtIn), manager, game);
            var material = rules.resolve(Kind.BLOCKS, Identifier.parse("sample:panel"), SurfaceMaterial.DEFAULT);
            assertEquals(0.6F, material.subsurface());
            assertEquals(0.2F, material.roughness());
            assertEquals(0.4F, material.metallic());
            assertEquals(0.3F, material.porosity());
            assertEquals(2, material.emission());
            assertEquals(0.04F, material.reflectance());
        }
    }

    private static PathPackResources pack(Path root) {
        return new PathPackResources(new PackLocationInfo(root.toString(), Component.empty(), PackSource.DEFAULT, Optional.empty()), root);
    }

    private static void rule(Path root, String path, String values) throws IOException {
        Path file = root.resolve(path);
        Files.createDirectories(file.getParent());
        Files.writeString(file, "[{\"blocks\":[\"sample:panel\"]," + values + "}]");
    }

    @Test
    void mergesOnlySpecifiedFieldsAndInternsAcrossTargets() {
        var rules = new MaterialRules();
        var key = Identifier.parse("sample:panel");
        var base = new SurfaceMaterial(Archetype.METAL, Translucency.NONE, Wind.NONE, 0.4F, 0.9F, 0.65F, 0, 0, 0, 0, 0, 0);
        assertEquals(base, rules.resolve(Kind.BLOCKS, key, base));
        rules.read(new StringReader("""
                [{"blocks":["sample:panel"], "roughness":0.3, "reflectance":0.7}]
                """));
        assertEquals(0.3F, rules.resolve(Kind.BLOCKS, key, base).roughness());
        rules.read(new StringReader("""
                [{"blocks":["sample:panel"], "roughness":0.2, "wind_mode":"hanging", "wind_strength":2}]
                """));
        assertEquals(0.2F, rules.resolve(Kind.BLOCKS, key, base).roughness());
        rules.read(new StringReader("""
                [{"blocks":["sample:panel"], "roughness":0.1},
                 {"entities":["sample:panel"], "archetype":"metal", "roughness":0.1, "metallic":0.9,
                  "reflectance":0.7, "wind_mode":"hanging", "wind_strength":2}]
                """));
        var merged = rules.resolve(Kind.BLOCKS, key, base);
        assertEquals(new SurfaceMaterial(Archetype.METAL, Translucency.NONE, Wind.HANGING,
                0.1F, 0.9F, 0.7F, 0, 0, 0, 0, 2, 0), merged);
        var pool = new MaterialTable.Pool();
        assertEquals(0, pool.intern(SurfaceMaterial.DEFAULT));
        assertEquals(1, pool.intern(merged));
        assertEquals(1, pool.intern(rules.resolve(Kind.ENTITIES, key, SurfaceMaterial.DEFAULT)));
        assertEquals(2, pool.intern(base));
    }

    @Test
    void acceptsOnlyStringCommentsAndNeverTreatsThemAsParameters() {
        var rules = new MaterialRules();
        rules.read(new StringReader("""
                [{"blocks":["stone"],"comment":"sound=stone","roughness":0.25}]
                """));
        for (String value : List.of("null", "true", "1", "[]", "{}")) {
            assertThrows(IllegalArgumentException.class, () -> rules.read(new StringReader("""
                    [{"blocks":["stone"],"roughness":0.5,"comment":%s}]
                    """.formatted(value))));
        }
        assertThrows(IllegalArgumentException.class, () -> rules.read(new StringReader("""
                [{"blocks":["stone"],"comment":"only a hint"}]
                """)));
        assertEquals(0.25F, rules.resolve(Kind.BLOCKS, Identifier.parse("stone"), SurfaceMaterial.DEFAULT).roughness());
    }

    @Test
    void invalidFileCannotPartiallyOverrideEarlierRules() {
        var rules = new MaterialRules();
        assertThrows(IllegalArgumentException.class, () -> rules.read(new StringReader("""
                [{"items":["stone"],"roughness":0.1},{"fluids":["water"],"reactive_weight":1.1}]
                """)));
        assertEquals(SurfaceMaterial.DEFAULT, rules.resolve(Kind.ITEMS, Identifier.parse("stone"), SurfaceMaterial.DEFAULT));
    }

    @Test
    void neverWrapsAnUnsignedMaterialId() {
        var pool = new MaterialTable.Pool();
        for (int i = 1; i <= 65534; i++) {
            assertEquals(i, Short.toUnsignedInt(pool.intern(emitter(i))));
        }
        assertEquals(65534, Short.toUnsignedInt(pool.intern(emitter(65534))));
        assertThrows(IllegalArgumentException.class, () -> pool.intern(emitter(65535)));
    }

    private static SurfaceMaterial emitter(int light) {
        return new SurfaceMaterial(Archetype.EMISSIVE, Translucency.NONE, Wind.NONE, 1, 0, 0, light, 0, 0, 0, 0, 1);
    }
}
