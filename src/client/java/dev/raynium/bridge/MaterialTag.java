package dev.raynium.bridge;

/** Both IDs belong to the same renderer and remain valid across its shader-pack reloads. */
public record MaterialTag(int key, int value) {
    public MaterialTag {
        if (key == 0 || value == 0) throw new IllegalArgumentException("Material tag IDs must be nonzero");
    }

    public static MaterialTag intern(NativeRenderer renderer, String key, String value) {
        return new MaterialTag(renderer.internTag(key), renderer.internTag(value));
    }
}
