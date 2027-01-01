package dev.luciora.client;

import dev.luciora.client.config.LucioraConfig;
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
            var loader = FabricLoader.getInstance();
            var config = LucioraConfig.load(loader.getConfigDir(), System.getProperty("luciora.backend"));
            Path nativeCacheDir = loader.getGameDir().resolve(".luciora").resolve("natives").resolve("v1");
            client = new LucioraClient(config, nativeCacheDir);
        }
        return client;
    }

    @Override
    public void onInitializeClient() {
        bootstrap();
        LOGGER.info("Luciora initialized");
    }
}
