package dev.luciora.client.world;

import java.util.ArrayList;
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

    public void record(String path, String pack, String source) {
        if (!pack.equals("vanilla")) {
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

    public boolean vanilla(String file) {
        return vanilla(file, new HashSet<>());
    }

    private boolean vanilla(String file, Set<String> visited) {
        var imports = dependencies.get(file);
        if (imports == null) {
            return false;
        }
        if (visited.add(file)) {
            for (String name : imports) {
                if (!vanilla(name, visited)) {
                    return false;
                }
            }
        }
        return true;
    }
}
