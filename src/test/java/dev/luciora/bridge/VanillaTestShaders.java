package dev.luciora.bridge;

import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import dev.luciora.client.renderpearl.ShaderOrigins;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.net.JarURLConnection;
import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.Map;
import java.util.Objects;
import java.util.concurrent.ConcurrentHashMap;
import java.util.jar.JarEntry;
import net.minecraft.resources.Identifier;

class VanillaTestShaders implements ShaderSource {
    private final Map<Identifier, CachedIncludeSource> includes = new ConcurrentHashMap<>();
    private final Map<Identifier, String> overrides;

    VanillaTestShaders() {
        this(Map.of());
    }

    VanillaTestShaders(Map<Identifier, String> overrides) {
        this.overrides = overrides;
        try {
            var url = Objects.requireNonNull(getClass().getResource("/assets/minecraft/shaders/core/entity.vsh"));
            var connection = (JarURLConnection)url.openConnection();
            connection.setUseCaches(false);
            try (var jar = connection.getJarFile()) {
                var files = new HashSet<Identifier>();
                jar.stream().filter(entry -> !entry.isDirectory()).map(JarEntry::getName).filter(name -> name.startsWith("assets/minecraft/shaders/")).map(name -> Identifier.withDefaultNamespace(name.substring("assets/minecraft/".length()))).filter(file -> !overrides.containsKey(file)).forEach(files::add);
                ShaderOrigins.attach(this, files);
            }
        } catch (IOException failure) {
            throw new UncheckedIOException(failure);
        }
    }

    String load(Identifier id, String path) {
        var override = overrides.get(Identifier.fromNamespaceAndPath(id.getNamespace(), "shaders/" + path));
        if (override != null)
            return override;
        String resource = "/assets/" + id.getNamespace() + "/shaders/" + path;
        try (var stream = getClass().getResourceAsStream(resource)) {
            if (stream == null)
                throw new IllegalStateException("Missing game resource " + resource);
            return new String(stream.readAllBytes(), StandardCharsets.UTF_8);
        } catch (IOException error) {
            throw new UncheckedIOException(error);
        }
    }
    @Override
    public String getShader(Identifier id, ShaderType type) {
        return load(id, id.getPath() + (type == ShaderType.VERTEX ? ".vsh" : ".fsh"));
    }
    @Override
    public CachedIncludeSource getInclude(Identifier id) {
        return includes.computeIfAbsent(id, key -> CachedIncludeSource.create(key, load(key, "include/" + key.getPath())));
    }
    @Override
    public void close() {
        includes.values().forEach(CachedIncludeSource::close);
    }
}
