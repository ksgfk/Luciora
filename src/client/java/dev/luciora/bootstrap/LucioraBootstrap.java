package dev.luciora.bootstrap;

import dev.luciora.config.LucioraConfig;
import net.fabricmc.loader.api.FabricLoader;

/**
 * Early configuration bootstrap safe to invoke during Mixin initialization before Minecraft classes unlock.
 */
public final class LucioraBootstrap {
    private static LucioraConfig config;

    private LucioraBootstrap() {}

    public static synchronized LucioraConfig config() {
        if (config == null) {
            var loader = FabricLoader.getInstance();
            String override = LucioraConfig.resolveOverride(
                    System.getProperty("luciora.backend"),
                    loader.getLaunchArguments(true));
            config = LucioraConfig.load(loader.getConfigDir(), override);
        }
        return config;
    }
}
