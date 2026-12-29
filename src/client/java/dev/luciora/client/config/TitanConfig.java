package dev.luciora.client.config;

import com.google.gson.Gson;
import com.google.gson.GsonBuilder;
import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParseException;
import com.google.gson.Strictness;

import java.util.List;
import java.util.Objects;

/**
 * Typed view of luciora:titan's 16 live-configurable parameters matching TitanWorldPipeline::Configure.
 */
public record TitanConfig(
    String viewTransform,
    String debugView,
    boolean autoExposure,
    double exposureEv,
    double minEv,
    double maxEv,
    double bloomStrength,
    double atmosphereTurbidity,
    String ao,
    String aoQuality,
    double aoRadius,
    boolean shadows,
    int vsmCascades,
    boolean pcss,
    boolean contactShadows,
    boolean horizonShadows) {

    public static final String PIPELINE_ID = "luciora:titan";

    public static final List<String> VIEW_TRANSFORMS = List.of(
        "agx", "agx_punchy", "tony_mc_mapface", "pbr_neutral", "aces", "clamp");
    public static final List<String> AO_MODES = List.of("cortao", "off");
    public static final List<String> AO_QUALITIES = List.of("low", "medium", "high");
    public static final List<String> DEBUG_VIEWS = List.of(
        "none",
        "vis_clusters",
        "tile_classification",
        "albedo",
        "world_normal",
        "geometric_normal",
        "roughness_metallic",
        "ao",
        "material_id",
        "emissive_lightmap",
        "motion_vectors",
        "sky_aerial_lut",
        "exposure_histogram",
        "direct_shadow",
        "vsm_pages",
        "height_clipmap",
        "cortao",
        "bent_normal");

    public static final double EXPOSURE_EV_MIN = -16.0;
    public static final double EXPOSURE_EV_MAX = 16.0;
    public static final double BLOOM_MIN = 0.0;
    public static final double BLOOM_MAX = 1.0;
    public static final double TURBIDITY_MIN = 0.1;
    public static final double TURBIDITY_MAX = 10.0;
    public static final double AO_RADIUS_MIN = 0.5;
    public static final double AO_RADIUS_MAX = 8.0;
    public static final int VSM_CASCADES_MIN = 2;
    public static final int VSM_CASCADES_MAX = 4;

    public static final TitanConfig DEFAULT = new TitanConfig(
        "agx", "none", true, 0.0, -4.0, 8.0, 0.04, 1.0,
        "cortao", "medium", 2.5, true, 4, true, true, true);

    private static final Gson JSON = new GsonBuilder().setStrictness(Strictness.STRICT).create();
    private static final double EPSILON = 1e-4;

    public TitanConfig {
        Objects.requireNonNull(viewTransform, "viewTransform");
        Objects.requireNonNull(debugView, "debugView");
        Objects.requireNonNull(ao, "ao");
        Objects.requireNonNull(aoQuality, "aoQuality");
        if (!VIEW_TRANSFORMS.contains(viewTransform)) {
            throw new IllegalArgumentException("Invalid viewTransform: " + viewTransform);
        }
        if (!DEBUG_VIEWS.contains(debugView)) {
            throw new IllegalArgumentException("Invalid debugView: " + debugView);
        }
        if (!AO_MODES.contains(ao)) {
            throw new IllegalArgumentException("Invalid ao mode: " + ao);
        }
        if (!AO_QUALITIES.contains(aoQuality)) {
            throw new IllegalArgumentException("Invalid aoQuality: " + aoQuality);
        }
        if (!Double.isFinite(exposureEv) || exposureEv < EXPOSURE_EV_MIN || exposureEv > EXPOSURE_EV_MAX) {
            throw new IllegalArgumentException("exposureEv out of range: " + exposureEv);
        }
        if (!Double.isFinite(minEv) || minEv < EXPOSURE_EV_MIN || minEv > EXPOSURE_EV_MAX) {
            throw new IllegalArgumentException("minEv out of range: " + minEv);
        }
        if (!Double.isFinite(maxEv) || maxEv < EXPOSURE_EV_MIN || maxEv > EXPOSURE_EV_MAX) {
            throw new IllegalArgumentException("maxEv out of range: " + maxEv);
        }
        if (minEv > maxEv) {
            throw new IllegalArgumentException("minEv (" + minEv + ") exceeds maxEv (" + maxEv + ")");
        }
        if (!Double.isFinite(bloomStrength) || bloomStrength < BLOOM_MIN || bloomStrength > BLOOM_MAX) {
            throw new IllegalArgumentException("bloomStrength out of range: " + bloomStrength);
        }
        if (!Double.isFinite(atmosphereTurbidity) || atmosphereTurbidity < TURBIDITY_MIN || atmosphereTurbidity > TURBIDITY_MAX) {
            throw new IllegalArgumentException("atmosphereTurbidity out of range: " + atmosphereTurbidity);
        }
        if (!Double.isFinite(aoRadius) || aoRadius < AO_RADIUS_MIN || aoRadius > AO_RADIUS_MAX) {
            throw new IllegalArgumentException("aoRadius out of range: " + aoRadius);
        }
        if (vsmCascades < VSM_CASCADES_MIN || vsmCascades > VSM_CASCADES_MAX) {
            throw new IllegalArgumentException("vsmCascades out of range: " + vsmCascades);
        }
    }

    public static TitanConfig fromJson(String json) {
        if (json == null || json.isBlank()) {
            return DEFAULT;
        }
        JsonElement parsed;
        try {
            parsed = JSON.fromJson(json, JsonElement.class);
        } catch (JsonParseException ignored) {
            return DEFAULT;
        }
        if (parsed == null || !parsed.isJsonObject()) {
            return DEFAULT;
        }
        JsonObject obj = parsed.getAsJsonObject();
        String viewTransform = readChoice(obj, "viewTransform", VIEW_TRANSFORMS, DEFAULT.viewTransform);
        String debugView = readChoice(obj, "debugView", DEBUG_VIEWS, DEFAULT.debugView);
        boolean autoExposure = readBool(obj, "autoExposure", DEFAULT.autoExposure);
        double exposureEv = readDouble(obj, "exposureEv", EXPOSURE_EV_MIN, EXPOSURE_EV_MAX, DEFAULT.exposureEv);
        double minEv = readDouble(obj, "minEv", EXPOSURE_EV_MIN, EXPOSURE_EV_MAX, DEFAULT.minEv);
        double maxEv = readDouble(obj, "maxEv", EXPOSURE_EV_MIN, EXPOSURE_EV_MAX, DEFAULT.maxEv);
        if (minEv > maxEv) {
            minEv = DEFAULT.minEv;
            maxEv = DEFAULT.maxEv;
        }
        double bloomStrength = readDouble(obj, "bloomStrength", BLOOM_MIN, BLOOM_MAX, DEFAULT.bloomStrength);
        double atmosphereTurbidity = readDouble(obj, "atmosphereTurbidity", TURBIDITY_MIN, TURBIDITY_MAX, DEFAULT.atmosphereTurbidity);
        String ao = readChoice(obj, "ao", AO_MODES, DEFAULT.ao);
        String aoQuality = readChoice(obj, "aoQuality", AO_QUALITIES, DEFAULT.aoQuality);
        double aoRadius = readDouble(obj, "aoRadius", AO_RADIUS_MIN, AO_RADIUS_MAX, DEFAULT.aoRadius);
        boolean shadows = readBool(obj, "shadows", DEFAULT.shadows);
        int vsmCascades = readInt(obj, "vsmCascades", VSM_CASCADES_MIN, VSM_CASCADES_MAX, DEFAULT.vsmCascades);
        boolean pcss = readBool(obj, "pcss", DEFAULT.pcss);
        boolean contactShadows = readBool(obj, "contactShadows", DEFAULT.contactShadows);
        boolean horizonShadows = readBool(obj, "horizonShadows", DEFAULT.horizonShadows);
        return new TitanConfig(
            viewTransform, debugView, autoExposure, exposureEv, minEv, maxEv,
            bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius,
            shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public String toJson() {
        var obj = new JsonObject();
        if (!viewTransform.equals(DEFAULT.viewTransform)) {
            obj.addProperty("viewTransform", viewTransform);
        }
        if (!debugView.equals(DEFAULT.debugView)) {
            obj.addProperty("debugView", debugView);
        }
        if (autoExposure != DEFAULT.autoExposure) {
            obj.addProperty("autoExposure", autoExposure);
        }
        if (!nearlyEqual(exposureEv, DEFAULT.exposureEv)) {
            obj.addProperty("exposureEv", round(exposureEv));
        }
        if (!nearlyEqual(minEv, DEFAULT.minEv)) {
            obj.addProperty("minEv", round(minEv));
        }
        if (!nearlyEqual(maxEv, DEFAULT.maxEv)) {
            obj.addProperty("maxEv", round(maxEv));
        }
        if (!nearlyEqual(bloomStrength, DEFAULT.bloomStrength)) {
            obj.addProperty("bloomStrength", round(bloomStrength));
        }
        if (!nearlyEqual(atmosphereTurbidity, DEFAULT.atmosphereTurbidity)) {
            obj.addProperty("atmosphereTurbidity", round(atmosphereTurbidity));
        }
        if (!ao.equals(DEFAULT.ao)) {
            obj.addProperty("ao", ao);
        }
        if (!aoQuality.equals(DEFAULT.aoQuality)) {
            obj.addProperty("aoQuality", aoQuality);
        }
        if (!nearlyEqual(aoRadius, DEFAULT.aoRadius)) {
            obj.addProperty("aoRadius", round(aoRadius));
        }
        if (shadows != DEFAULT.shadows) {
            obj.addProperty("shadows", shadows);
        }
        if (vsmCascades != DEFAULT.vsmCascades) {
            obj.addProperty("vsmCascades", vsmCascades);
        }
        if (pcss != DEFAULT.pcss) {
            obj.addProperty("pcss", pcss);
        }
        if (contactShadows != DEFAULT.contactShadows) {
            obj.addProperty("contactShadows", contactShadows);
        }
        if (horizonShadows != DEFAULT.horizonShadows) {
            obj.addProperty("horizonShadows", horizonShadows);
        }
        return JSON.toJson(obj);
    }

    public TitanConfig withViewTransform(String value) {
        return new TitanConfig(value, debugView, autoExposure, exposureEv, minEv, maxEv, bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius, shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withDebugView(String value) {
        return new TitanConfig(viewTransform, value, autoExposure, exposureEv, minEv, maxEv, bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius, shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withAutoExposure(boolean value) {
        return new TitanConfig(viewTransform, debugView, value, exposureEv, minEv, maxEv, bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius, shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withExposureEv(double value) {
        double clamped = Math.clamp(round(value), EXPOSURE_EV_MIN, EXPOSURE_EV_MAX);
        return new TitanConfig(viewTransform, debugView, autoExposure, clamped, minEv, maxEv, bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius, shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withMinEv(double value) {
        double clamped = Math.clamp(round(value), EXPOSURE_EV_MIN, EXPOSURE_EV_MAX);
        double nextMax = Math.max(maxEv, clamped);
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, clamped, nextMax, bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius, shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withMaxEv(double value) {
        double clamped = Math.clamp(round(value), EXPOSURE_EV_MIN, EXPOSURE_EV_MAX);
        double nextMin = Math.min(minEv, clamped);
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, nextMin, clamped, bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius, shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withBloomStrength(double value) {
        double clamped = Math.clamp(round(value), BLOOM_MIN, BLOOM_MAX);
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, minEv, maxEv, clamped, atmosphereTurbidity, ao, aoQuality, aoRadius, shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withAtmosphereTurbidity(double value) {
        double clamped = Math.clamp(round(value), TURBIDITY_MIN, TURBIDITY_MAX);
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, minEv, maxEv, bloomStrength, clamped, ao, aoQuality, aoRadius, shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withAo(String value) {
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, minEv, maxEv, bloomStrength, atmosphereTurbidity, value, aoQuality, aoRadius, shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withAoQuality(String value) {
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, minEv, maxEv, bloomStrength, atmosphereTurbidity, ao, value, aoRadius, shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withAoRadius(double value) {
        double clamped = Math.clamp(round(value), AO_RADIUS_MIN, AO_RADIUS_MAX);
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, minEv, maxEv, bloomStrength, atmosphereTurbidity, ao, aoQuality, clamped, shadows, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withShadows(boolean value) {
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, minEv, maxEv, bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius, value, vsmCascades, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withVsmCascades(int value) {
        int clamped = Math.clamp(value, VSM_CASCADES_MIN, VSM_CASCADES_MAX);
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, minEv, maxEv, bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius, shadows, clamped, pcss, contactShadows, horizonShadows);
    }

    public TitanConfig withPcss(boolean value) {
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, minEv, maxEv, bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius, shadows, vsmCascades, value, contactShadows, horizonShadows);
    }

    public TitanConfig withContactShadows(boolean value) {
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, minEv, maxEv, bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius, shadows, vsmCascades, pcss, value, horizonShadows);
    }

    public TitanConfig withHorizonShadows(boolean value) {
        return new TitanConfig(viewTransform, debugView, autoExposure, exposureEv, minEv, maxEv, bloomStrength, atmosphereTurbidity, ao, aoQuality, aoRadius, shadows, vsmCascades, pcss, contactShadows, value);
    }

    private static String readChoice(JsonObject obj, String key, List<String> allowed, String fallback) {
        JsonElement val = obj.get(key);
        if (val != null && val.isJsonPrimitive() && val.getAsJsonPrimitive().isString()) {
            String text = val.getAsString();
            if (allowed.contains(text)) {
                return text;
            }
        }
        return fallback;
    }

    private static boolean readBool(JsonObject obj, String key, boolean fallback) {
        JsonElement val = obj.get(key);
        if (val != null && val.isJsonPrimitive() && val.getAsJsonPrimitive().isBoolean()) {
            return val.getAsBoolean();
        }
        return fallback;
    }

    private static double readDouble(JsonObject obj, String key, double min, double max, double fallback) {
        JsonElement val = obj.get(key);
        if (val != null && val.isJsonPrimitive() && val.getAsJsonPrimitive().isNumber()) {
            double num = val.getAsDouble();
            if (Double.isFinite(num) && num >= min && num <= max) {
                return num;
            }
        }
        return fallback;
    }

    private static int readInt(JsonObject obj, String key, int min, int max, int fallback) {
        JsonElement val = obj.get(key);
        if (val != null && val.isJsonPrimitive() && val.getAsJsonPrimitive().isNumber()) {
            double num = val.getAsDouble();
            if (Double.isFinite(num) && Math.rint(num) == num && num >= min && num <= max) {
                return (int) num;
            }
        }
        return fallback;
    }

    private static boolean nearlyEqual(double a, double b) {
        return Math.abs(a - b) < EPSILON;
    }

    private static double round(double value) {
        double rounded = Math.round(value * 100.0) / 100.0;
        return rounded == -0.0 ? 0.0 : rounded;
    }
}
