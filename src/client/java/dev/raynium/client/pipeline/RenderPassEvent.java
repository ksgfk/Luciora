package dev.raynium.client.pipeline;

/** Insertion points in the recorded Minecraft world. Equal events retain feature registration order. */
public enum RenderPassEvent {
    BEFORE_SKY(-700), BEFORE_OPAQUE(-600), BEFORE_TRANSPARENCY(-500),
    BEFORE_OIT_TRANSMITTANCE(-400), BEFORE_OIT_ACCUMULATE(-300), BEFORE_OUTLINE(-200),
    BEFORE_OVERLAYS(-100), AFTER_WORLD(0);

    private final int value;
    RenderPassEvent(int value) { this.value = value; }
    public int value() { return value; }

    /** Owned by one Minecraft graph, including groups separated by external frame passes or submissions. */
    public static final class Timeline {
        private long next = Integer.MIN_VALUE;
        public long advanceThrough(int last) {
            long first = next;
            if (first <= last) next = (long)last + 1;
            return first;
        }
    }
}
