package dev.luciora.client.material;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.TreeSet;
import java.util.function.Function;

import com.google.gson.GsonBuilder;
import com.google.gson.JsonArray;
import com.google.gson.JsonObject;
import dev.luciora.client.material.MaterialRules.Kind;
import dev.luciora.diagnostics.SurfaceMaterial;
import net.minecraft.core.Registry;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.tags.BlockTags;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.Item;
import net.minecraft.world.level.block.Block;

/** Generate editable layer-four rules from registry defaults, independent of the active overrides. */
public final class MaterialTemplates {
    public record Export(Path relativePath, int rules) {
    }

    private record Recommendation(SurfaceMaterial material, String comment, boolean dynamicLight) {
        Recommendation(SurfaceMaterial material, String comment) {
            this(material, comment, false);
        }
    }

    private MaterialTemplates() {
    }

    public static Set<String> namespaces() {
        var names = new TreeSet<String>();
        for (Registry<?> registry : List.of(BuiltInRegistries.BLOCK, BuiltInRegistries.FLUID,
                BuiltInRegistries.ITEM, BuiltInRegistries.ENTITY_TYPE)) {
            registry.keySet().forEach(id -> names.add(id.getNamespace()));
        }
        return names;
    }

    public static Export export(Path game, String namespace, boolean overwrite) throws IOException {
        if (namespace.isEmpty() || !Identifier.isValidNamespace(namespace) || namespace.equals(".") || namespace.equals("..")) {
            throw new IllegalArgumentException("Invalid namespace " + namespace);
        }
        JsonArray rules = new JsonArray();
        collect(rules, namespace, Kind.BLOCKS, BuiltInRegistries.BLOCK, MaterialTemplates::block);
        collect(rules, namespace, Kind.FLUIDS, BuiltInRegistries.FLUID, fluid ->
                new Recommendation(MaterialDefaults.fluid(fluid.defaultFluidState()), "fog=" + fluid.getFogType()));
        collect(rules, namespace, Kind.ITEMS, BuiltInRegistries.ITEM, MaterialTemplates::item);
        collect(rules, namespace, Kind.ENTITIES, BuiltInRegistries.ENTITY_TYPE, type ->
                new Recommendation(SurfaceMaterial.DEFAULT, "category=" + type.getCategory().getName()));
        if (rules.isEmpty()) {
            throw new IllegalArgumentException("No exportable registry entries for " + namespace);
        }

        Path relative = Path.of("config", "luciora", "materials", namespace + ".json");
        Path file = game.resolve(relative);
        Files.createDirectories(file.getParent());
        Path temporary = Files.createTempFile(file.getParent(), ".luciora-", ".tmp");
        try {
            var gson = new GsonBuilder().setPrettyPrinting().disableHtmlEscaping().create();
            Files.writeString(temporary, gson.toJson(rules) + "\n");
            if (overwrite) {
                Files.move(temporary, file, StandardCopyOption.REPLACE_EXISTING);
            } else {
                Files.move(temporary, file);
            }
        } finally {
            Files.deleteIfExists(temporary);
        }
        return new Export(relative, rules.size());
    }

    private static Recommendation item(Item item) {
        if (item instanceof BlockItem) {
            return null;
        }
        // Component data is only bound after the initial registry bootstrap.
        String hint = BuiltInRegistries.ITEM.wrapAsHolder(item).areComponentsBound()
                ? "max_stack=" + item.getDefaultMaxStackSize() : "non-block item";
        return new Recommendation(SurfaceMaterial.DEFAULT, hint);
    }

    private static Recommendation block(Block block) {
        var state = block.defaultBlockState();
        boolean dynamic = block.getStateDefinition().getPossibleStates().stream()
                .anyMatch(other -> other.getLightEmission() != state.getLightEmission());
        String sound = state.getSounds().map(key -> key.identifier().toString()).orElse("none");
        StringBuilder hint = new StringBuilder("sound=").append(sound).append(", light=").append(state.getLightEmission());
        if (dynamic) {
            hint.append(" (state-dependent)");
        }
        if (!state.getFluidState().isEmpty()) {
            hint.append(", fluid=").append(BuiltInRegistries.FLUID.getKey(state.getFluidState().getType()));
        }
        for (var tag : List.of(BlockTags.LEAVES, BlockTags.SAPLINGS, BlockTags.FLOWERS, BlockTags.CROPS)) {
            if (state.is(tag)) {
                hint.append(", #").append(tag.location());
            }
        }
        return new Recommendation(MaterialDefaults.block(state), hint.toString(), dynamic);
    }

    private static <T> void collect(JsonArray rules, String namespace, Kind kind, Registry<T> registry,
                                    Function<T, Recommendation> recommend) {
        var groups = new LinkedHashMap<Recommendation, JsonArray>();
        registry.keySet().stream().filter(id -> id.getNamespace().equals(namespace)).sorted().forEach(id -> {
            var recommendation = recommend.apply(registry.getValue(id));
            if (recommendation != null) {
                groups.computeIfAbsent(recommendation, ignored -> new JsonArray()).add(id.toString());
            }
        });
        groups.forEach((recommendation, ids) -> {
            var rule = new JsonObject();
            rule.add(kind.name().toLowerCase(Locale.ROOT), ids);
            rule.addProperty("comment", recommendation.comment);
            SurfaceMaterial material = recommendation.material;
            rule.addProperty("archetype", material.archetype().name().toLowerCase(Locale.ROOT));
            rule.addProperty("translucency_family", material.translucencyFamily().name().toLowerCase(Locale.ROOT));
            rule.addProperty("wind_mode", material.windMode().name().toLowerCase(Locale.ROOT));
            rule.addProperty("roughness", material.roughness());
            rule.addProperty("metallic", material.metallic());
            rule.addProperty("reflectance", material.reflectance());
            if (!recommendation.dynamicLight) {
                rule.addProperty("emission", material.emission());
            }
            rule.addProperty("porosity", material.porosity());
            rule.addProperty("subsurface", material.subsurface());
            rule.addProperty("upward_normal_weight", material.upwardNormalWeight());
            rule.addProperty("wind_strength", material.windStrength());
            rule.addProperty("reactive_weight", material.reactiveWeight());
            rules.add(rule);
        });
    }
}
