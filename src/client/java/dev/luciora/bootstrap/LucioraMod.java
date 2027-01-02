package dev.luciora.bootstrap;

import dev.luciora.config.LucioraConfig;
import dev.luciora.latency.LatencyController;
import dev.luciora.render.LucioraRenderSession;
import java.nio.file.Path;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.loader.api.FabricLoader;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class LucioraMod implements ClientModInitializer {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");
    private static LucioraRenderSession client;

    public static LucioraConfig config() {
        return LucioraBootstrap.config();
    }

    public static boolean isActive() {
        return config().graphics().isLucioraActive();
    }

    public static LucioraRenderSession session() {
        if (!isActive()) throw new IllegalStateException("Luciora runtime is disabled for vanilla graphics backend");
        return bootstrap();
    }

    public static LatencyController latencyOrNull() {
        return isActive() ? bootstrap().latency() : null;
    }

    private static LucioraRenderSession bootstrap() {
        if (client == null) {
            Path nativeCacheDir = FabricLoader.getInstance().getGameDir().resolve(".luciora").resolve("natives").resolve("v1");
            client = new LucioraRenderSession(config(), nativeCacheDir);
        }
        return client;
    }

    @Override
    public void onInitializeClient() {
        if (!isActive()) {
            LOGGER.info("Luciora disabled (vanilla graphics backend selected)");
            return;
        }
        bootstrap();
        LOGGER.info("Luciora initialized ({})", config().graphics().active().displayName());
    }
}
