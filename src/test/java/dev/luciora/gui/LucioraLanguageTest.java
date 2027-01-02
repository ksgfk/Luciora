package dev.luciora.gui;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import dev.luciora.config.LatencyOverlayMode;
import dev.luciora.config.ReflexMode;
import dev.luciora.latency.LatencyController;
import dev.luciora.latency.LatencySample.Metric;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

class LucioraLanguageTest {
    @Test
    void translationsAgreeOnKeysAndFormatArguments() throws IOException {
        JsonObject english = load("en_us");
        JsonObject chinese = load("zh_cn");
        assertEquals(english.keySet(), chinese.keySet());
        for (String key : english.keySet()) {
            assertTrue(key.startsWith("options.luciora.graphics.") || key.startsWith("options.luciora.latency.")
                    || key.startsWith("hud.luciora.latency."), key);
            String en = english.get(key).getAsString();
            String zh = chinese.get(key).getAsString();
            assertFalse(en.isBlank() || zh.isBlank(), key);
            assertEquals(en.split("%s", -1).length, zh.split("%s", -1).length, key);
        }
        for (ReflexMode mode : ReflexMode.values()) checkChoice(english, "mode", mode);
        check(english, "options.luciora.graphics.backend.tooltip");
        check(english, "options.luciora.graphics.backend.override");
        for (LatencyOverlayMode overlay : LatencyOverlayMode.values()) checkChoice(english, "overlay", overlay);
        for (var status : LatencyController.Status.values()) {
            if (status != LatencyController.Status.READY) check(english, "options.luciora.latency.status." + key(status));
        }
        for (Metric metric : Metric.values()) {
            if (metric != Metric.FRAME_INTERVAL) check(english, "hud.luciora.latency.metric." + key(metric));
        }
    }

    private static void checkChoice(JsonObject lang, String name, Enum<?> choice) {
        String prefix = "options.luciora.latency." + name + "." + key(choice);
        check(lang, prefix);
        check(lang, prefix + ".tooltip");
    }

    private static String key(Enum<?> value) {
        return value.name().toLowerCase(Locale.ROOT);
    }

    private static void check(JsonObject lang, String key) {
        assertTrue(lang.has(key), key);
    }

    private static JsonObject load(String locale) throws IOException {
        try (var stream = LucioraLanguageTest.class.getResourceAsStream("/assets/luciora/lang/" + locale + ".json")) {
            assertNotNull(stream, locale);
            return JsonParser.parseReader(new InputStreamReader(stream, StandardCharsets.UTF_8)).getAsJsonObject();
        }
    }
}
