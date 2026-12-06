package dev.luciora.client.mixin;

import dev.luciora.bridge.NativeLibraryLocator;
import dev.luciora.client.config.GraphicsApiSelection;
import java.io.IOException;
import java.util.List;
import java.util.Set;
import net.fabricmc.loader.api.FabricLoader;
import org.objectweb.asm.tree.ClassNode;
import org.slf4j.LoggerFactory;
import org.spongepowered.asm.mixin.extensibility.IMixinConfigPlugin;
import org.spongepowered.asm.mixin.extensibility.IMixinInfo;

public final class LucioraMixinPlugin implements IMixinConfigPlugin {
    private boolean choicesAvailable;
    private boolean renderingEnabled;

    @Override
    public void onLoad(String packageName) {
        var loader = FabricLoader.getInstance();
        var availability = new NativeLibraryLocator(loader.getGameDir(), loader.getModContainer("luciora").orElseThrow()).availability();
        choicesAvailable = availability.available();
        try {
            renderingEnabled = GraphicsApiSelection.read(loader.getGameDir(), loader.getLaunchArguments(true), availability) != null;
        } catch (IOException failure) {
            LoggerFactory.getLogger("luciora").warn("Cannot read Minecraft graphics preference, using vanilla backends", failure);
        }
    }

    @Override
    public boolean shouldApplyMixin(String target, String mixin) {
        return switch (mixin) {
            case "dev.luciora.client.mixin.option.UnavailableGraphicsApiMixin" -> true;
            case "dev.luciora.client.mixin.option.PreferredGraphicsApiMixin" -> choicesAvailable;
            default -> renderingEnabled;
        };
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
