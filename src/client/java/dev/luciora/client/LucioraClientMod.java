package dev.luciora.client;

import net.fabricmc.api.ClientModInitializer;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class LucioraClientMod implements ClientModInitializer {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");

    @Override
    public void onInitializeClient() {
        LOGGER.info("Luciora initialized");
    }
}
