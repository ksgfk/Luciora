package dev.luciora.harness;

import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;

public final class HarnessClient implements ClientModInitializer {
    @Override
    public void onInitializeClient() {
        if (Boolean.getBoolean("luciora.harness.scene")) {
            ClientTickEvents.END_CLIENT_TICK.register(new SceneProbe()::tick);
        }
    }
}
