package dev.luciora.harness;

import dev.luciora.diagnostics.ExtractionProfile;
import dev.luciora.diagnostics.SceneTelemetry;
import dev.luciora.diagnostics.SurfaceMaterial.Archetype;
import dev.luciora.diagnostics.SurfaceMaterial.Translucency;
import dev.luciora.diagnostics.SurfaceMaterial.Wind;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.RenderSectionRegion;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.core.BlockPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.level.BlockGetter;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;

/**
 * Worker-side reads are restricted to the lifetime of the compile result. Only scalar evidence leaves the worker.
 */
public final class TerrainAudit {
    private static final BlockPos TARGET = new BlockPos(0, 141, 3);
    private static volatile int phase;
    private static volatile int verified;
    private static volatile String failure;
    private int ironFaces;
    private int directions;
    private int leaves;
    private int grass;
    private int glow;
    private int slab;
    private int water;
    private int sides;
    private int glass;
    private boolean corner;

    private TerrainAudit() {
    }

    static void begin(int next) {
        phase = next;
    }

    private static boolean auditActive() {
        var profile = ExtractionProfile.current();
        return profile.materials() && profile.pureVoxelAo();
    }

    public static void inspect(RenderSectionRegion region, SectionCompiler.Results result) {
        if (!auditActive()) {
            return;
        }
        inspect(region, (audit, sample) -> result.renderedLayers.forEach((layer, mesh) -> {
            int faces = mesh.drawState().vertexCount() / 4;
            var data = mesh.vertexBuffer().asReadOnlyBuffer().slice().order(ByteOrder.nativeOrder());
            for (int i = 0; i < faces; i++) {
                audit.face(region, sample, layer, data, i * 32, faces * 32);
            }
        }));
    }

    interface Reader {
        void read(TerrainAudit audit, int sample);
    }

    static void inspect(BlockGetter region, Reader reader) {
        int sample = phase;
        if (sample != 1 && sample != 4 && sample != 5) {
            return;
        }
        // Edits can overlap a compile from the preceding phase. Match the worker's own region snapshot.
        var target = region.getBlockState(TARGET);
        if (sample == 1 && !target.is(Blocks.STONE) || sample == 4 && (!target.is(Blocks.STONE_SLAB) || target.getFluidState().isEmpty()) || sample == 5 && !target.is(Blocks.STAINED_GLASS.blue())) {
            return;
        }
        var audit = new TerrainAudit();
        try {
            reader.read(audit, sample);
            if (sample == 1 && (audit.ironFaces != 6 || audit.directions != 63 || audit.leaves == 0 || audit.grass == 0 || audit.glow == 0 || !audit.corner) || sample == 4 && (audit.slab == 0 || audit.water == 0 || audit.sides == 0) || sample == 5 && audit.glass == 0) {
                throw new IllegalStateException("Incomplete fixture iron=" + audit.ironFaces + " mask=" + audit.directions + " leaves=" + audit.leaves + " grass=" + audit.grass + " glow=" + audit.glow + " corner=" + audit.corner + " slab=" + audit.slab + " water=" + audit.water + " sides=" + audit.sides + " glass=" + audit.glass);
            }
            recordSample(sample);
        } catch (RuntimeException invalid) {
            failure = "Phase " + sample + " " + invalid;
        }
    }

    private static synchronized void recordSample(int sample) {
        verified |= 1 << sample;
    }

    private static int coordinate(int packed) {
        return Math.round(((packed & 255) - 7) / 15.0F);
    }

    private void face(RenderSectionRegion region, int sample, ChunkSectionLayer layer, ByteBuffer data, int p, int dictionary) {
        int packed = data.getInt(p);
        int x = coordinate(packed);
        int y = 128 + coordinate(packed >>> 8);
        int z = coordinate(packed >>> 16);
        if (x < 0 || x > 5 || z < 0 || z > 8 || y < 140 || y > 143) {
            return;
        }
        int quad = dictionary + data.getInt(p + 20) * 128;
        int plane = -1;
        for (int axis = 0; axis < 3; axis++) {
            int q = quad + axis * 4;
            float value = data.getFloat(q);
            if (value == data.getFloat(q + 32) && value == data.getFloat(q + 64) && value == data.getFloat(q + 96)) {
                plane = axis * 2 + (value == 0 ? 0 : 1);
            }
        }
        check(region, sample, layer, new BlockPos(x, y, z), data.getLong(p + 24), plane, data.getInt(p + 8));
    }

