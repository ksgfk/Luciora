package dev.luciora.harness;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

import dev.luciora.diagnostics.SceneTelemetry;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.ChunkBuildOutput;
import net.caffeinemc.mods.sodium.client.render.chunk.terrain.DefaultTerrainRenderPasses;
import net.caffeinemc.mods.sodium.client.world.LevelSlice;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.block.Blocks;
import org.joml.Vector3f;

public final class SodiumTerrainAudit {
    private SodiumTerrainAudit() {
    }

    public static void inspect(LevelSlice level, ChunkBuildOutput output) {
        TerrainAudit.inspect(level, (audit, sample) -> output.meshes.forEach((pass, mesh) -> {
            var data = mesh.getVertexData().getDirectBuffer().asReadOnlyBuffer().order(ByteOrder.nativeOrder());
            var tags = ((SceneTelemetry.TaggedMesh) mesh).luciora$faceTags();
            if (tags.length % 2 != 0 || tags.length / 2 * 80 != data.remaining()) {
                throw new IllegalStateException("Incorrect side stream size");
            }
            var layer = ChunkSectionLayer.values()[DefaultTerrainRenderPasses.getPassIndex(pass)];
            for (int i = 0; i < tags.length / 2; i++) {
                face(level, audit, sample, layer, data, 80 * i, tags[2 * i], tags[2 * i + 1]);
            }
        }));
    }

    private static void face(LevelSlice level, TerrainAudit audit, int sample, ChunkSectionLayer layer,
                             ByteBuffer data, int offset, long tag, long tint) {
        Vector3f a = vertex(data, offset);
        Vector3f b = vertex(data, offset + 20);
        Vector3f c = vertex(data, offset + 40);
        Vector3f d = vertex(data, offset + 60);
        var center = new Vector3f(a).add(b).add(c).add(d).mul(0.25F);
        var normal = new Vector3f(c).sub(a).cross(new Vector3f(d).sub(b)).normalize();
        // Move just inside the face so shared integer planes resolve to their emitting block.
        center.fma(-0.0001F, normal);
        var pos = BlockPos.containing(center.x, center.y + 128, center.z);
        if (pos.getX() < 0 || pos.getX() > 5 || pos.getZ() < 0 || pos.getZ() > 8 || pos.getY() < 140 || pos.getY() > 143) {
            return;
        }
        int plane = -1;
        for (int axis = 0; axis < 3; axis++) {
            if (a.get(axis) == b.get(axis) && a.get(axis) == c.get(axis) && a.get(axis) == d.get(axis)) {
                plane = axis * 2 + (normal.get(axis) > 0 ? 1 : 0);
            }
        }
        int brightness = 0;
        var state = level.getBlockState(pos);
        boolean uniform = (tag & 0x40000) != 0;
        boolean white = state.is(Blocks.IRON_BLOCK) || state.is(Blocks.STAINED_GLASS.blue());
        boolean biome = state.is(Blocks.SHORT_GRASS) || state.is(Blocks.OAK_LEAVES)
                || !state.getFluidState().isEmpty() && layer == ChunkSectionLayer.TRANSLUCENT;
        if (uniform && (tint >>> 24) != 0 || white && (!uniform || tint != 0xFFFFFF)) {
            throw new IllegalStateException("Invalid uniform tint at " + pos + " " + Long.toHexString(tint));
        }
        for (int i = 0; i < 4; i++) {
            int rgb = data.getInt(offset + i * 20 + 8) & 0xFFFFFF;
            if (biome) {
                int packed = (int) (tint >>> (16 * i));
                int pure = uniform ? (int) tint : (packed & 31) << 3 | (packed & 0x7E0) << 5 | (packed & 0xF800) << 8;
                if (pure == 0 || pure == 0xFFFFFF) {
                    throw new IllegalStateException("Missing biome tint at " + pos);
                }
                for (int shift = 0; shift < 24; shift += 8) {
                    int tolerance = uniform ? 0 : shift == 8 ? 3 : 7;
                    if ((rgb >>> shift & 255) > (pure >>> shift & 255) + tolerance) {
                        throw new IllegalStateException("Tint darker than encoded color at " + pos);
                    }
                }
            }
            if (state.is(Blocks.IRON_BLOCK)) {
                int channel = rgb & 255;
                if (rgb != channel * 0x010101) {
                    throw new IllegalStateException("Unexpected iron tint " + rgb);
                }
                brightness |= channel << (i * 8);
            }
        }
        audit.check(level, sample, layer, pos, tag & ~0x40000L, plane, brightness);
    }

    private static Vector3f vertex(ByteBuffer data, int offset) {
        int hi = data.getInt(offset);
        int lo = data.getInt(offset + 4);
        return new Vector3f(axis(hi, lo), axis(hi >>> 10, lo >>> 10), axis(hi >>> 20, lo >>> 20));
    }

    private static float axis(int hi, int lo) {
        return (((hi & 1023) << 10) | (lo & 1023)) / 32768.0F - 8;
    }
}
