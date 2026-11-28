package dev.raynium.client.pipeline;

import com.mojang.blaze3d.framegraph.FrameGraphBuilder;
import com.mojang.blaze3d.framegraph.FramePass;
import dev.raynium.bridge.NativeRenderer;
import dev.raynium.bridge.WorldDrawPass;
import dev.raynium.bridge.WorldPass;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.function.Function;

/** Add-on world renderer registrations, installed on the device owner thread when a renderer is created. */
public final class WorldPipelines {
    public static final String VANILLA = "raynium:vanilla";
    private static final Map<String, Function<NativeRenderer, ? extends List<? extends WorldPass>>> REGISTERED = new LinkedHashMap<>();
    private record Feature(String renderer, String id) {}
    private static final Map<Feature, Function<NativeRenderer, ? extends List<? extends WorldPass>>> FEATURES = new LinkedHashMap<>();

    private WorldPipelines() {}

    /** Adds a Minecraft world pass and opts it into the named renderer's isolated graph. */
    public static FramePass addFramePass(FrameGraphBuilder graph, String rendererId, String name) {
        WorldDrawPass.requireId(rendererId);
        return graph instanceof IsolatedWorldGraph isolated ? isolated.addForRenderer(rendererId, name) : graph.addPass(name);
    }

    public static synchronized void register(String id, Function<NativeRenderer, ? extends List<? extends WorldPass>> factory) {
        WorldDrawPass.requireId(id);
        Objects.requireNonNull(factory);
        if (VANILLA.equals(id) || REGISTERED.putIfAbsent(id, factory) != null)
            throw new IllegalArgumentException("Duplicate world renderer " + id);
    }

    /** Appends passes to a renderer at device creation. Equal event values keep feature registration order. */
    public static synchronized void registerFeature(String rendererId, String featureId, Function<NativeRenderer, ? extends List<? extends WorldPass>> factory) {
        var feature = new Feature(WorldDrawPass.requireId(rendererId), WorldDrawPass.requireId(featureId));
        if (FEATURES.putIfAbsent(feature, Objects.requireNonNull(factory)) != null)
            throw new IllegalArgumentException("Duplicate world feature " + featureId + " for " + rendererId);
    }

    public static void install(NativeRenderer renderer, String activeId) {
        Map<String, Function<NativeRenderer, ? extends List<? extends WorldPass>>> snapshot;
        Map<Feature, Function<NativeRenderer, ? extends List<? extends WorldPass>>> features;
        synchronized (WorldPipelines.class) {
            snapshot = new LinkedHashMap<>(REGISTERED);
            features = new LinkedHashMap<>(FEATURES);
        }
        var passes = new LinkedHashMap<String, List<WorldPass>>();
        passes.put(VANILLA, new ArrayList<>());
        snapshot.forEach((id, factory) -> passes.put(id, new ArrayList<>(factory.apply(renderer))));
        features.forEach((feature, factory) -> {
            var target = passes.get(feature.renderer);
            if (target == null) throw new IllegalArgumentException("Unknown renderer " + feature.renderer + " for feature " + feature.id);
            target.addAll(factory.apply(renderer));
        });
        passes.forEach((id, stages) -> {
            if (!VANILLA.equals(id) || !stages.isEmpty()) renderer.registerWorldRenderer(id, stages);
        });
        renderer.setActiveWorldRenderer(activeId);
    }
}
