package dev.luciora.gui;

import dev.luciora.config.ReflexMode;
import java.util.Locale;
import net.minecraft.network.chat.Component;
import net.minecraft.network.chat.MutableComponent;

public final class LucioraTexts {
    static final String PREFIX = "options.luciora.latency.";

    private LucioraTexts() {}

    static MutableComponent option(String key, Object... arguments) {
        return Component.translatable(PREFIX + key, arguments);
    }

    static MutableComponent graphics(String key, Object... arguments) {
        return Component.translatable("options.luciora.graphics." + key, arguments);
    }

    public static MutableComponent hud(String key, Object... arguments) {
        return Component.translatable("hud.luciora.latency." + key, arguments);
    }

    public static Component mode(ReflexMode mode) {
        return option("mode." + mode.name().toLowerCase(Locale.ROOT));
    }
}
