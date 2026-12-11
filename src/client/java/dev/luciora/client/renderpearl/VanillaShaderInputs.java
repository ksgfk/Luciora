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
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.Set;
import java.util.function.Supplier;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.resources.Identifier;

/** The offline catalog names vanilla static fields and the files read by each preprocessed variant. */
final class VanillaShaderInputs {
    record Variant(String program, List<String> includes, Map<String, Integer> inputAttachments) {}
    private record Catalog(List<String> fields, Map<String, String> files, Map<String, Variant> variants, Map<String, String> chains, Set<String> translatedPrograms) {}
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

    boolean translated(Variant variant) {
        return variant != null && catalog.translatedPrograms().contains(variant.program());
    }

    Variant variant(RenderPipeline pipeline) {
        var stages = pipeline.getShaders();
        return catalog.variants().get(LucioraPrograms.key(stages.get(ShaderType.VERTEX).toString(), stages.get(ShaderType.FRAGMENT).toString(), pipeline.getShaderDefines()));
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
        if (!matches(reload, vertexFile, () -> vertex) || !matches(reload, fragmentFile, () -> fragment))
            return null;
        boolean vanilla = reload != null && reload.vanillaFiles().contains(vertexFile) && reload.vanillaFiles().contains(fragmentFile);
        for (String name : variant.includes()) {
            var id = Identifier.parse(name);
            var file = id.withPrefix("shaders/include/");
            if (!matches(reload, file, () -> LucioraPrograms.include(source, id)))
                return null;
            vanilla &= reload != null && reload.vanillaFiles().contains(file);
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
