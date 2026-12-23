package dev.luciora.harness.mixin;

import java.util.List;
import java.util.Set;

import net.fabricmc.loader.api.FabricLoader;
import org.objectweb.asm.tree.ClassNode;
import org.spongepowered.asm.mixin.extensibility.IMixinConfigPlugin;
import org.spongepowered.asm.mixin.extensibility.IMixinInfo;

public final class TerrainPlugin implements IMixinConfigPlugin {
    private final boolean sodium = FabricLoader.getInstance().isModLoaded("sodium");

    @Override
    public boolean shouldApplyMixin(String targetClassName, String mixinClassName) {
        String name = mixinClassName.substring(mixinClassName.lastIndexOf('.') + 1);
        String conflict = System.getProperty("luciora.harness.conflict", "");
        if (name.equals("DispatcherHookMixin")) {
            return conflict.equals("hook");
        }
        if (name.equals("LevelHookMixin")) {
            return conflict.equals("level-hook");
        }
        boolean scene = Boolean.getBoolean("luciora.harness.scene");
        if ((name.equals("SodiumBenchmarkTerrainMixin") || name.equals("SodiumBenchmarkIndirectMixin"))
                && (!Boolean.getBoolean("luciora.harness.timings") || System.getProperty("luciora.rhi") == null)) {
            return false;
        }
        if ((name.equals("ModelBenchmarkMixin") || name.equals("EntityBenchmarkMixin"))
                && !Boolean.getBoolean("luciora.harness.timings")) {
            return false;
        }
        if (Boolean.getBoolean("luciora.harness.exclusive") && (name.equals("SectionAuditMixin")
                || name.equals("VanillaBenchmarkUploadMixin") || name.equals("VanillaBenchmarkResidentMixin"))) {
            return false;
        }
        if (name.contains("Benchmark")) {
            return !scene && System.getProperty("luciora.harness.benchmark") != null
                    && (!name.startsWith("Sodium") || sodium) && (!name.startsWith("Vanilla") || !sodium);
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
