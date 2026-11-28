package dev.raynium.bridge;

import java.util.List;
import java.util.Objects;
import java.util.regex.Pattern;

/** A named world stage. Null lightMode replays the recorded stage. */
public record WorldDrawPass(int event, String lightMode, FilteringSettings filter, boolean defaultPass, List<MaterialTag> claimedTags) implements WorldPass {
    private static final Pattern ID = Pattern.compile("[a-z0-9_.-]+:[a-z0-9_./-]+");

    public WorldDrawPass {
        if (lightMode != null) requireId(lightMode);
        Objects.requireNonNull(filter);
        claimedTags = List.copyOf(claimedTags);
        if (defaultPass && !claimedTags.isEmpty()) throw new IllegalArgumentException("A default pass cannot claim tags");
    }

    public static String requireId(String id) {
        if (!ID.matcher(id).matches()) throw new IllegalArgumentException("Invalid world renderer or stage identifier: " + id);
        return id;
    }
}
