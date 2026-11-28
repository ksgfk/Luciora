package dev.raynium.bridge;

import java.util.List;

/** Queue bounds are inclusive unsigned values. A draw must share a layer and match all required tags. */
public record FilteringSettings(int firstQueue, int lastQueue, int renderingLayerMask, List<MaterialTag> requiredTags, List<MaterialTag> excludedTags) {
    public static final FilteringSettings ALL = new FilteringSettings(0, -1, -1, List.of(), List.of());

    public FilteringSettings {
        if (Integer.compareUnsigned(firstQueue, lastQueue) > 0) throw new IllegalArgumentException("Reversed world queue range");
        requiredTags = List.copyOf(requiredTags);
        excludedTags = List.copyOf(excludedTags);
    }
}
