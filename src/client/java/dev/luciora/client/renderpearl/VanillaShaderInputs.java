package dev.luciora.client.renderpearl;

import com.google.gson.Gson;
import com.mojang.blaze3d.pipeline.PipelineCache;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.UncheckedIOException;
import java.nio.charset.StandardCharsets;
import java.util.Collections;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.function.Supplier;
import net.minecraft.client.renderer.ShaderDefines;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.resources.Identifier;

/** The offline catalog names vanilla static fields and the files read by each preprocessed variant. */
final class VanillaShaderInputs {
    // Indigo changes face alpha and adds a per-corner tint without changing the packed strides.
    private static final String INDIGO_TERRAIN_SHA256 = "7970377a00b9c4f702117a2345f24c208765301dd970f7d4b4e58e9249e87940";
    private static final String EXTENDED_COLOR = "C_EXTENDED_TERRAIN_VERTEX_COLORS";

    record Variant(String program, List<String> includes, Map<String, Integer> inputAttachments) {}
    private record Catalog(List<String> fields, Map<String, String> files, Map<String, Variant> variants, Map<String, String> chains) {}
    record Match(String program, ShaderOrigins.Kind origin) {}
    static final VanillaShaderInputs INSTANCE = new VanillaShaderInputs();

    private final Catalog catalog;
    private final Set<RenderPipeline> originalPipelines = Collections.newSetFromMap(new IdentityHashMap<>());

    private VanillaShaderInputs() {
        try (var resource = Objects.requireNonNull(getClass().getResourceAsStream("/assets/luciora/shaderpacks/vanilla-inputs.json"));
             var reader = new InputStreamReader(resource, StandardCharsets.UTF_8)) {
            catalog = new Gson().fromJson(reader, Catalog.class);
            RenderPipelines.staticPipelinesToPrecompile().map(PipelineCache.Key::pipeline).forEach(originalPipelines::add);
        } catch (IOException error) {
            throw new UncheckedIOException(error);

        }
    }

    boolean isOriginal(RenderPipeline pipeline, ShaderSource source) {
        return originalPipelines.contains(pipeline) || RenderPipelines.DYNAMIC_PIPELINES_CACHE.containsValue(pipeline) || ShaderOrigins.isVanillaPostStage(pipeline, source, ShaderOrigins.reload(source), catalog.chains());
    }

    static boolean extendedTerrain(RenderPipeline pipeline) {
        return pipeline.getShaderDefines().flags().contains(EXTENDED_COLOR) &&
            pipeline.getShaders().get(ShaderType.VERTEX).equals(Identifier.withDefaultNamespace("core/terrain"));
    }

    Variant variant(RenderPipeline pipeline) {
        var stages = pipeline.getShaders();
        var defines = pipeline.getShaderDefines();
        if (extendedTerrain(pipeline)) {
            var flags = new HashSet<>(defines.flags());
            flags.remove(EXTENDED_COLOR);
            defines = new ShaderDefines(defines.values(), flags);
        }
        return catalog.variants().get(LucioraPrograms.key(stages.get(ShaderType.VERTEX).toString(), stages.get(ShaderType.FRAGMENT).toString(), defines));
    }

    Match match(RenderPipeline pipeline, ShaderSource source, String vertex, String fragment, Variant variant) {
        var stages = pipeline.getShaders();
        var vs = stages.get(ShaderType.VERTEX);
        var fs = stages.get(ShaderType.FRAGMENT);
        if (variant == null)
            return null;
        var reload = ShaderOrigins.reload(source);
        var vertexFile = vs.withPrefix("shaders/").withSuffix(ShaderType.VERTEX.getExtension());
        var fragmentFile = fs.withPrefix("shaders/").withSuffix(ShaderType.FRAGMENT.getExtension());
        boolean indigo = extendedTerrain(pipeline);
        boolean vertexMatches = indigo
            ? vertex != null && INDIGO_TERRAIN_SHA256.equals(LucioraPrograms.digest(vertex.replace("\r\n", "\n").replace('\r', '\n')))
            : matches(reload, vertexFile, () -> vertex);
        if (!vertexMatches || !matches(reload, fragmentFile, () -> fragment))
            return null;
        // Startup GUI pipelines precede ShaderManager's first reload. Their files must still match byte for byte.
        boolean vanilla = reload == null || (indigo || reload.vanillaFiles().contains(vertexFile)) && reload.vanillaFiles().contains(fragmentFile);
        for (String name : variant.includes()) {
            var id = Identifier.parse(name);
            var file = id.withPrefix("shaders/include/");
            if (!matches(reload, file, () -> LucioraPrograms.include(source, id)))
                return null;
            vanilla &= reload == null || reload.vanillaFiles().contains(file);
        }
        var origin = isOriginal(pipeline, source) ? (vanilla ? ShaderOrigins.Kind.VANILLA : ShaderOrigins.Kind.OVERRIDDEN_VANILLA) : ShaderOrigins.Kind.CUSTOM;
        return new Match(variant.program(), origin);
    }

    private boolean matches(ShaderOrigins.Reload reload, Identifier file, Supplier<String> content) {
        if (reload == null)
            return matches(file, content.get());
        return reload.matchingFiles().computeIfAbsent(file, id -> matches(id, content.get()));
    }

    private boolean matches(Identifier file, String content) {
        return content != null && LucioraPrograms.digest(content.replace("\r\n", "\n").replace('\r', '\n')).equals(catalog.files().get(file.toString()));
    }
}
