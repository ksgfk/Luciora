package dev.luciora.client.material;

import java.io.IOException;
import java.io.Reader;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.EnumMap;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import dev.luciora.diagnostics.LucioraDiagnostics;
import dev.luciora.diagnostics.SurfaceMaterial;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.PackResources;
import net.minecraft.server.packs.resources.Resource;
import net.minecraft.server.packs.resources.ResourceManager;

/** Merge individual fields before applying them to a state-specific heuristic. */
final class MaterialRules {
    enum Kind {
        BLOCKS, FLUIDS, ITEMS, ENTITIES, EQUIPMENT
    }

    private record Asset(Identifier name, Resource resource, int priority) {
    }

    private final EnumMap<Kind, Map<Identifier, JsonObject>> rules = new EnumMap<>(Kind.class);

    MaterialRules() {
        for (Kind kind : Kind.values()) {
            rules.put(kind, new HashMap<>());
        }
    }

    static MaterialRules load(ResourceManager resources, Path game) {
        return load(FabricLoader.getInstance().getModContainer("luciora").orElseThrow().getRootPaths(), resources, game);
    }

    static MaterialRules load(List<Path> roots, ResourceManager resources, Path game) {
        MaterialRules result = new MaterialRules();
        // Read the mod's own files directly so packs cannot shadow the base of a partial override.
        for (Path root : roots) {
            result.directory(root.resolve("assets/luciora/materials"));
        }
        result.packs(resources);
        result.directory(game.resolve("config/luciora/materials"));
        return result;
    }

    private void directory(Path directory) {
        if (!Files.isDirectory(directory)) {
            return;
        }
        try (var paths = Files.list(directory)) {
            for (Path file : paths.filter(path -> path.toString().endsWith(".json")).sorted().toList()) {
                try (Reader reader = Files.newBufferedReader(file)) {
                    read(reader);
                } catch (IOException | RuntimeException failure) {
                    LucioraDiagnostics.warn("Ignoring material file " + file, failure);
                }
            }
        } catch (IOException failure) {
            LucioraDiagnostics.warn("Cannot list materials in " + directory, failure);
        }
    }

    void packs(ResourceManager resources) {
        Map<PackResources, Integer> order = new IdentityHashMap<>();
        resources.listPacks().forEachOrdered(pack -> order.put(pack, order.size()));
        List<Asset> files = new ArrayList<>();
        resources.listResourceStacks("luciora/materials", id -> id.getPath().endsWith(".json"))
                .forEach((name, stack) -> {
                    for (Resource resource : stack) {
                        files.add(new Asset(name, resource, order.getOrDefault(resource.source(), -1)));
                    }
                });
        files.sort(Comparator.comparingInt(Asset::priority).thenComparing(Asset::name));
        for (var file : files) {
            try (var reader = file.resource.openAsReader()) {
                read(reader);
            } catch (IOException | RuntimeException failure) {
                LucioraDiagnostics.warn("Ignoring material file " + file.name + " in " + file.resource.sourcePackId(), failure);
            }
        }
    }

    void read(Reader reader) {
        // Validate the whole file before changing any lower-priority rule.
        List<Runnable> changes = new ArrayList<>();
        for (var element : JsonParser.parseReader(reader).getAsJsonArray()) {
            JsonObject fields = element.getAsJsonObject();
            var comment = fields.remove("comment");
            if (comment != null && (!comment.isJsonPrimitive() || !comment.getAsJsonPrimitive().isString())) {
                throw new IllegalArgumentException("Material comment must be a string");
            }
            int start = changes.size();
            for (Kind kind : Kind.values()) {
                var targets = fields.remove(kind.name().toLowerCase(Locale.ROOT));
                if (targets != null) {
                    for (var target : targets.getAsJsonArray()) {
                        Identifier id = Identifier.parse(target.getAsString());
                        changes.add(() -> {
                            var merged = rules.get(kind).computeIfAbsent(id, ignored -> new JsonObject());
                            fields.entrySet().forEach(field -> merged.add(field.getKey(), field.getValue()));
                        });
                    }
                }
            }
            if (changes.size() == start || fields.isEmpty()) {
                throw new IllegalArgumentException("Expected material selectors and fields");
            }
            for (String key : fields.keySet()) {
                switch (key) {
                    case "archetype", "translucency_family", "wind_mode", "roughness", "metallic", "reflectance",
                            "emission", "porosity", "subsurface", "upward_normal_weight", "wind_strength", "reactive_weight" -> { }
                    default -> throw new IllegalArgumentException("Unknown material field " + key);
                }
            }
            apply(fields, SurfaceMaterial.DEFAULT);
        }
        changes.forEach(Runnable::run);
    }

    Iterable<Identifier> equipment() {
        return rules.get(Kind.EQUIPMENT).keySet().stream().sorted().toList();
    }

    SurfaceMaterial resolve(Kind kind, Identifier id, SurfaceMaterial base) {
        var fields = rules.get(kind).get(id);
        return fields == null ? base : apply(fields, base);
    }

    private static SurfaceMaterial apply(JsonObject fields, SurfaceMaterial base) {
        return new SurfaceMaterial(choice(fields, "archetype", base.archetype()),
                choice(fields, "translucency_family", base.translucencyFamily()), choice(fields, "wind_mode", base.windMode()),
                number(fields, "roughness", base.roughness()), number(fields, "metallic", base.metallic()),
                number(fields, "reflectance", base.reflectance()), number(fields, "emission", base.emission()),
                number(fields, "porosity", base.porosity()), number(fields, "subsurface", base.subsurface()),
                number(fields, "upward_normal_weight", base.upwardNormalWeight()), number(fields, "wind_strength", base.windStrength()),
                number(fields, "reactive_weight", base.reactiveWeight()));
    }

    private static <T extends Enum<T>> T choice(JsonObject fields, String key, T fallback) {
        return fields.has(key) ? Enum.valueOf(fallback.getDeclaringClass(), fields.get(key).getAsString().toUpperCase(Locale.ROOT)) : fallback;
    }

    private static float number(JsonObject fields, String key, float fallback) {
        if (!fields.has(key)) {
            return fallback;
        }
        var field = fields.getAsJsonPrimitive(key);
        float value = field.getAsFloat();
        if (!field.isNumber() || !Float.isFinite(value) || value < 0 ||
                value > 1 && !key.equals("emission") && !key.equals("wind_strength")) {
            throw new IllegalArgumentException("Invalid material " + key + " = " + field);
        }
        return value;
    }
}