    void check(BlockGetter region, int sample, ChunkSectionLayer layer, BlockPos pos, long tag, int plane, int brightness) {
        var table = SceneTelemetry.materials();
        int header = (int) tag;
        int id = header & 0xFFFF;
        // Vanilla never sets the compact tint bit. Sodium validates and consumes it before this shared check.
        int flags = header >>> 16;
        int ao = (int) (tag >>> 32);
        if (id >= table.entries().size() || flags > 3) {
            throw new IllegalStateException("Invalid material or PBR flags " + header);
        }
        var material = table.entries().get(id);
        var state = region.getBlockState(pos);
        boolean fluid = sample == 4 && pos.equals(TARGET) && layer == ChunkSectionLayer.TRANSLUCENT;
        // Only the still surface has a companion. Vertical faces against glass use water_overlay.
        boolean surface = fluid && plane / 2 == 1;
        boolean expectPbr = SceneProbe.PBR && ExtractionProfile.current().pbrAtlases();
        int expectedFlags = !expectPbr ? 0 : state.is(Blocks.IRON_BLOCK) ? 3 : state.is(Blocks.GLOWSTONE) ? 2 : surface ? 1 : 0;
        if (flags != expectedFlags) {
            throw new IllegalStateException(pos + " " + state + " " + layer + " expected PBR " + expectedFlags + " received " + flags);
        }
        int expected = fluid ? table.fluid(BuiltInRegistries.FLUID.getId(state.getFluidState().getType())) : table.block(Block.getId(state));
        if (id == 0 || id != expected) {
            throw new IllegalStateException(pos + " " + state + " " + layer + " expected " + expected + " received " + id);
        }
        if (pos.equals(TARGET)) {
            if (fluid) {
                require(material.archetype() == Archetype.WATER && material.translucencyFamily() == Translucency.REFRACTIVE_FLUID && ao == -1, "water", id, ao);
                if (surface) {
                    water++;
                } else {
                    sides++;
                }
            } else if (sample == 4) {
                require(layer == ChunkSectionLayer.SOLID && material.archetype() == Archetype.STONE, "slab", id, ao);
                slab++;
            } else if (sample == 5) {
                require(layer == ChunkSectionLayer.TRANSLUCENT && material.archetype() == Archetype.GLASS && material.translucencyFamily() == Translucency.TRANSLUCENT_SURFACE, "glass", id, ao);
                glass++;
            } else {
                int min = 255;
                int max = 0;
                for (int i = 0; i < 4; i++) {
                    int channel = ao >>> (8 * i) & 255;
                    min = Math.min(min, channel);
                    max = Math.max(max, channel);
                }
                corner |= min > 0 && min < max && max == 255;
            }
        } else if (state.is(Blocks.IRON_BLOCK)) {
            require(material.archetype() == Archetype.METAL && material.metallic() > 0.9F && ao == -1, "iron", id, ao);
            ironFaces++;
            int channel = switch (plane) {
                case 0, 1 -> 153;
                case 2 -> 127;
                case 3 -> 255;
                case 4, 5 -> 204;
                default -> throw new IllegalStateException("Iron face is not axial");
            };
            require(brightness == channel * 0x01010101, "directional " + channel, id, brightness);
            directions |= 1 << plane;
        } else if (state.is(Blocks.OAK_LEAVES)) {
            require(material.archetype() == Archetype.FOLIAGE_LEAVES && material.windMode() == Wind.LEAVES && material.windStrength() > 0, "leaves", id, ao);
            leaves++;
        } else if (state.is(Blocks.SHORT_GRASS)) {
            require(material.archetype() == Archetype.FOLIAGE_CROSS && material.windMode() == Wind.CROSS_PLANT && material.upwardNormalWeight() > 0 && material.subsurface() > 0, "grass", id, ao);
            grass++;
        } else if (state.is(Blocks.GLOWSTONE)) {
            require(material.archetype() == Archetype.EMISSIVE && material.emission() > 0 && ao == -1, "glowstone", id, ao);
            glow++;
        }
    }

    private static void require(boolean valid, String fixture, int id, int packed) {
        if (!valid) {
            throw new IllegalStateException(fixture + " material=" + id + " packed=" + Integer.toHexString(packed));
        }
    }

    static void verify() {
        if (!auditActive()) {
            return;
        }
        if (failure != null || (phase == 1 || phase == 4 || phase == 5) && (verified & 1 << phase) == 0) {
            throw new IllegalStateException("Terrain audit phase=" + phase + " mask=" + verified + " failure=" + failure);
        }
    }
}
