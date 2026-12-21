package dev.luciora.client.material;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.io.StringReader;
import java.nio.file.FileAlreadyExistsException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

import com.google.gson.JsonParser;
import dev.luciora.client.material.MaterialRules.Kind;
import dev.luciora.diagnostics.SurfaceMaterial;
import dev.luciora.diagnostics.SurfaceMaterial.Archetype;
import dev.luciora.diagnostics.SurfaceMaterial.Translucency;
import dev.luciora.diagnostics.SurfaceMaterial.Wind;
import net.minecraft.SharedConstants;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.server.Bootstrap;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.equipment.EquipmentAssets;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.properties.BlockStateProperties;
import org.junit.jupiter.api.BeforeAll;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

final class MaterialTemplatesTest {
    private static final Path VANILLA = Path.of("src/client/resources/assets/luciora/materials/vanilla.json");

    @BeforeAll
    static void bootstrap() {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
    }

    private static MaterialRules read(String json) {
        var rules = new MaterialRules();
        rules.read(new StringReader(json));
        return rules;
    }

    @Test
    void builtInSelectorsExistAndCoverVanillaEquipment() throws IOException {
        String json = Files.readString(VANILLA);
        read(json);
        Set<Identifier> equipment = new HashSet<>();
        for (var key : List.of(EquipmentAssets.LEATHER, EquipmentAssets.COPPER, EquipmentAssets.CHAINMAIL,
                EquipmentAssets.IRON, EquipmentAssets.GOLD, EquipmentAssets.DIAMOND, EquipmentAssets.TURTLE_SCUTE,
                EquipmentAssets.NETHERITE, EquipmentAssets.ARMADILLO_SCUTE, EquipmentAssets.ELYTRA, EquipmentAssets.SADDLE,
                EquipmentAssets.TRADER_LLAMA, EquipmentAssets.TRADER_LLAMA_BABY)) {
            equipment.add(key.identifier());
        }
        EquipmentAssets.CARPETS.values().forEach(key -> equipment.add(key.identifier()));
        EquipmentAssets.HARNESSES.values().forEach(key -> equipment.add(key.identifier()));
        Set<Identifier> declared = new HashSet<>();
        for (var element : JsonParser.parseString(json).getAsJsonArray()) {
            var rule = element.getAsJsonObject();
            for (Kind kind : Kind.values()) {
                var ids = rule.getAsJsonArray(kind.name().toLowerCase(Locale.ROOT));
                if (ids == null) {
                    continue;
                }
                assertFalse(ids.isEmpty());
                for (var value : ids) {
                    Identifier id = Identifier.parse(value.getAsString());
                    assertFalse(id.getNamespace().isEmpty() || id.getPath().isEmpty());
                    boolean valid = switch (kind) {
                        case BLOCKS -> BuiltInRegistries.BLOCK.containsKey(id);
                        case FLUIDS -> BuiltInRegistries.FLUID.containsKey(id);
                        case ITEMS -> BuiltInRegistries.ITEM.containsKey(id);
                        case ENTITIES -> BuiltInRegistries.ENTITY_TYPE.containsKey(id);
                        case EQUIPMENT -> declared.add(id) && equipment.contains(id);
                    };
                    assertTrue(valid, kind + " " + id);
                }
            }
        }
        assertEquals(equipment, declared);
    }

    @Test
    void calibratesSpecialSurfacesWithoutFreezingStateDependentLight() throws IOException {
        var table = new MaterialTable(read(Files.readString(VANILLA)));
        for (String path : List.of("redstone_lamp", "redstone_torch", "copper_bulb", "waxed_oxidized_copper_bulb", "campfire")) {
            var block = BuiltInRegistries.BLOCK.getOptional(Identifier.parse(path)).orElseThrow();
            for (boolean lit : List.of(false, true)) {
                var state = block.defaultBlockState().setValue(BlockStateProperties.LIT, lit);
                float emission = table.entries().get(table.forBlock(state)).emission();
                assertEquals(state.getLightEmission() / 15F, emission, path);
                assertEquals(lit, emission > 0, path);
            }
        }
        assertEquals(Wind.HANGING, table.entries().get(table.forBlock(Blocks.CAVE_VINES.defaultBlockState())).windMode());
        assertEquals(Archetype.AMETHYST, table.entries().get(table.forBlock(Blocks.SMALL_AMETHYST_BUD.defaultBlockState())).archetype());
    }

