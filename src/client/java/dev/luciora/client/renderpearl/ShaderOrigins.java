package dev.luciora.client.renderpearl;

import com.google.common.collect.MapMaker;
import com.google.gson.JsonElement;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.ShaderSource;
import java.util.IdentityHashMap;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentMap;
import net.minecraft.client.renderer.PostChainConfig;
import net.minecraft.client.renderer.ShaderManager;
import net.minecraft.resources.Identifier;

/** Resource ownership is scoped to the ShaderSource used for compilation, including lazy pipeline creation. */
public final class ShaderOrigins {
    enum Kind { VANILLA,
                OVERRIDDEN_VANILLA,
                CUSTOM }

    record Reload(Set<Identifier> vanillaFiles, ConcurrentMap<Identifier, Boolean> matchingFiles, ShaderPackReloader.Snapshot packs,
                  IdentityHashMap<RenderPipeline, LucioraPipeline> pipelines) {}
    public record PostStage(Identifier chain, PostChainConfig definition, int index) {}

    private static final ConcurrentMap<ShaderSource, Reload> RELOADS = new MapMaker().weakKeys().makeMap();
    private static final ConcurrentMap<RenderPipeline, PostStage> POST_STAGES = new MapMaker().weakKeys().makeMap();
    private static final ConcurrentMap<PostChainConfig, String> DEFINITIONS = new MapMaker().weakKeys().makeMap();
    public static final ScopedValue<PostStage> BUILDING_POST_STAGE = ScopedValue.newInstance();

    private ShaderOrigins() {}

    public static void attach(ShaderSource source, Set<Identifier> vanillaFiles) {
        attach(source, vanillaFiles, null);
    }

    static void attach(ShaderSource source, Set<Identifier> vanillaFiles, ShaderPackReloader.Snapshot packs) {
        RELOADS.put(source, new Reload(Set.copyOf(vanillaFiles), new ConcurrentHashMap<>(), packs, new IdentityHashMap<>()));
    }

    static Reload reload(ShaderSource source) {
        return RELOADS.get(source);
    }

    public static void recordPostPipeline(RenderPipeline pipeline, PostChainConfig.Pass pass) {
        if (!BUILDING_POST_STAGE.isBound())
            return;
        var stage = BUILDING_POST_STAGE.get();
        if (stage.definition().passes().get(stage.index()) == pass &&
            stage.chain().withSuffix("/" + stage.index()).equals(pipeline.getLocation()))
            POST_STAGES.put(pipeline, stage);
    }

    public static void recordDefinition(PostChainConfig definition, JsonElement json) {
        DEFINITIONS.put(definition, LucioraPrograms.digest(json.toString()));
    }

    static boolean isVanillaPostStage(RenderPipeline pipeline, ShaderSource source, Reload reload, Map<String, String> chains) {
        var stage = POST_STAGES.get(pipeline);
        if (stage == null)
            return false;
        var fingerprint = chains.get(stage.chain().toString());
        return fingerprint != null && fingerprint.equals(DEFINITIONS.get(stage.definition())) &&
            reload != null && source instanceof ShaderManager.Configs configs &&
            configs.postChains().get(stage.chain()) == stage.definition() &&
            reload.vanillaFiles().contains(stage.chain().withPrefix("post_effect/").withSuffix(".json"));
    }
}
