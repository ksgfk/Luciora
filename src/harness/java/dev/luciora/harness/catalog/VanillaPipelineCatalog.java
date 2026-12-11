package dev.luciora.harness.catalog;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import java.lang.reflect.Field;
import java.lang.reflect.Modifier;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.IdentityHashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import net.minecraft.client.CloudStatus;
import net.minecraft.client.renderer.ShaderManager;
import net.minecraft.client.renderer.pipeline.RenderPipelines;
import net.minecraft.client.renderer.pipeline.variant.DebugPrimitiveRenderPipelineVariant;
import net.minecraft.client.renderer.oit.OitStage;
import net.minecraft.client.renderer.state.OptionsRenderState;
/** Enumerates fields as well as registries: the vanilla registry can overwrite same-location variants. */
public final class VanillaPipelineCatalog {
    public record Entry(int id, List<String> names, RenderPipeline pipeline, PipelineIdentity identity, boolean optional) {
        public Entry {
            names = List.copyOf(names);
        }
    }
    private final IdentityHashMap<RenderPipeline, Entry> byPipeline;
    private final List<Entry> entries;
    private VanillaPipelineCatalog(IdentityHashMap<RenderPipeline, Entry> byPipeline, List<Entry> entries) {
        this.byPipeline = byPipeline;
        this.entries = List.copyOf(entries);
    }
    public static VanillaPipelineCatalog create() {
        var fields = RenderPipelines.class.getFields();
        var names = new LinkedHashMap<RenderPipeline, List<String>>();
        Arrays.sort(fields, Comparator.comparing(Field::getName));
        try {
            for (var field : fields) {
                if (!Modifier.isStatic(field.getModifiers()))
                    continue;
                if (field.getType() == RenderPipeline.class)
                    add(names, (RenderPipeline)field.get(null), field.getName());
            }
        } catch (ReflectiveOperationException failure) {
            throw new IllegalStateException("Cannot enumerate vanilla pipelines", failure);
        }
        RenderPipelines.staticPipelinesToPrecompile().forEach(key -> add(names, key.pipeline(), "required:" + key.pipeline().getLocation()));
        var options = new OptionsRenderState();
        for (boolean oit : List.of(false, true)) {
            options.improvedTransparency = oit;
            for (boolean fog : List.of(false, true)) {
                options.improvedFog = fog;
                for (var clouds : CloudStatus.values()) {
                    options.cloudStatus = clouds;
                    for (boolean multidraw : List.of(false, true)) {
                        var context = new ShaderManager.PipelineCompilationContext(options, multidraw);
                        RenderPipelines.dynamicPipelinesToPrecompile(context).forEach(key ->
                            add(names, key.pipeline(), "required:" + key.pipeline().getLocation()));
                    }
                }
            }
        }
        for (var primitive : List.of(DebugPrimitiveRenderPipelineVariant.POINTS, DebugPrimitiveRenderPipelineVariant.QUADS,
                                     DebugPrimitiveRenderPipelineVariant.TRIANGLE_FAN)) {
            var ordinary = RenderPipelines.debugPrimitive(new RenderPipelines.DebugPrimitiveParameters(primitive, null));
            add(names, ordinary, "optional:" + ordinary.getLocation());
            for (var stage : OitStage.values()) {
                var pipeline = RenderPipelines.debugPrimitive(new RenderPipelines.DebugPrimitiveParameters(primitive, stage));
                add(names, pipeline, "optional:" + pipeline.getLocation());
            }
        }
        var ordered = new ArrayList<>(names.entrySet());
        ordered.sort(Comparator.comparing(entry -> entry.getValue().getFirst()));
        var entries = new ArrayList<Entry>(ordered.size());
        var byPipeline = new IdentityHashMap<RenderPipeline, Entry>(ordered.size());
        for (var item : ordered) {
            var pipeline = item.getKey();
            var entry = new Entry(entries.size() + 1, item.getValue(), pipeline, PipelineIdentity.of(pipeline), item.getValue().stream().allMatch(name -> name.startsWith("optional:")));
            entries.add(entry);
            byPipeline.put(pipeline, entry);
        }
        return new VanillaPipelineCatalog(byPipeline, entries);
    }
    private static void add(Map<RenderPipeline, List<String>> names, RenderPipeline pipeline, String name) {
        var aliases = names.computeIfAbsent(Objects.requireNonNull(pipeline), ignored -> new ArrayList<>(2));
        if (!aliases.contains(name))
            aliases.add(name);
    }
    public List<Entry> entries() {
        return entries;
    }
    public Entry require(RenderPipeline pipeline) {
        var entry = byPipeline.get(pipeline);
        if (entry == null)
            throw new IllegalArgumentException("Unregistered rendering pipeline: " + pipeline.getLocation());
        return entry;
    }
}
