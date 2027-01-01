package dev.luciora.client.gui;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import dev.luciora.client.config.LucioraConfig.ReflexOverlayMode;
import dev.luciora.client.reflex.ReflexController;
import dev.luciora.client.reflex.ReflexMode;
import dev.luciora.diagnostics.LatencySample.Metric;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

class ReflexLanguageTest {
    @Test
    void translationsAgreeOnKeysAndFormatArguments() throws IOException {
        JsonObject english = load("en_us");
        JsonObject chinese = load("zh_cn");
        assertEquals(english.keySet(), chinese.keySet());
        for (String key : english.keySet()) {
            String en = english.get(key).getAsString();
            String zh = chinese.get(key).getAsString();
            assertFalse(en.isBlank() || zh.isBlank(), key);
            assertEquals(en.split("%s", -1).length, zh.split("%s", -1).length, key);
        }
        for (ReflexMode mode : ReflexMode.values()) checkChoice(english, "mode", mode);
        check(english, "options.luciora.reflex.backend");
        check(english, "options.luciora.reflex.backend.tooltip");
        check(english, "options.luciora.reflex.backend.override");
        for (ReflexOverlayMode overlay : ReflexOverlayMode.values()) checkChoice(english, "overlay", overlay);
        for (var status : ReflexController.Status.values()) {
            if (status != ReflexController.Status.READY) check(english, "options.luciora.reflex.status." + key(status));
        }
        for (Metric metric : Metric.values()) {
            if (metric != Metric.FRAME_INTERVAL) check(english, "hud.luciora.reflex.metric." + key(metric));
        }
    }

    private static void checkChoice(JsonObject lang, String name, Enum<?> choice) {
        String prefix = "options.luciora.reflex." + name + "." + key(choice);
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
        try (var stream = ReflexLanguageTest.class.getResourceAsStream("/assets/luciora/lang/" + locale + ".json")) {
            assertNotNull(stream, locale);
            return JsonParser.parseReader(new InputStreamReader(stream, StandardCharsets.UTF_8)).getAsJsonObject();
        }
    }
}
