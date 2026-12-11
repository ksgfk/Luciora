package dev.luciora.client.renderpearl;

import com.google.gson.GsonBuilder;
import com.google.gson.JsonElement;
import com.google.gson.JsonParser;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.pipeline.ColorTargetState;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import dev.luciora.harness.catalog.VanillaPipelineCatalog;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.net.JarURLConnection;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.TreeMap;
import java.util.TreeSet;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.resources.Identifier;

/** Generates source identities and active dependencies from the same Minecraft JAR as the pipeline catalog. */
public final class ExportVanillaShaderInputs implements ShaderSource {
    private static final Pattern INCLUDE = Pattern.compile("(?m)^\\s*#include\\s+<([^>]+)>\\s*$");
    private final Path assets;
    private final Map<Identifier, CachedIncludeSource> includes = new HashMap<>();
    private final Map<Identifier, String> expanded = new HashMap<>();
    private final Map<String, String> files = new TreeMap<>();
    private final Map<String, VanillaShaderInputs.Variant> variants = new TreeMap<>();

    private ExportVanillaShaderInputs(Path assets) {
        this.assets = assets;
    }

    public static void write(List<VanillaPipelineCatalog.Entry> entries, Path output) throws Exception {
        var url = Objects.requireNonNull(ExportVanillaShaderInputs.class.getResource("/assets/minecraft/shaders/core/entity.vsh"));
        var connection = (JarURLConnection)url.openConnection();
        try (var jar = FileSystems.newFileSystem(Path.of(connection.getJarFileURL().toURI()));
             var source = new ExportVanillaShaderInputs(jar.getPath("/assets"))) {
            var fields = new TreeSet<String>();
            for (var entry : entries) {
                for (String name : entry.names()) {
                    if (!name.contains(":"))
                        fields.add(name.split("/", 2)[0]);
                }
                source.index(entry.pipeline());
            }
            var chains = new TreeMap<String, String>();
            var definitions = new TreeMap<String, JsonElement>();
            var post = source.assets.resolve("minecraft/post_effect");
            try (var paths = Files.walk(post)) {
                for (var path : paths.filter(p -> p.toString().endsWith(".json")).sorted().toList()) {
                    String name = post.relativize(path).toString();
                    var json = JsonParser.parseString(Files.readString(path));
                    String id = "minecraft:" + name.substring(0, name.length() - ".json".length());
                    chains.put(id, LucioraPrograms.digest(json.toString()));
                    definitions.put(id, json);
                    for (var pass : json.getAsJsonObject().getAsJsonArray("passes")) {
                        var stage = pass.getAsJsonObject();
                        var fs = Identifier.parse(stage.get("fragment_shader").getAsString());
                        var vs = Identifier.parse(stage.get("vertex_shader").getAsString());
                        source.index(RenderPipeline.builder(RenderPipelines.GLOBALS_SNIPPET).withPrimitiveTopology(PrimitiveTopology.TRIANGLES).withLocation(fs).withVertexShader(vs).withFragmentShader(fs).withColorTargetState(ColorTargetState.DEFAULT).build());
                    }
                }
            }
            var index = new TreeMap<>(Map.of("fields", fields, "files", source.files, "variants", source.variants, "chains", chains));
            var gson = new GsonBuilder().setPrettyPrinting().create();
            Files.writeString(output, gson.toJson(index) + "\n");
            Files.writeString(output.resolveSibling("post-chains.json"), gson.toJson(definitions) + "\n");
        }
    }

    private String read(Identifier file) {
        try {
            return Files.readString(assets.resolve(file.getNamespace()).resolve(file.getPath())).replace("\r\n", "\n").replace('\r', '\n');
        } catch (IOException error) {
            throw new UncheckedIOException("Cannot read " + file, error);
        }
    }

    // Program keys include the full expanded stages. The shaderc callbacks below track only active includes.
    private String expand(Identifier file, Set<Identifier> stack) {
        String cached = expanded.get(file);
        if (cached != null)
            return cached;
        if (!stack.add(file))
            throw new IllegalArgumentException("Recursive include at " + file);
        String result = INCLUDE.matcher(read(file)).replaceAll(m -> Matcher.quoteReplacement(expand(Identifier.parse(m.group(1)).withPrefix("shaders/include/"), stack)));
        stack.remove(file);
        expanded.put(file, result);
        return result;
    }

    private void index(RenderPipeline pipeline) {
        var vs = pipeline.getShaders().get(ShaderType.VERTEX);
        var fs = pipeline.getShaders().get(ShaderType.FRAGMENT);
        var defines = pipeline.getShaderDefines();
        String signature = LucioraPrograms.key(vs.toString(), fs.toString(), defines);
        if (variants.containsKey(signature))
            return;
        String vertex = getShader(vs, ShaderType.VERTEX), fragment = getShader(fs, ShaderType.FRAGMENT);
        var preprocessed = GlslInputs.preprocess(pipeline, this, vertex, fragment);
        var active = preprocessed.includes();
        var attachments = new TreeMap<String, Integer>();
        GlslTranslator.INPUT_ATTACHMENT.matcher(preprocessed.fragment()).results().forEach(match ->
            attachments.put(match.group(3), Integer.parseInt(match.group(1))));
        var vsFile = vs.withPrefix("shaders/").withSuffix(ShaderType.VERTEX.getExtension());
        var fsFile = fs.withPrefix("shaders/").withSuffix(ShaderType.FRAGMENT.getExtension());
        files.put(vsFile.toString(), LucioraPrograms.digest(vertex));
        files.put(fsFile.toString(), LucioraPrograms.digest(fragment));
        active.forEach((id, digest) -> files.put(Identifier.parse(id).withPrefix("shaders/include/").toString(), digest));
        String program = LucioraPrograms.key(expand(vsFile, new HashSet<>()), expand(fsFile, new HashSet<>()), defines);
        variants.put(signature, new VanillaShaderInputs.Variant(program, active.keySet().stream().sorted().toList(), attachments));
    }

    @Override
    public String getShader(Identifier id, ShaderType type) {
        return read(id.withPrefix("shaders/").withSuffix(type.getExtension()));
    }

    @Override
    public CachedIncludeSource getInclude(Identifier id) {
        return includes.computeIfAbsent(id, key -> CachedIncludeSource.create(key, read(key.withPrefix("shaders/include/"))));
    }

    @Override
    public void close() {
        includes.values().forEach(CachedIncludeSource::close);
    }
}
