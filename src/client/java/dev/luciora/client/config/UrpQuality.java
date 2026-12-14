package dev.luciora.client.config;

import com.google.gson.JsonObject;
import java.util.Locale;

/** Presets describe rendering cost. Exposure, tone mapping and artistic controls survive a quality change. */
public enum UrpQuality {
    HIGH(.75, 1024, 1, false),
    ULTRA(1, 1536, 2, true),
    CINEMATIC(1, 2048, 4, true);

    private final JsonObject values = new JsonObject();

    UrpQuality(double renderScale, int resolution, int local, boolean translucent) {
        values.addProperty("renderScale", renderScale);
        values.addProperty("shadowResolution", resolution);
        values.addProperty("localShadows", local);
        values.addProperty("coloredShadows", translucent);
        values.addProperty("antiAliasing", true);
        values.addProperty("temporalAntiAliasing", true);
        values.addProperty("waterReflections", true);
        values.addProperty("waterRefraction", true);
        values.addProperty("waterInteractions", true);
        values.addProperty("surfaceReflections", true);
        values.addProperty("contactShadows", true);
        values.addProperty("softParticles", true);
    }

    public String id() {
        return name().toLowerCase(Locale.ROOT);
    }

    public void apply(JsonObject settings) {
        values.entrySet().forEach(entry -> settings.add(entry.getKey(), entry.getValue()));
    }

    public static UrpQuality match(JsonObject settings) {
        for (var quality : values()) {
            if (quality.values.entrySet().stream().allMatch(entry -> {
                String key = entry.getKey();
                return entry.getValue().equals((settings.has(key) ? settings : ULTRA.values).get(key));
            })) return quality;
        }
        return null;
    }

    /** Explicit fields in a file override the preset, independently of JSON key order. */
    public static JsonObject expand(JsonObject settings) {
        if (!settings.has("preset")) return settings;
        var value = settings.get("preset");
        if (value.isJsonPrimitive() && value.getAsJsonPrimitive().isString()) {
            for (var quality : values()) {
                if (!quality.id().equals(value.getAsString())) continue;
                JsonObject result = quality.values.deepCopy();
                for (var entry : settings.entrySet()) {
                    if (!"preset".equals(entry.getKey())) result.add(entry.getKey(), entry.getValue());
                }
                return result;
            }
        }
        throw new IllegalArgumentException("Unknown URP preset " + value);
    }

    static JsonObject compact(JsonObject settings) {
        var quality = match(settings);
        if (quality == null || !settings.keySet().containsAll(quality.values.keySet())) return settings;
        var result = new JsonObject();
        result.addProperty("preset", quality.id());
        settings.entrySet().forEach(entry -> {
            if (!quality.values.has(entry.getKey())) result.add(entry.getKey(), entry.getValue());
        });
        return result;
    }
}
