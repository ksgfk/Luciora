package dev.raynium.client.pipeline;

import dev.raynium.bridge.MaterialTag;
import java.util.HashSet;
import java.util.List;

/** Tags here take precedence over the material's tags for subsequent draws in the current stream. */
public record WorldDrawMetadata(int queue, int renderingLayerMask, List<MaterialTag> tags) {
    public WorldDrawMetadata {
        tags = List.copyOf(tags);
        var keys = new HashSet<Integer>();
        for (var tag : tags) if (!keys.add(tag.key())) throw new IllegalArgumentException("Duplicate world draw tag key");
    }
}
