package dev.luciora.harness;

import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.bootstrap.LucioraMod;
import dev.luciora.harness.reflex.ReflexSmokeTest;
import dev.luciora.latency.LatencyController;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientLifecycleEvents;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.screens.AccessibilityOnboardingScreen;
import org.lwjgl.sdl.SDLVideo;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class LucioraHarness implements ClientModInitializer {
    private static final Logger LOGGER = LoggerFactory.getLogger("LucioraHarness");

    public interface ResultSink {
        void pass(Minecraft mc, String detail);
        void fail(Minecraft mc, String reason);
    }

    @Override
    public void onInitializeClient() {
        String requested = System.getProperty("luciora.harness");
        if (requested == null || requested.isBlank()) {
            LOGGER.warn("Luciora Harness loaded without -Dluciora.harness; staying idle");
            return;
        }
        if (!requested.trim().equals("smoke")) throw new IllegalStateException("Unknown luciora.harness mode: " + requested);
        LatencyController reflex = LucioraMod.latencyOrNull();
        if (reflex == null) throw new IllegalStateException("Luciora smoke mode requires VULKAN or D3D12 backend");
        Session session = new Session(reflex);
        reflex.setPollHook(session);
        ClientLifecycleEvents.CLIENT_STOPPING.register(session::onStopping);
        LOGGER.info("Luciora Harness active in smoke mode");
    }

    private static final class Session implements LatencyController.PollHook, ResultSink {
        private final LatencyController reflex;
        private final ReflexSmokeTest task;
        private boolean finished;
        private boolean checkedBackend;

        Session(LatencyController reflex) {
            this.reflex = reflex;
            this.task = new ReflexSmokeTest(reflex, this);
        }

        @Override public void pass(Minecraft mc, String detail) { complete(mc, true, detail); }
        @Override public void fail(Minecraft mc, String reason) { complete(mc, false, reason); }

        @Override
        public void beforePoll() {
            var mc = Minecraft.getInstance();
            if (finished) return;
            try {
                if (!checkedBackend) {
                    var backend = LucioraMod.config().graphics().active();
                    var info = RenderSystem.getDevice().getDeviceInfo();
                    boolean vulkanWindow = (SDLVideo.SDL_GetWindowFlags(mc.getWindow().handle()) & SDLVideo.SDL_WINDOW_VULKAN) != 0;
                    if (vulkanWindow == backend.usesDxgi() || mc.windowSurface().isDXGI() != backend.usesDxgi()
                            || info.features().dxgiSurface() != backend.usesDxgi() || !info.backendName().contains(backend.displayName())) {
                        throw new IllegalStateException("Inconsistent presentation for " + backend);
                    }
                    LOGGER.info("Verified {} window and surface (DXGI: {})", backend.displayName(), backend.usesDxgi());
                    checkedBackend = true;
                }
                // A fresh harness directory shows onboarding before Quick Play can open the test save.
                if (mc.gui.overlay() == null && mc.gui.screen() instanceof AccessibilityOnboardingScreen onboarding) onboarding.onClose();
                task.beforePoll(mc);
            } catch (RuntimeException failure) {
                abort(mc, failure);
            }
        }

        @Override
        public void afterBegin() {
            var mc = Minecraft.getInstance();
            if (finished) return;
            try {
                task.afterBegin(mc);
            } catch (RuntimeException failure) {
                abort(mc, failure);
            }
        }

        void onStopping(Minecraft mc) {
            if (finished) return;
            try {
                task.onStopping(mc);
            } finally {
                if (!finished) complete(mc, false, "stopped before completion");
            }
        }

        private void abort(Minecraft mc, RuntimeException failure) {
            LOGGER.error("Luciora smoke harness threw an exception", failure);
            try {
                task.onStopping(mc);
            } finally {
                complete(mc, false, failure.toString());
                mc.stop();
            }
        }

        private void complete(Minecraft mc, boolean passed, String message) {
            if (finished) return;
            finished = true;
            reflex.setPollHook(LatencyController.PollHook.NOOP);
            String line = passed ? "PASS smoke" : "FAIL smoke: " + sanitize(message);
            if (passed) LOGGER.info("{} ({})", line, message);
            else LOGGER.error("{}", line);
            if (mc == null || mc.gameDirectory == null) return;
            Path output = mc.gameDirectory.toPath().resolve("luciora-harness.txt");
            try {
                Files.createDirectories(output.getParent());
                Files.writeString(output, line + System.lineSeparator());
            } catch (IOException failure) {
                LOGGER.error("Failed to write harness result to {}", output, failure);
            }
        }
    }

    private static String sanitize(String message) {
        return message == null || message.isBlank() ? "unknown error" : message.replace('\r', ' ').replace('\n', ' ').trim();
    }
}
