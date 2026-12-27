package dev.luciora.harness.mixin;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonObject;
import com.google.gson.JsonParseException;
import com.google.gson.Strictness;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Set;

import net.fabricmc.loader.api.FabricLoader;
import org.objectweb.asm.tree.ClassNode;
import org.spongepowered.asm.mixin.extensibility.IMixinConfigPlugin;
import org.spongepowered.asm.mixin.extensibility.IMixinInfo;

public final class TerrainPlugin implements IMixinConfigPlugin {
    private static final Gson JSON = new GsonBuilder().setStrictness(Strictness.STRICT).create();
    private final boolean sodium = FabricLoader.getInstance().isModLoaded("sodium");
    private final boolean nativeRhiBackend = isNativeRhiBackend();

    private static boolean isNativeRhiBackend() {
        String backend = System.getProperty("luciora.rhi");
        if (backend == null) {
            Path config = FabricLoader.getInstance().getConfigDir().resolve("luciora.json");
            if (Files.isRegularFile(config)) {
                try (var reader = Files.newBufferedReader(config)) {
                    JsonObject root = JSON.fromJson(reader, JsonObject.class);
                    if (root != null && root.has("backend") && root.get("backend").isJsonPrimitive() && root.getAsJsonPrimitive("backend").isString()) {
                        backend = root.get("backend").getAsString();
                    }
                } catch (IOException | JsonParseException ignored) {
                    return false;
                }
            }
        }
        return "d3d12".equals(backend) || "vulkan".equals(backend);
    }

    @Override
    public boolean shouldApplyMixin(String targetClassName, String mixinClassName) {
        String name = mixinClassName.substring(mixinClassName.lastIndexOf('.') + 1);
        String conflict = System.getProperty("luciora.harness.conflict", "");
        if (name.equals("DispatcherHookMixin")) {
            return conflict.equals("hook");
        }
        if (name.equals("DrawIndirectHookMixin")) {
            return conflict.equals("draw-indirect-hook");
        }
        if (name.equals("DrawSeparateHookMixin")) {
            return conflict.equals("draw-separate-hook");
        }
        if (name.equals("LevelHookMixin")) {
            return conflict.equals("level-hook");
        }
        if (name.equals("MidWorldSubmitMixin")) {
            return conflict.equals("mid-world-submit");
        }
        if (name.equals("CompileRaceBarrierMixin")) {
            return Boolean.getBoolean("luciora.harness.terrainRegression");
        }
        boolean scene = Boolean.getBoolean("luciora.harness.scene") || Boolean.getBoolean("luciora.harness.terrainRegression");
        if ((name.equals("SodiumBenchmarkTerrainMixin") || name.equals("SodiumBenchmarkIndirectMixin")) && (!Boolean.getBoolean("luciora.harness.timings") || !nativeRhiBackend)) {
            return false;
        }
        if ((name.equals("ModelBenchmarkMixin") || name.equals("EntityBenchmarkMixin")) && !Boolean.getBoolean("luciora.harness.timings")) {
            return false;
        }
        if (Boolean.getBoolean("luciora.harness.exclusive") && (name.equals("SectionAuditMixin") || name.equals("VanillaBenchmarkUploadMixin") || name.equals("VanillaBenchmarkResidentMixin"))) {
            return false;
        }
        if (name.contains("Benchmark")) {
            return !scene && System.getProperty("luciora.harness.benchmark") != null && (!name.startsWith("Sodium") || sodium) && (!name.startsWith("Vanilla") || !sodium);
        }
        if (!scene) {
            return false;
        }
        if (name.startsWith("Sodium")) {
            return sodium;
        }
        return !sodium || !(name.equals("TerrainAuditMixin") || name.equals("SectionAuditMixin"));
    }

    @Override
    public void onLoad(String mixinPackage) {
    }

    @Override
    public String getRefMapperConfig() {
        return null;
    }

    @Override
    public void acceptTargets(Set<String> myTargets, Set<String> otherTargets) {
    }

    @Override
    public List<String> getMixins() {
        return null;
    }

    @Override
    public void preApply(String target, ClassNode node, String mixin, IMixinInfo info) {
    }

    @Override
    public void postApply(String target, ClassNode node, String mixin, IMixinInfo info) {
    }
}
