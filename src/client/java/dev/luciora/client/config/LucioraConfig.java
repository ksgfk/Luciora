package dev.luciora.client.config;

import dev.luciora.client.rhi.NativeRenderer;
import java.util.Locale;

public record LucioraConfig(boolean rhiValidation, boolean singleThread, PresentationLatency presentationLatency, int backBufferCount) {
    public static final String PROPERTY_PRESENTATION_LATENCY = "luciora.presentation.latency";
    public static final LucioraConfig DEFAULT = new LucioraConfig(Boolean.getBoolean("luciora.rhi.validation"),
            Boolean.getBoolean("luciora.render.singleThread"),
            PresentationLatency.parse(System.getProperty(PROPERTY_PRESENTATION_LATENCY, "auto")), 0);

    public enum PresentationLatency {
        AUTO(0),
        LOW(NativeRenderer.SurfaceState.LOW_LATENCY),
        OFF(NativeRenderer.SurfaceState.DISABLE_PACING),
        REFLEX(NativeRenderer.SurfaceState.REFLEX),
        REFLEX_BOOST(NativeRenderer.SurfaceState.REFLEX_BOOST);

        public final int surfaceFlags;
        PresentationLatency(int surfaceFlags) {
            this.surfaceFlags = surfaceFlags;
        }
        public String id() {
            return name().toLowerCase(Locale.ROOT);
        }
        public boolean usesReflex() {
            return this == REFLEX || this == REFLEX_BOOST;
        }
        public PresentationLatency forDevice(boolean reflex) {
            return switch (this) {
                case LOW -> reflex ? REFLEX : LOW;
                case REFLEX, REFLEX_BOOST -> reflex ? this : LOW;
                default -> this;
            };
        }
        public static PresentationLatency parse(String value) {
            return switch (value) {
                case "auto" -> AUTO;
                case "low" -> LOW;
                case "off" -> OFF;
                case "reflex" -> REFLEX;
                case "reflex_boost" -> REFLEX_BOOST;
                default -> throw new IllegalArgumentException("Invalid presentationLatency '" + value + "' (auto, low, off, reflex, reflex_boost)");
            };
        }
    }

}
