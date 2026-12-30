package dev.luciora.harness;

/**
 * Reference JVMs omit the production mod. Packaged probes discover the native scene in the JAR.
 */
public final class HarnessMode {
    public static final String SODIUM_PROPERTY = "luciora.harness.sodium";
    public static final boolean NATIVE = System.getProperty("luciora.native.dir") != null || Boolean.getBoolean("luciora.harness.packaged");

    private HarnessMode() {
    }

    /**
     * Reject the retired Sodium source selector; only unset or explicit "false" is permitted for vanilla runs.
     */
    public static void requireVanillaSource() {
        requireVanillaSource(System.getProperty(SODIUM_PROPERTY));
    }

    public static void requireVanillaSource(String sodiumProperty) {
        if (sodiumProperty != null && !sodiumProperty.equalsIgnoreCase("false")) {
            throw new IllegalArgumentException(
                "Unsupported obsolete terrain source selector -D" + SODIUM_PROPERTY + "=" + sodiumProperty
                    + "; Luciora harness supports vanilla terrain only");
        }
    }

    public static void requireVanillaSource(String sodiumProperty, boolean sodiumModLoaded) {
        requireVanillaSource(sodiumProperty);
        if (sodiumModLoaded) {
            throw new IllegalStateException("Unsupported terrain mod 'sodium' loaded; Luciora harness supports vanilla terrain only");
        }
    }
}
