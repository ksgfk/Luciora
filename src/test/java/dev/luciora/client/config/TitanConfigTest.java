package dev.luciora.client.config;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import com.google.gson.JsonObject;
import com.google.gson.JsonParser;

import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.List;

import org.junit.jupiter.api.Test;

final class TitanConfigTest {
    @Test
    void defaultsSerializeToEmptyObjectAndRoundTripAllSixteenFields() {
        assertEquals("{}", TitanConfig.DEFAULT.toJson());
        assertEquals(TitanConfig.DEFAULT, TitanConfig.fromJson("{}"));
        assertEquals(TitanConfig.DEFAULT, TitanConfig.fromJson(""));
        assertEquals(TitanConfig.DEFAULT, TitanConfig.fromJson("not-json"));

        TitanConfig customized = new TitanConfig(
            "tony_mc_mapface",
            "cortao",
            false,
            1.25,
            -6.5,
            10.5,
            0.35,
            3.4,
            "off",
            "high",
            5.2,
            false,
            2,
            false,
            false,
            false);

        String json = customized.toJson();
        JsonObject parsed = JsonParser.parseString(json).getAsJsonObject();
        assertEquals(16, parsed.size());
        assertEquals(customized, TitanConfig.fromJson(json));
    }

    @Test
    void enforcesEvBoundsAndRejectsInvalidValues() {
        TitanConfig lifted = TitanConfig.DEFAULT.withMinEv(10.0);
        assertEquals(10.0, lifted.minEv());
        assertEquals(10.0, lifted.maxEv());

        TitanConfig lowered = TitanConfig.DEFAULT.withMaxEv(-8.0);
        assertEquals(-8.0, lowered.minEv());
        assertEquals(-8.0, lowered.maxEv());

        assertThrows(IllegalArgumentException.class, () -> new TitanConfig(
            "agx", "none", true, 0.0, 5.0, 2.0, 0.04, 1.0,
            "cortao", "medium", 2.5, true, 4, true, true, true));
        assertThrows(IllegalArgumentException.class, () -> TitanConfig.DEFAULT.withViewTransform("invalid"));
        assertThrows(IllegalArgumentException.class, () -> TitanConfig.DEFAULT.withDebugView("invalid"));
        assertThrows(IllegalArgumentException.class, () -> TitanConfig.DEFAULT.withAo("invalid"));
        assertThrows(IllegalArgumentException.class, () -> TitanConfig.DEFAULT.withAoQuality("invalid"));

        // Invalid fields in incoming JSON fall back cleanly to defaults.
        TitanConfig fallback = TitanConfig.fromJson("""
            {"viewTransform":"unknown","minEv":10.0,"maxEv":-2.0,"vsmCascades":9,"aoRadius":-1.0,"shadows":"yes"}
            """);
        assertEquals(TitanConfig.DEFAULT, fallback);
    }

    @Test
    void allLocalizationKeysExistInEnglishAndChinese() throws IOException {
        JsonObject en = loadLang("assets/luciora/lang/en_us.json");
        JsonObject zh = loadLang("assets/luciora/lang/zh_cn.json");

        assertEquals(en.keySet(), zh.keySet(), "en_us.json and zh_cn.json must contain identical keys");

        for (String transform : TitanConfig.VIEW_TRANSFORMS) {
            assertTrue(en.has("luciora.titan.viewTransform." + transform), "Missing viewTransform key: " + transform);
        }
        for (String quality : TitanConfig.AO_QUALITIES) {
            assertTrue(en.has("luciora.titan.aoQuality." + quality), "Missing aoQuality key: " + quality);
        }
        assertEquals(18, TitanConfig.DEBUG_VIEWS.size());
        for (String view : TitanConfig.DEBUG_VIEWS) {
            assertTrue(en.has("luciora.titan.debug." + view), "Missing debug key: " + view);
            assertTrue(en.has("luciora.titan.debug." + view + ".tooltip"), "Missing debug tooltip: " + view);
        }
        for (String required : List.of(
            "luciora.graphicsApi.d3d12",
            "luciora.graphicsApi.vulkan",
            "luciora.options.header",
            "luciora.presentation.latency",
            "luciora.presentation.reflexTitle",
            "luciora.presentation.backBufferCount",
            "luciora.pipeline.title",
            "luciora.pbrFormat.title",
            "luciora.titan.settings")) {
            assertTrue(en.has(required), "Missing required key: " + required);
        }
        for (String key : en.keySet()) {
            assertFalse(key.startsWith("luciora.materialLut."), "Unexpected legacy materialLut key: " + key);
        }
    }

    private static JsonObject loadLang(String resource) throws IOException {
        try (var stream = TitanConfigTest.class.getClassLoader().getResourceAsStream(resource)) {
            assertTrue(stream != null, "Missing resource: " + resource);
            try (var reader = new InputStreamReader(stream, StandardCharsets.UTF_8)) {
                return JsonParser.parseReader(reader).getAsJsonObject();
            }
        }
    }
}
