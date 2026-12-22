package dev.luciora.client.world;

import java.util.ArrayList;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HexFormat;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.regex.Pattern;

/** Closed-world trust for the exact shader sources read in a single resource reload. */
public final class ShaderOrigins {
    private static final Pattern INCLUDE = Pattern.compile("(?m)^\\s*#\\s*(?:include|moj_import)\\s*[<\"]([^>\"]+)[>\"]");
    private final Map<String, List<String>> dependencies = new HashMap<>();

    private final Map<String, String> packs = new HashMap<>();

    // This pinned source adds the optional packed vertex color multiply. Other edits must fall back.
    private static boolean compatibleTerrain(String source) {
        try {
            var bytes = MessageDigest.getInstance("SHA-256").digest(source.getBytes(StandardCharsets.UTF_8));
            return HexFormat.of().formatHex(bytes).equals("7970377a00b9c4f702117a2345f24c208765301dd970f7d4b4e58e9249e87940");
        } catch (NoSuchAlgorithmException missing) {
            throw new IllegalStateException(missing);
        }
    }

    public void record(String path, String pack, String source) {
        packs.put(path, pack);
        if (!pack.equals("vanilla") && !(path.equals("minecraft:shaders/core/terrain.vsh")
                && pack.equals("fabric-renderer-api-v1") && compatibleTerrain(source))) {
            dependencies.remove(path);
            return;
        }
        List<String> imports = new ArrayList<>();
        var matcher = INCLUDE.matcher(source);
        while (matcher.find()) {
            String id = matcher.group(1);
            int colon = id.indexOf(':');
            imports.add((colon < 0 ? "minecraft" : id.substring(0, colon)) + ":shaders/include/" + id.substring(colon + 1));
        }
        dependencies.put(path, imports);
    }

    String evidence(String file) {
        return evidence(file, new HashSet<>(), false);
    }

    String terrainEvidence(String file, boolean allowEquivalent) {
        return evidence(file, new HashSet<>(), allowEquivalent);
    }

    private String evidence(String file, Set<String> visited, boolean allowEquivalent) {
        if (!visited.add(file)) {
            return null;
        }
        var imports = dependencies.get(file);
        if (imports == null || !allowEquivalent && !"vanilla".equals(packs.get(file))) {
            return file + " pack=" + packs.getOrDefault(file, "unresolved");
        }
        for (String name : imports) {
            var result = evidence(name, visited, false);
            if (result != null) {
                return result;
            }
        }
        return null;
    }

    public boolean vanilla(String file) {
        return evidence(file) == null;
    }
}
