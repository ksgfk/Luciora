package dev.luciora.client.pipeline;

import dev.luciora.client.world.PartMotion;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.util.Arrays;
import net.minecraft.client.Camera;
import net.minecraft.client.Minecraft;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.GameRenderer;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import net.minecraft.core.Holder;
import net.minecraft.tags.BiomeTags;
import net.minecraft.world.effect.MobEffects;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.Biomes;
import net.minecraft.world.level.material.FogType;

/** Extracted with the level. The render thread never queries live chunks or the camera entity. */
public final class WorldEnvironment {
    public interface Owner {
        WorldEnvironment luciora$environment();
    }

    private final float[] weights = new float[8];
    private final WaterState water = new WaterState();
    private final LocalLights localLights = new LocalLights();
    private LightVolume volume;
    private int environment, particleFlags;
    private float rain, thunder, nightVision, skyLight, blockLight, seaLevel;

    int particleFlags() {
        if (environment == 1 && volume != null) {
            boolean visible = skyLight == 0 ? volume.hasSuspendedMatter() : volume.hasSurfaceMatter();
            if (!visible) return 0;
        }
        return particleFlags;
    }

    public void sectionChanged(int x, int y, int z) {
        if (environment != 0) localLights.invalidate(x, y, z);
        if (volume != null) volume.invalidate(x, y, z);
        if (water.interactions() != null) water.interactions().invalidate(x, y, z);
    }

    MemorySegment volume() {
        return volume == null ? MemorySegment.NULL : volume.snapshot();
    }

    public PartMotion.HandSink handLights() {
        return localLights;
    }

    MemorySegment lights() {
        return localLights.snapshot();
    }

    public static float immersedFov(ClientLevel level, Camera camera, float scale) {
        return WaterState.immersedFov(WaterState.findSurface(level, camera.blockPosition(), camera.position().y), scale);
    }

    public void clear() {
        if (environment != 0) localLights.clear();
        volume = null;
        water.clear();
        environment = 0;
        particleFlags = 0;
    }

    public void extract(ClientLevel level, Camera camera, LevelRenderState state, boolean interactions, boolean coloredShadows, boolean waterReflections) {
        float partialTick = state.worldPartialTicks;
        environment = switch (level.dimensionType().skybox()) {
            case OVERWORLD -> 1;
            case END -> 2;
            case NONE -> 3;
        };
        particleFlags = switch (Minecraft.getInstance().options.particles().get()) {
            case ALL -> 256;
            case DECREASED -> 256 | 512;
            case MINIMAL -> 0;
        };
        var eye = camera.blockPosition();
        skyLight = level.getBrightness(LightLayer.SKY, eye) / 15f;
        blockLight = level.getBrightness(LightLayer.BLOCK, eye) / 15f;
        seaLevel = level.getSeaLevel();
        rain = environment == 1 ? level.getRainLevel(partialTick) : 0;
        thunder = environment == 1 ? level.getThunderLevel(partialTick) : 0;
        water.extract(level, camera, state.gameTime, partialTick, rain, interactions);
        localLights.extract(level, camera, partialTick, water, state);
        if (volume == null) volume = new LightVolume();
        volume.extract(level, eye, water.interactions(), coloredShadows, waterReflections && water.submerged(), particleFlags != 0);
        nightVision = camera.entity() instanceof LivingEntity living && living.hasEffect(MobEffects.NIGHT_VISION)
            ? GameRenderer.nightVisionScale(living, partialTick) : 0;

        Arrays.fill(weights, 0);
        var p = camera.position();
        if (environment == 1 || environment == 3)
            sampleBiomes(level, p.x / 12.0, p.y / 8.0, p.z / 12.0);
    }

    // Quadratic B-spline on a fixed world grid. Neighbouring cameras share taps even across chunk edges.
    static float weight(double distance) {
        double d = Math.abs(distance);
        if (d < 0.5)
            return (float)(0.75 - d * d);
        return d < 1.5 ? (float)(0.5 * (1.5 - d) * (1.5 - d)) : 0;
    }

