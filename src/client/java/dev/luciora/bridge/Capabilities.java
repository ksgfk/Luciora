package dev.luciora.bridge;

/**
 * Bit positions and takeover values are shared with luciora/bridge.h.
 */
public final class Capabilities {
    public static final int DRAW_PASSTHROUGH = 1 << 0;
    public static final int SAFE_CANVAS_WRAP = 1 << 1;
    public static final int JITTER_REDIRECT = 1 << 2;
    public static final int SHADER_REPLACEABLE = 1 << 3;
    public static final int VERTEX_POSITION_KNOWN = 1 << 4;
    public static final int RESIDENT_360_SCENE = 1 << 5;
    public static final int ATLAS_MATERIAL_LUT = 1 << 6;
    public static final int COMPANION_NORMAL = 1 << 7;
    public static final int COMPANION_SPECULAR = 1 << 8;
    public static final int EXACT_PRIMITIVE_MATERIAL = 1 << 9;
    public static final int PURE_VOXEL_AO = 1 << 10;
    public static final int MOTION_HISTORY = 1 << 11;
    public static final int L1_PER_DRAW = 1;
    public static final int L2_PREP_ELISION = 2;
    public static final int L3_EXCLUSIVE_RESIDENT = 3;

    private Capabilities() {
    }
}
