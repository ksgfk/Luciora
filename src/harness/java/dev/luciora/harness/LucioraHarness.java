package dev.luciora.harness;

import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.LucioraClientMod;
import dev.luciora.client.reflex.ReflexController;
import dev.luciora.harness.reflex.ReflexBenchmarkRunner;
import dev.luciora.harness.reflex.ReflexSmokeTest;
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

    public interface Task {
        void beforePoll(Minecraft mc);
        default void afterBegin(Minecraft mc) {}
        default void afterPoll(Minecraft mc) {}
        void onStopping(Minecraft mc);
    }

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
        String mode = requested.trim();
        ReflexController reflex = LucioraClientMod.client().reflex();
        Session session = new Session(mode, reflex);
        reflex.setPollHook(session);
        ClientLifecycleEvents.CLIENT_STOPPING.register(session::onStopping);
        LOGGER.info("Luciora Harness active in {} mode", mode);
    }

    private static final class Session implements ReflexController.PollHook {
        private final String mode;
        private final ReflexController reflex;
        private final Task task;
        private boolean finished;
        private boolean checkedBackend;

        Session(String mode, ReflexController reflex) {
            this.mode = mode;
            this.reflex = reflex;
            ResultSink sink = new ResultSink() {
                @Override
                public void pass(Minecraft mc, String detail) {
                    complete(mc, true, detail);
                }

                @Override
                public void fail(Minecraft mc, String reason) {
                    complete(mc, false, reason);
                }
            };
            this.task = switch (mode) {
                case "smoke" -> new ReflexSmokeTest(reflex, sink);
                case "benchmark" -> new ReflexBenchmarkRunner(reflex, sink);
                default -> throw new IllegalStateException("Unknown luciora.harness mode: " + mode);
            };
        }

        @Override
        public void beforePoll(Minecraft mc) {
            if (finished) return;
            try {
                if (!checkedBackend) {
                    var backend = LucioraClientMod.client().config().graphics().active();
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
        public void afterBegin(Minecraft mc) {
            if (finished) return;
            try {
                task.afterBegin(mc);
            } catch (RuntimeException failure) {
                abort(mc, failure);
            }
        }

        @Override
        public void afterPoll(Minecraft mc) {
            if (finished) return;
            try {
                task.afterPoll(mc);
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
            LOGGER.error("Luciora {} harness threw an exception", mode, failure);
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
            reflex.setPollHook(ReflexController.PollHook.NOOP);
            String line = passed ? "PASS " + mode : "FAIL " + mode + ": " + sanitize(message);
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
