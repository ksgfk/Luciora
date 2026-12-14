package dev.luciora.client.pipeline;

import java.nio.ByteBuffer;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.core.BlockPos;
import net.minecraft.tags.FluidTags;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.vehicle.boat.AbstractBoat;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.phys.Vec3;

/** A disturbance stays at its world position while the emitted waves decay, independently of the camera. */
final class WaterInteractions {
    static final int LIMIT = 8, BLOCKS = 24;
    private static final double LIFETIME = 3.2;

    private static final class Patch {
        final int[] water = new int[BLOCKS];
        int entity, motion, left, row, front;
        double x, y, z, time, strength;
        boolean dirty = true;

        void locate(Vec3 eye) {
            int bx = origin(x, eye.x), bz = origin(z, eye.z), by = (int)Math.floor(y - .015625);
            dirty |= bx != left || bz != front || by != row;
            left = bx;
            row = by;
            front = bz;
        }

        private static int origin(double p, double eye) {
            // Quantize exactly as PerView does, including directly on a section edge.
            int block = (int)Math.floor(eye);
            return block + (int)Math.floor((float)(p - eye) + (float)(eye - block)) - BLOCKS / 2;
        }

        double score(double now, Vec3 eye) {
            return strength * Math.exp((time - now) * 2) / (4 + eye.distanceToSqr(x, y, z));
        }

        void boundary(ClientLevel level, BlockPos.MutableBlockPos cursor) {
            for (int z = 0; z < BLOCKS; ++z) {
                int mask = 0;
                for (int x = 0; x < BLOCKS; ++x) {
                    int bx = left + x, bz = front + z;
                    if (!level.hasChunk(bx >> 4, bz >> 4)) continue;
                    var state = level.getBlockState(cursor.set(bx, row, bz));
                    if ((!state.is(Blocks.WATER) && !state.is(Blocks.BUBBLE_COLUMN)) || state.getFluidState().isFalling()) continue;
                    if (level.getBlockState(cursor.setY(row + 1)).isAir()) mask |= 1 << x;
                }
                water[z] = mask;
            }
            dirty = false;
        }
    }

    private final Patch[] patches = new Patch[LIMIT];
    private Vec3 eye;
    private int count;
    private double now;

    void begin(double time, Vec3 camera) {
        now = time;
        eye = camera;
        int i = 0;
        while (i < count) {
            var p = patches[i];
            if (time - p.time >= LIFETIME || eye.distanceToSqr(p.x, p.y, p.z) > 60 * 60) {
                patches[i] = patches[--count];
                patches[count] = p;
                continue;
            }
            p.motion = 0;
            p.locate(eye);
            i++;
        }
    }

    void invalidate(int x, int y, int z) {
        for (int i = 0; i < count; ++i) {
            var p = patches[i];
            if (x >= (p.left >> 4) && x <= (p.left + BLOCKS - 1 >> 4) &&
                z >= (p.front >> 4) && z <= (p.front + BLOCKS - 1 >> 4) && y >= (p.row >> 4) && y <= (p.row + 1 >> 4))
                p.dirty = true;
        }
    }

    static int motion(double vx, double vz, float beam, double impulse) {
        int mx = (int)Math.round(Math.clamp(vx / 12, -1, 1) * 127);
        int mz = (int)Math.round(Math.clamp(vz / 12, -1, 1) * 127);
        return mx & 255 | (mz & 255) << 8 | Math.round(Math.clamp(beam / 4, 0, 1) * 255) << 16
            | (int)Math.round(Math.clamp(impulse / 6, 0, 1) * 255) << 24;
    }

    void observe(ClientLevel level, Entity entity, Vec3 camera, float partial) {
        if (entity.isPassenger() || !(entity instanceof AbstractBoat || entity.isInWater())) return;
        Vec3 pos = entity.getPosition(partial);
        if (camera.distanceToSqr(pos) > 48 * 48) return;
        double dx = (entity.getX() - entity.xo) * 20;
        double dz = (entity.getZ() - entity.zo) * 20;
        double dy = Math.abs(entity.getY() - entity.yo) * 20;
        double speed = Math.sqrt(dx * dx + dz * dz);
        if (speed + dy < .12 || speed > 32 || dy > 96) return;
        double height = entity.getFluidHeight(FluidTags.SWIMMABLE);
        if (height > entity.getBbHeight() + .18) return;
        var cell = BlockPos.containing(pos.x, pos.y + Math.max(0, height) - .06, pos.z);
        var fluid = level.getFluidState(cell);
        if (!fluid.is(FluidTags.SWIMMABLE) || fluid.isFalling()) return;
        float top = fluid.getHeight(level, cell);
        if (top >= 1 || pos.y > cell.getY() + top + .18) return;
        disturb(entity.getId(), pos.x, cell.getY() + top, pos.z, motion(dx, dz, entity.getBbWidth(), dy),
            (speed + dy) * entity.getBbWidth());
    }

    void disturb(int entity, double x, double y, double z, int motion, double strength) {
        int slot = 0;
        while (slot < count && patches[slot].entity != entity) slot++;
        if (slot == LIMIT) {
            slot = 0;
            for (int i = 1; i < count; ++i)
                if (patches[i].score(now, eye) < patches[slot].score(now, eye)) slot = i;
            if (patches[slot].score(now, eye) >= strength / (4 + eye.distanceToSqr(x, y, z))) return;
        } else if (slot == count) {
            if (patches[slot] == null) patches[slot] = new Patch();
            patches[count++].dirty = true;
        }
        var p = patches[slot];
        p.x = x;
        p.y = y;
        p.z = z;
        p.entity = entity;
        p.motion = motion;
        p.time = now;
        p.strength = strength;
        p.locate(eye);
    }

    void boundaries(ClientLevel level, int[] data, int offset) {
        if (count == 0) return;
        var cursor = new BlockPos.MutableBlockPos();
        for (int i = 0; i < count; ++i) {
            var p = patches[i];
            if (p.dirty) p.boundary(level, cursor);
            data[offset++] = p.entity;
            System.arraycopy(p.water, 0, data, offset, BLOCKS);
            offset += BLOCKS;
        }
    }

    void write(ByteBuffer data) {
        data.putInt(count);
        for (int i = 0; i < count; ++i) {
            var p = patches[i];
            data.putFloat((float)(p.x - eye.x)).putFloat((float)(p.y - eye.y)).putFloat((float)(p.z - eye.z)).putInt(p.motion);
        }
        data.position(data.position() + (LIMIT - count) * 16);
    }
}
