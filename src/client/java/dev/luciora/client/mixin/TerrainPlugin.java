package dev.luciora.client.mixin;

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
        if (name.equals("ManagedLayersMixin")) {
            return !sodium && Boolean.getBoolean("luciora.world.managed");
        }
        if (name.startsWith("Sodium") || targetClassName.startsWith("net.caffeinemc.")) {
            return sodium;
        }
        return !sodium || !mixinClassName.contains(".mixin.terrain.")
                || name.equals("TextureAtlasMixin") || name.equals("SpriteLoaderMixin");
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