    @Test
    void comparesResolvedTerrainAndInternsEquipmentInIdentifierOrder() {
        String a = "{\"equipment\":[\"sample:a\"],\"roughness\":0.2}";
        String z = "{\"equipment\":[\"sample:z\"],\"roughness\":0.8}";
        var before = new MaterialTable(read("[" + z + "," + a + "]"));
        var reordered = new MaterialTable(read("[" + a + "," + z + "]"));
        assertEquals(before.entries(), reordered.entries());
        assertTrue(before.equipment("sample:a") < before.equipment("sample:z"));
        assertFalse(before.terrainChanged(reordered));
        var itemsOnly = new MaterialTable(read("""
                [{"items":["stick"],"roughness":0.35},{"entities":["armor_stand"],"metallic":0.2}]
                """));
        assertFalse(itemsOnly.terrainChanged(before));
        var changed = new MaterialTable(read("""
                [{"blocks":["stone"],"metallic":0.6}]
                """));
        assertTrue(changed.terrainChanged(before));
        var water = new MaterialTable(read("""
                [{"fluids":["water"],"roughness":0.99}]
                """));
        assertTrue(water.terrainChanged(before));
    }

    @Test
    void rejectsInvalidNamespacesAndNeverCreatesEmptyFiles(@TempDir Path game) {
        for (String name : List.of("", ".", "..", "Upper", "a:b", "../minecraft", "foo\\bar", "unknown_0.1-test")) {
            assertThrows(IllegalArgumentException.class, () -> MaterialTemplates.export(game, name, true));
        }
        assertFalse(Files.exists(game.resolve("config")));
        assertTrue(MaterialTemplates.namespaces().contains("minecraft"));
    }

    @Test
    void roundTripsEveryExportedDefaultAndProtectsExistingFiles(@TempDir Path game) throws IOException {
        var export = MaterialTemplates.export(game, "minecraft", false);
        assertEquals(Path.of("config/luciora/materials/minecraft.json"), export.relativePath());
        Path file = game.resolve(export.relativePath());
        String json = Files.readString(file);
        Files.writeString(file, "user edits");
        assertThrows(FileAlreadyExistsException.class, () -> MaterialTemplates.export(game, "minecraft", false));
        assertEquals("user edits", Files.readString(file));
        assertEquals(export, MaterialTemplates.export(game, "minecraft", true));
        assertEquals(json, Files.readString(file));
        var rules = read(json);
        var array = JsonParser.parseString(json).getAsJsonArray();
        assertEquals(export.rules(), array.size());
        Set<String> seen = new HashSet<>();
        for (var element : array) {
            var rule = element.getAsJsonObject();
            assertFalse(rule.get("comment").getAsString().isBlank());
            for (Kind kind : Kind.values()) {
                var ids = rule.getAsJsonArray(kind.name().toLowerCase(Locale.ROOT));
                if (ids == null) {
                    continue;
                }
                String previous = "";
                for (var value : ids) {
                    Identifier id = Identifier.parse(value.getAsString());
                    assertEquals("minecraft", id.getNamespace());
                    assertTrue(previous.compareTo(id.getPath()) < 0);
                    previous = id.getPath();
                    assertTrue(seen.add(kind + " " + id));
                    var expected = switch (kind) {
                        case BLOCKS -> MaterialDefaults.block(BuiltInRegistries.BLOCK.getOptional(id).orElseThrow().defaultBlockState());
                        case FLUIDS -> MaterialDefaults.fluid(BuiltInRegistries.FLUID.getOptional(id).orElseThrow().defaultFluidState());
                        case ITEMS -> {
                            assertFalse(BuiltInRegistries.ITEM.getOptional(id).orElseThrow() instanceof BlockItem);
                            yield SurfaceMaterial.DEFAULT;
                        }
                        case ENTITIES -> SurfaceMaterial.DEFAULT;
                        case EQUIPMENT -> throw new AssertionError(id);
                    };
                    float light = rule.has("emission") ? 2 : expected.emission();
                    var base = new SurfaceMaterial(Archetype.METAL, Translucency.TRANSLUCENT_SURFACE, Wind.HANGING,
                            0.123F, 0.123F, 0.123F, light, 0.123F, 0.123F, 0.123F, 0.123F, 0.123F);
                    assertEquals(expected, rules.resolve(kind, id, base), id.toString());
                }
            }
        }
        assertEquals(BuiltInRegistries.BLOCK.size() + BuiltInRegistries.FLUID.size() + BuiltInRegistries.ENTITY_TYPE.size()
                + BuiltInRegistries.ITEM.stream().filter(item -> !(item instanceof BlockItem)).count(), seen.size());
        var lit = Blocks.REDSTONE_LAMP.defaultBlockState().setValue(BlockStateProperties.LIT, true);
        assertNotEquals(0F, rules.resolve(Kind.BLOCKS, Identifier.parse("redstone_lamp"), MaterialDefaults.block(lit)).emission());
    }
}
