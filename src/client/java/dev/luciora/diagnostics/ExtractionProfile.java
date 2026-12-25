package dev.luciora.diagnostics;

import java.util.ArrayList;
import java.util.List;
import java.util.Objects;

/**
 * Frozen startup extraction contract declared by the locked C++ world pipeline.
 */
public record ExtractionProfile(
    String pipelineId,
    int canvasMode,
    int transparencyModel,
    int terrainLayout,
    int preferredStreams,
    int requiredCapabilities,
    int quadStrideBytes) {
    public static final int CANVAS_LDR = 0;
    public static final int CANVAS_LINEAR_REACTIVE = 1;

    public static final int TRANSPARENCY_PASSTHROUGH = 0;
    public static final int TRANSPARENCY_VANILLA_ORDERED = 1;
    public static final int TRANSPARENCY_PHYSICAL = 2;

    public static final int TERRAIN_LAYOUT_NATIVE_RAW = 0;
    public static final int TERRAIN_LAYOUT_VANILLA_SLIM = 1;
    public static final int TERRAIN_LAYOUT_MODERN_CLUSTER_SOA = 2;

    public static final int EXTRACT_NONE = 0;
    public static final int EXTRACT_MATERIALS = 1 << 0;
    public static final int EXTRACT_PURE_VOXEL_AO = 1 << 1;
    public static final int EXTRACT_PBR_ATLASES = 1 << 2;
    public static final int EXTRACT_MATERIAL_LUT = 1 << 3;
    public static final int EXTRACT_ENVIRONMENT = 1 << 4;
    public static final int EXTRACT_TEMPORAL_HISTORY = 1 << 5;
    public static final int EXTRACT_RESIDENT_360 = 1 << 6;
    public static final int EXTRACT_ALL =
        EXTRACT_MATERIALS
            | EXTRACT_PURE_VOXEL_AO
            | EXTRACT_PBR_ATLASES
            | EXTRACT_MATERIAL_LUT
            | EXTRACT_ENVIRONMENT
            | EXTRACT_TEMPORAL_HISTORY
            | EXTRACT_RESIDENT_360;

    public static final ExtractionProfile FULL = new ExtractionProfile(
        "mojang",
        CANVAS_LDR,
        TRANSPARENCY_PASSTHROUGH,
        TERRAIN_LAYOUT_NATIVE_RAW,
        EXTRACT_ALL,
        0,
        0);

    public record RegisteredPipeline(String id, ExtractionProfile profile) {}

    private static volatile ExtractionProfile current = FULL;

    public static ExtractionProfile current() {
        return current;
    }

    public static void freeze(ExtractionProfile profile) {
        current = Objects.requireNonNull(profile);
    }

    public boolean linearCanvas() {
        return canvasMode == CANVAS_LINEAR_REACTIVE;
    }

    public boolean customTerrainLayout() {
        return terrainLayout != TERRAIN_LAYOUT_NATIVE_RAW;
    }

    public boolean materials() {
        return (preferredStreams & EXTRACT_MATERIALS) != 0;
    }

    public boolean pureVoxelAo() {
        return (preferredStreams & EXTRACT_PURE_VOXEL_AO) != 0;
    }

    public boolean pbrAtlases() {
        return (preferredStreams & EXTRACT_PBR_ATLASES) != 0;
    }

    public boolean materialLut() {
        return (preferredStreams & EXTRACT_MATERIAL_LUT) != 0;
    }

    public boolean environment() {
        return (preferredStreams & EXTRACT_ENVIRONMENT) != 0;
    }

    public boolean temporalHistory() {
        return (preferredStreams & EXTRACT_TEMPORAL_HISTORY) != 0;
    }

    public boolean resident360() {
        return (preferredStreams & EXTRACT_RESIDENT_360) != 0;
    }

    public String terrainLayoutName() {
        return switch (terrainLayout) {
            case TERRAIN_LAYOUT_NATIVE_RAW -> "NATIVE_RAW";
            case TERRAIN_LAYOUT_VANILLA_SLIM -> "VANILLA_SLIM";
            case TERRAIN_LAYOUT_MODERN_CLUSTER_SOA -> "MODERN_CLUSTER_SOA";
            default -> "LAYOUT_" + terrainLayout;
        };
    }

    public String streamSummary() {
        if (preferredStreams == EXTRACT_NONE) {
            return "none";
        }
        List<String> names = new ArrayList<>(7);
        if (materials()) {
            names.add("materials");
        }
        if (pureVoxelAo()) {
            names.add("pureVoxelAo");
        }
        if (pbrAtlases()) {
            names.add("pbrAtlases");
        }
        if (materialLut()) {
            names.add("materialLut");
        }
        if (environment()) {
            names.add("environment");
        }
        if (temporalHistory()) {
            names.add("temporalHistory");
        }
        if (resident360()) {
            names.add("resident360");
        }
        return String.join(",", names);
    }
}
