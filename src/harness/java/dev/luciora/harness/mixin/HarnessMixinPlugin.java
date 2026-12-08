package dev.luciora.harness.mixin;

import java.util.List;
import java.util.Set;
import net.fabricmc.loader.api.FabricLoader;
import org.objectweb.asm.tree.ClassNode;
import org.spongepowered.asm.mixin.extensibility.IMixinConfigPlugin;
import org.spongepowered.asm.mixin.extensibility.IMixinInfo;

public final class HarnessMixinPlugin implements IMixinConfigPlugin {
    @Override
    public boolean shouldApplyMixin(String target, String mixin) {
        if (mixin.startsWith("dev.luciora.harness.mixin.validation.")) {
            return System.getProperty("luciora.validation.config") != null;
        }
        if (mixin.equals("dev.luciora.harness.mixin.benchmark.BenchmarkReferenceTerrainMixin")) {
            return !FabricLoader.getInstance().isModLoaded("luciora") && Boolean.getBoolean("luciora.benchmark.vanillaTerrainTiming");
        }
        if (mixin.equals("dev.luciora.harness.mixin.benchmark.BenchmarkReferenceTimerMixin")) {
            return !FabricLoader.getInstance().isModLoaded("luciora") && System.getProperty("luciora.benchmark.config") != null;
        }
        if (mixin.startsWith("dev.luciora.harness.mixin.benchmark.")) {
            return System.getProperty("luciora.benchmark.config") != null;
        }
        return false;
    }

    @Override
    public void onLoad(String packageName) {
    }

    @Override
    public String getRefMapperConfig() {
        return null;
    }

    @Override
    public void acceptTargets(Set<String> own, Set<String> others) {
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
