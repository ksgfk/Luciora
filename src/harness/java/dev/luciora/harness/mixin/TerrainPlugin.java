package dev.luciora.harness.mixin;

import java.util.List;
import java.util.Set;

import org.objectweb.asm.tree.ClassNode;
import org.spongepowered.asm.mixin.extensibility.IMixinConfigPlugin;
import org.spongepowered.asm.mixin.extensibility.IMixinInfo;

public final class TerrainPlugin implements IMixinConfigPlugin {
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
        if ((name.equals("ModelBenchmarkMixin") || name.equals("EntityBenchmarkMixin")) && !Boolean.getBoolean("luciora.harness.timings")) {
            return false;
        }
        if (Boolean.getBoolean("luciora.harness.exclusive") && (name.equals("SectionAuditMixin") || name.equals("VanillaBenchmarkUploadMixin") || name.equals("VanillaBenchmarkResidentMixin"))) {
            return false;
        }
        if (name.contains("Benchmark")) {
            return !scene && System.getProperty("luciora.harness.benchmark") != null;
        }
        return scene;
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
