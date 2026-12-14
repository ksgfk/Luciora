package dev.luciora.client.pipeline;

import dev.luciora.client.terrain.SectionClimate;
import java.nio.ByteBuffer;
import net.minecraft.client.Camera;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.BiomeColors;
import net.minecraft.core.BlockPos;
import net.minecraft.tags.FluidTags;
import net.minecraft.world.effect.MobEffects;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.LivingEntity;
import net.minecraft.world.level.levelgen.Heightmap;
import net.minecraft.world.level.material.FogType;
import net.minecraft.world.phys.Vec3;

/** Eye medium and the closest active surface disturbances, captured on the extraction thread. */
final class WaterState {
    private WaterInteractions interactions;
    private float turbidity, surface, lens, wetness, precipitation, darkness, blindness;
    private double lastTime;
    private ClientLevel world;
    private int tint;
    private boolean submerged;

    boolean submerged() {
        return submerged;
    }

    void clear() {
        world = null;
        interactions = null;
    }

    void extract(ClientLevel level, Camera camera, long gameTime, float partial, float rain, boolean interactive) {
        var eye = camera.blockPosition();
        var biome = level.getBiome(eye);
        tint = BiomeColors.getAverageWaterColor(level, eye);
        turbidity = SectionClimate.turbidity(biome);
        surface = findSurface(level, eye, camera.position().y);
        double now = (gameTime + (double)partial) * .05;
        boolean water = camera.getFogType() == FogType.WATER;
        boolean reset = world != level || now < lastTime - .1;
        double dt = reset ? 0 : Math.max(0, now - lastTime);
        if (reset) {
            lens = 0;
            wetness = rain;
        }
        if (interactive) {
            if (reset || interactions == null) interactions = new WaterInteractions();
            interactions.begin(now, camera.position());
        } else {
            interactions = null;
        }
        if (water) lens = 0;
        else if (!reset && submerged) lens = 1;
        else lens = Math.max(0, lens - (float)dt / 2.8f);
        wetness += (rain - wetness) * (float)-Math.expm1(-dt / (rain > wetness ? 1.7 : 26));
        precipitation = level.getHeight(Heightmap.Types.MOTION_BLOCKING, eye.getX(), eye.getZ()) <= eye.getY()
            ? switch (biome.value().getPrecipitationAt(eye, level.getSeaLevel())) {
                case RAIN -> 1;
                case SNOW -> -1;
                case NONE -> 0;
            } : 0;
        world = level;
        lastTime = now;
        submerged = water;
        darkness = blindness = 0;
        if (camera.entity() instanceof LivingEntity living) {
            var dark = living.getEffect(MobEffects.DARKNESS);
            if (dark != null) darkness = dark.getBlendFactor(living, partial);
            var blind = living.getEffect(MobEffects.BLINDNESS);
            if (blind != null) blindness = blind.isInfiniteDuration() ? 1 : Math.clamp((blind.getDuration() - partial) / 20, 0, 1);
        }
    }

    // Match the 75 mm spherical port in dome.hlsli. At both endpoints
    // the derivative vanishes, including at a change of FogType.
    static float immersedFov(float surfaceY, float scale) {
        float t = Math.clamp(surfaceY / .075f, 0, 1);
        return 1 + (scale - 1) * (t * t * (3 - 2 * t));
    }

    static float findSurface(ClientLevel level, BlockPos eye, double y) {
        var cursor = eye.mutable();
        if (!level.getFluidState(cursor).is(FluidTags.SWIMMABLE)) cursor.setY(eye.getY() - 1);
        var fluid = level.getFluidState(cursor);
        if (!fluid.is(FluidTags.SWIMMABLE)) return -64;
        for (int i = 0; i < 32; ++i) {
            float height = fluid.getHeight(level, cursor);
            if (height < 1) return (float)(cursor.getY() + (double)height - y);
            cursor.setY(cursor.getY() + 1);
            fluid = level.getFluidState(cursor);
            if (!fluid.is(FluidTags.SWIMMABLE)) return (float)(cursor.getY() - y);
        }
        return 32;
    }

    WaterInteractions interactions() {
        return interactions;
    }

    void observe(Entity entity, Vec3 eye, float partial) {
        if (interactions != null) interactions.observe(world, entity, eye, partial);
    }

    void write(ByteBuffer data, FogType fog) {
        data.putFloat((tint >> 16 & 255) / 255f).putFloat((tint >> 8 & 255) / 255f).putFloat((tint & 255) / 255f).putFloat(turbidity);
        data.putFloat(surface).putFloat(lens).putFloat(wetness).putFloat(precipitation);
        data.putFloat(darkness).putFloat(blindness).putInt(fog == FogType.LAVA ? 1 : fog == FogType.POWDER_SNOW ? 2 : 0);
        if (interactions != null) interactions.write(data);
        else data.putInt(0).position(data.position() + WaterInteractions.LIMIT * 16);
    }
}
