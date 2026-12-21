package dev.luciora.client;

import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientLifecycleEvents;

public final class LucioraClientMod implements ClientModInitializer {
    @Override
    public void onInitializeClient() {
        SceneResources.start();
        ClientLifecycleEvents.CLIENT_STOPPING.register(client -> SceneResources.stop());
    }
}