    private void sampleBiomes(ClientLevel level, double x, double y, double z) {
        int cx = (int)Math.round(x), cy = (int)Math.floor(y), cz = (int)Math.round(z);
        float height = (float)(y - cy);
        height = height * height * (3 - 2 * height);
        float total = 0;
        for (int i = cx - 1; i <= cx + 1; ++i) {
            for (int j = cz - 1; j <= cz + 1; ++j) {
                if (!level.hasChunk(i * 12 >> 4, j * 12 >> 4))
                    continue;
                float w = weight(x - i) * weight(z - j);
                total += w;
                for (int k = 0; k <= 1; ++k) {
                    int palette = palette(level.getBiome(i * 12, (cy + k) * 8, j * 12));
                    if (palette >= 0)
                        weights[palette] += w * (k == 0 ? 1 - height : height);
                }
            }
        }
        if (total > 0)
            for (int i = 0; i < weights.length; ++i)
                weights[i] /= total;
    }

    private int palette(Holder<Biome> biome) {
        if (environment == 3) {
            if (biome.is(Biomes.WARPED_FOREST)) return 0;
            if (biome.is(Biomes.SOUL_SAND_VALLEY)) return 1;
            if (biome.is(Biomes.BASALT_DELTAS)) return 2;
            if (biome.is(Biomes.CRIMSON_FOREST)) return 3;
            return -1;
        }
        if (biome.is(Biomes.CHERRY_GROVE) || biome.is(Biomes.FLOWER_FOREST)) return 3;
        if (biome.is(Biomes.SWAMP) || biome.is(Biomes.MANGROVE_SWAMP) || biome.is(Biomes.PALE_GARDEN)) return 5;
        if (biome.is(BiomeTags.IS_JUNGLE) || biome.is(Biomes.LUSH_CAVES)) return 0;
        if (biome.is(BiomeTags.IS_SAVANNA)) return 6;
        if (biome.is(BiomeTags.IS_BADLANDS) || biome.is(Biomes.DESERT)) return 1;
        var climate = biome.value();
        if (climate.getBaseTemperature() < 0.15f) return 2;
        if (biome.is(BiomeTags.IS_OCEAN) || biome.is(BiomeTags.IS_RIVER) || biome.is(Biomes.BEACH)) return 4;
        if (biome.is(BiomeTags.IS_MOUNTAIN) || biome.is(Biomes.MEADOW)) return 7;
        if (climate.getBaseTemperature() >= 1.5f && !climate.hasPrecipitation()) return 1;
        return -1;
    }

    public void write(ByteBuffer data, LevelRenderState level, CameraRenderState camera) {
        if (environment == 0)
            return;
        var fog = camera.fogType;
        boolean obscured = camera.entityRenderState.doesMobEffectBlockSky || fog == FogType.LAVA || fog == FogType.POWDER_SNOW;
        data.putInt(environment).putInt(obscured ? 2 : fog == FogType.WATER ? 1 : 0);
        for (float w : weights)
            data.putFloat(w);
        // Keep sub-tick precision over long sessions.
        data.putFloat(((level.gameTime & 0xfffffL) + level.worldPartialTicks) / 20f);
        data.putFloat(rain).putFloat(thunder).putFloat(nightVision);
        var phase = level.skyRenderState.moonPhase;
        data.putFloat(skyLight).putFloat(blockLight).putFloat(phase == null ? 0 : phase.index() / 8f).putFloat(seaLevel);
        water.write(data, fog);
        var sky = level.skyRenderState;
        if (environment == 2)
            endFlash(data, sky.endFlashXAngle, sky.endFlashYAngle, sky.endFlashIntensity);
        else
            localLights.writeFlash(data);
    }

    // Match SkyRenderer's Y(180 - yaw) then X(-90 - pitch) rotation of +Y.
    static void endFlash(ByteBuffer data, float pitch, float yaw, float intensity) {
        double x = Math.toRadians(pitch), y = Math.toRadians(yaw);
        data.putFloat((float)(-Math.sin(y) * Math.cos(x))).putFloat((float)-Math.sin(x))
            .putFloat((float)(Math.cos(y) * Math.cos(x))).putFloat(intensity);
    }
}
