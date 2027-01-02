package dev.luciora.bootstrap;

import dev.luciora.config.LucioraConfig;
import java.util.Set;
import org.spongepowered.asm.mixin.extensibility.IMixinConfigPlugin;

public final class LucioraMixinPlugin implements IMixinConfigPlugin {
    private static final Set<String> SETTINGS_MIXINS = Set.of(
            "dev.luciora.mixin.OptionsMixin",
            "dev.luciora.mixin.VideoSettingsScreenMixin"
    );

    private boolean lucioraActive;

    @Override
    public void onLoad(String mixinPackage) {
        lucioraActive = LucioraBootstrap.config().graphics().isLucioraActive();
    }

    @Override
    public boolean shouldApplyMixin(String targetClassName, String mixinClassName) {
        return isMixinEnabled(lucioraActive, mixinClassName);
    }

    public static boolean isMixinEnabled(LucioraConfig config, String mixinClassName) {
        return isMixinEnabled(config.graphics().isLucioraActive(), mixinClassName);
    }

    static boolean isMixinEnabled(boolean lucioraActive, String mixinClassName) {
        return lucioraActive || SETTINGS_MIXINS.contains(mixinClassName);
    }
}
