package dev.luciora.client.pipeline;

import dev.luciora.bridge.NativeRenderer;
import dev.luciora.client.terrain.AtlasOptics;
import it.unimi.dsi.fastutil.objects.Reference2IntOpenHashMap;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.IdentityHashMap;
import net.minecraft.client.Minecraft;
import net.minecraft.client.model.geom.builders.UVPair;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.block.BlockStateModelSet;
import net.minecraft.client.renderer.block.dispatch.BlockStateModel;
import net.minecraft.client.renderer.block.dispatch.BlockStateModelPart;
import net.minecraft.client.renderer.block.dispatch.SingleVariant;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Direction;
import net.minecraft.util.RandomSource;
import net.minecraft.world.level.block.state.BlockState;

/** Face parameters shared by the submerged observer's return samples. */
final class ReflectionMaterials {
    private static final int FACE = NativeRenderer.WORLD_REFLECTION_FACE_WORDS;
    static final int WORDS = FACE * 6;
    private static final int LIMIT = 1 << 14;
    private static final int TINTED = 8;
    private final BlockStateModelSet models;
    private final IdentityHashMap<BlockStateModel, Material> single = new IdentityHashMap<>();
    private final IdentityHashMap<BlockStateModelPart, Material> variants = new IdentityHashMap<>();
    private final Reference2IntOpenHashMap<TextureAtlasSprite> colors = new Reference2IntOpenHashMap<>();
    private final RandomSource random = RandomSource.create(0);
    private final ArrayList<BlockStateModelPart> parts = new ArrayList<>();
    private final int[] corners = new int[4];
    private int[] table = new int[WORDS * 32];
    private int count;

    private record Material(int index, int tint) {}

    ReflectionMaterials(BlockStateModelSet models) {
        this.models = models;
    }

    int[] table() {
        return table;
    }

    int words() {
        return count * WORDS;
    }

    int sample(ClientLevel level, BlockState state, BlockPos pos) {
        var model = models.get(state);
        Material material = single.get(model);
        if (material == null) {
            random.setSeed(state.getSeed(pos));
            parts.clear();
            model.collectParts(random, parts);
            if (parts.size() == 1) {
                var part = parts.getFirst();
                material = variants.get(part);
                if (material == null) {
                    material = bake(part);
                    variants.put(part, material);
                }
            } else {
                material = new Material(~average(model.particleMaterial().sprite()), -1);
            }
            if (model instanceof SingleVariant) single.put(model, material);
        }
        if (material.index < 0)
            return 0x80000000 | state.getLightEmission() << 24 | ~material.index;
        int tint = -1;
        if (material.tint >= 0) {
            var source = Minecraft.getInstance().getBlockColors().getTintSource(state, material.tint);
            if (source != null) tint = source.colorInWorld(state, level, pos);
        }
        return pack(material.index, state.getLightEmission(), tint);
    }

    static int pack(int index, int emission, int tint) {
        int rgb = (tint >> 20 & 15) << 8 | (tint >> 12 & 15) << 4 | tint >> 4 & 15;
        return 0xc0000000 | emission << 26 | rgb << 14 | index;
    }

    private int average(TextureAtlasSprite sprite) {
        int color = colors.getOrDefault(sprite, -1);
        if (color == -1) {
            color = Math.max(0, AtlasOptics.reflectance(sprite));
            colors.put(sprite, color);
        }
        return color;
    }

    private Material bake(BlockStateModelPart part) {
        var fallback = part.particleMaterial().sprite();
        if (count == LIMIT) return new Material(~average(fallback), -1);
        if (words() == table.length) table = Arrays.copyOf(table, table.length * 2);
        int tint = -1;
        boolean textured = false;
        for (var direction : Direction.values()) {
            int offset = words() + direction.get3DDataValue() * FACE;
            var quads = part.getQuads(direction);
            if (quads.size() == 1) {
                var quad = quads.getFirst();
                int index = quad.materialInfo().tintIndex();
                if ((index < 0 || tint < 0 || index == tint) && encode(quad, direction, offset)) {
                    if (index >= 0) tint = index;
                    textured = true;
                    continue;
                }
            }
            table[offset] = table[offset + 1] = 0;
            table[offset + 2] = average(fallback);
        }
        return textured ? new Material(count++, tint) : new Material(~average(fallback), -1);
    }

    // A cell in the opacity mask represents a full cube. Only accept a
    // complete face with a one-to-one, axis-aligned mapping of its sprite.
    private boolean encode(BakedQuad quad, Direction side, int offset) {
        if (quad.direction() != side) return false;
        var sprite = quad.materialInfo().sprite();
        float du = sprite.getU1() - sprite.getU0(), dv = sprite.getV1() - sprite.getV0();
        if (!(du > 0 && dv > 0)) return false;
        int normal = side.getAxis() == Direction.Axis.Y ? 1 : side.getAxis() == Direction.Axis.X ? 0 : 2;
        int plane = side.getAxisDirection() == Direction.AxisDirection.POSITIVE ? 1 : 0;
        int mask = 0;
        for (int i = 0; i < 4; ++i) {
            var vertex = quad.position(i);
            if (endpoint(vertex.get(normal)) != plane) return false;
            int a = endpoint(normal == 0 ? vertex.z() : vertex.x());
            int b = endpoint(normal == 1 ? vertex.z() : vertex.y());
            long uv = quad.packedUV(i);
            int u = endpoint((UVPair.unpackU(uv) - sprite.getU0()) / du);
            int v = endpoint((UVPair.unpackV(uv) - sprite.getV0()) / dv);
            if ((a | b | u | v) < 0) return false;
            int corner = a | b << 1;
            mask |= 1 << corner;
            corners[corner] = u | v << 1;
        }
        if (mask != 15) return false;
        int transform = orientation(corners[0], corners[1], corners[2], corners[3]);
        if (transform < 0) return false;
        int w = sprite.contents().width(), h = sprite.contents().height();
        int x = Math.round(sprite.getU0() * Math.round(w / du));
        int y = Math.round(sprite.getV0() * Math.round(h / dv));
        if (x < 0 || y < 0 || x + w > 65535 || y + h > 65535) return false;
        table[offset] = x | y << 16;
        table[offset + 1] = w | h << 16;
        table[offset + 2] = transform | (quad.materialInfo().tintIndex() >= 0 ? TINTED : 0);
        return true;
    }

    private static int endpoint(float value) {
        if (Math.abs(value) < 1e-4f) return 0;
        return Math.abs(value - 1) < 1e-4f ? 1 : -1;
    }

    static int orientation(int origin, int x, int y, int xy) {
        int dx = origin ^ x;
        if ((dx != 1 && dx != 2) || (origin ^ xy) != 3 || (x ^ y) != 3) return -1;
        return origin << 1 | (dx == 2 ? 1 : 0);
    }
}
