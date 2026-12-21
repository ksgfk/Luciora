package dev.luciora.diagnostics;

/** Immutable ABI description shared by the writer and read-only scene observers. Enum order follows bridge.h. */
public record SurfaceMaterial(Archetype archetype, Translucency translucencyFamily, Wind windMode,
                              float roughness, float metallic, float reflectance, float emission, float porosity,
                              float subsurface, float upwardNormalWeight, float windStrength, float reactiveWeight) {
    public enum Archetype {
        DEFAULT, STONE, METAL, WOOD, FOLIAGE_LEAVES, FOLIAGE_CROSS, WATER, GLASS, EMISSIVE, AMETHYST, CLOTH, SLIME
    }

    public enum Translucency {
        NONE, REFRACTIVE_FLUID, TRANSLUCENT_SURFACE
    }

    public enum Wind {
        NONE, LEAVES, CROSS_PLANT, HANGING
    }

    public static final SurfaceMaterial DEFAULT = new SurfaceMaterial(Archetype.DEFAULT, Translucency.NONE,
            Wind.NONE, 1, 0, 0.04F, 0, 0, 0, 0, 0, 0);
}
