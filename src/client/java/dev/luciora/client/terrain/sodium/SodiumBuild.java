package dev.luciora.client.terrain.sodium;

import dev.luciora.client.material.MaterialTable;
import dev.luciora.client.material.PbrAtlases;
import dev.luciora.client.terrain.FaceBuckets;
import dev.luciora.client.terrain.TerrainMaterials;
import net.caffeinemc.mods.sodium.client.model.quad.properties.ModelQuadFacing;
import net.caffeinemc.mods.sodium.client.render.chunk.compile.buffers.ChunkModelBuilder;
import net.caffeinemc.mods.sodium.client.render.chunk.data.BuiltSectionMeshParts;
import net.caffeinemc.mods.sodium.client.render.chunk.translucent_sorting.bsp_tree.UpdatedQuadsList;
import net.caffeinemc.mods.sodium.client.render.chunk.vertex.format.ChunkVertexEncoder;
import net.caffeinemc.mods.sodium.client.world.LevelSlice;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.material.FluidState;

/** Lexically scoped to one meshing task, including cancellation, nested work and mesh appenders. */
public final class SodiumBuild {
    public static final ScopedValue<SodiumBuild> CURRENT = ScopedValue.newInstance();
    private final MaterialTable table = MaterialTable.current();
    private final PbrAtlases pbr = PbrAtlases.active();
    private final float[] bounds = FaceBuckets.emptyBounds();
    private final CompactTags[] streams = new CompactTags[7];
    private final LevelSlice level;
    private final BlockPos origin;
    private final float[] weighted = new float[4];
    private final float[] maximum = new float[4];
    private BlockState block;
    private FluidState fluid;
    private int ao;
    private long tag;

    public SodiumBuild(LevelSlice level, BlockPos origin) {
        this.level = level;
        this.origin = origin;
    }

    public void block(BlockState state) {
        block = state;
    }

    public void fluid(FluidState state) {
        fluid = state;
    }

    public void resetLight() {
        ao = -1;
    }

    public void smooth(float[] brightness) {
        ao = 0;
        for (int i = 0; i < 4; i++) {
            ao |= channel(brightness[i]) << (i * 8);
        }
    }

    public void irregular(int vertex, float component, float shade) {
        weighted[vertex] += component * component * shade;
        maximum[vertex] = Math.max(maximum[vertex], shade);
    }

    public void finishIrregular() {
        ao = 0;
        for (int i = 0; i < 4; i++) {
            ao |= channel((weighted[i] + maximum[i]) * 0.5F) << (i * 8);
            weighted[i] = 0;
            maximum[i] = 0;
        }
    }

    private static int channel(float value) {
        return Math.clamp(Math.round(value * 255), 0, 255);
    }

    public void model(TextureAtlasSprite sprite, boolean emissive) {
        tag = CompactTags.pack(table.forBlock(block), pbr == null ? 0 : pbr.flags(sprite), emissive ? -1 : ao);
    }

    public void liquid(TextureAtlasSprite sprite) {
        tag = CompactTags.pack(table.forFluid(fluid), pbr == null ? 0 : pbr.flags(sprite), -1);
    }

    public void direct(float x, float y, float z, BakedQuad quad, int brightness, boolean liquid) {
        BlockState state = block;
        if (state == null && fluid == null) {
            state = level.getBlockState(origin.getX() + Math.round(x), origin.getY() + Math.round(y), origin.getZ() + Math.round(z));
        }
        int material;
        int pure = -1;
        if (liquid || fluid != null) {
            material = table.forFluid(fluid != null ? fluid : state.getFluidState());
        } else {
            material = table.forBlock(state);
            Direction override = quad.materialInfo() == null ? null : quad.materialInfo().shadeDirectionOverride();
            if (state.getLightEmission() == 0) {
                pure = TerrainMaterials.unshade(brightness, level.cardinalLighting().byFace(override == null ? quad.direction() : override));
            }
        }
        tag = CompactTags.pack(material, pbr == null ? 0 : pbr.flags(quad), pure);
    }

    public long tag() {
        return tag;
    }

    public void push(CompactTags tags, ChunkVertexEncoder.Vertex[] vertices) {
        for (var v : vertices) {
            bounds[0] = Math.min(bounds[0], v.x);
            bounds[1] = Math.min(bounds[1], v.y);
            bounds[2] = Math.min(bounds[2], v.z);
            bounds[3] = Math.max(bounds[3], v.x);
            bounds[4] = Math.max(bounds[4], v.y);
            bounds[5] = Math.max(bounds[5], v.z);
        }
        tags.push(tag, vertices[0].color, vertices[1].color, vertices[2].color, vertices[3].color);
    }

    public void attach(ChunkModelBuilder builder, BuiltSectionMeshParts mesh, boolean mixed, UpdatedQuadsList updates) {
        if (mesh == null) {
            return;
        }
        for (var facing : ModelQuadFacing.VALUES) {
            var buffer = (CompactTags.Builder) builder.getVertexBuffer(facing);
            streams[facing.ordinal()] = buffer.luciora$tags();
        }
        var tags = CompactTags.merge(streams, mesh.getVertexSegments(), mixed, mesh.getVertexData().getLength() / 80, updates);
        ((TagHeap.Mesh) mesh).luciora$attach(tags, bounds);
    }
}
