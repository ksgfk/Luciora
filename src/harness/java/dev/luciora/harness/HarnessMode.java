package dev.luciora.harness;

/** Reference JVMs omit the production mod. Packaged probes discover the native scene in the JAR. */
public final class HarnessMode {
    public static final boolean NATIVE = System.getProperty("luciora.native.dir") != null
            || Boolean.getBoolean("luciora.harness.packaged");

    private HarnessMode() {
    }
}
