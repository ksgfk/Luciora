package dev.luciora.client;

import dev.luciora.client.config.ReflexConfig;
import java.nio.file.Path;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.loader.api.FabricLoader;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class LucioraClientMod implements ClientModInitializer {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");
    private static LucioraClient client;

    public static LucioraClient client() {
        return bootstrap();
    }

    private static LucioraClient bootstrap() {
        if (client == null) {
            Path configFile = FabricLoader.getInstance().getConfigDir().resolve("luciora-reflex.json");
            Path nativeCacheDir = FabricLoader.getInstance().getGameDir().resolve(".luciora").resolve("natives").resolve("v1");
            client = new LucioraClient(ReflexConfig.load(configFile), nativeCacheDir);
        }
        return client;
    }

    @Override
    public void onInitializeClient() {
        bootstrap();
        LOGGER.info("Luciora initialized");
    }
}
