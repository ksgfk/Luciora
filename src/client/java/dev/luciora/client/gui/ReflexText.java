package dev.luciora.client.gui;

import dev.luciora.client.reflex.ReflexMode;
import dev.luciora.diagnostics.LatencyBenchmark;
import java.util.Locale;
import net.minecraft.network.chat.Component;
import net.minecraft.network.chat.MutableComponent;

public final class ReflexText {
    static final String PREFIX = "options.luciora.reflex.";

    private ReflexText() {}

    static MutableComponent option(String key, Object... arguments) {
        return Component.translatable(PREFIX + key, arguments);
    }

    public static MutableComponent hud(String key, Object... arguments) {
        return Component.translatable("hud.luciora.reflex." + key, arguments);
    }

    public static Component mode(ReflexMode mode) {
        return option("mode." + mode.name().toLowerCase(Locale.ROOT));
    }

    public static Component progress(LatencyBenchmark.Progress progress) {
        return switch (progress.stage()) {
            case WARMUP -> hud("warmup", progress.seconds());
            case SETTLING -> hud("settling", progress.block());
            case SAMPLING -> hud("sampling", progress.block(), progress.seconds());
            case COLLECTING -> hud("collecting");
        };
    }
}
