package dev.luciora.client.material;

import dev.luciora.client.config.LucioraConfig;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.bridge.SceneFrameWriter.Atlases;
import dev.luciora.client.SceneResources;
import dev.luciora.client.mixin.world.MultiPartModelAccessor;
import dev.luciora.client.mixin.world.WeightedVariantsAccessor;
import net.minecraft.client.renderer.block.dispatch.BlockStateModel;
import dev.luciora.diagnostics.LucioraDiagnostics;
import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.block.dispatch.BlockStateModelPart;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.core.Direction;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.util.RandomSource;
import net.minecraft.world.level.block.Block;
import org.lwjgl.system.MemoryUtil;

/** Integer texels cover whole sprite rectangles, including the atlas edge padding. */
final class AtlasMaterialLut implements AutoCloseable {
    private record Rect(int x, int y, int width, int height) {
    }

    static final class Choice {
        private int material;
        private int priority;
        private boolean shared;

        void add(int id, int rank) {
            shared |= priority != 0 && material != id;
            if (rank > priority || rank == priority && id < material) {
                material = id;
                priority = rank;
            }
        }

        int id() {
            return material;
        }
    }

    private final Map<TextureAtlasSprite, Rect> regions = new IdentityHashMap<>();
    private final int step;
    private GpuTexture texture;

    AtlasMaterialLut(Iterable<TextureAtlasSprite> sprites, int width, int height) {
        int grid = gcd(width, height);
        for (var sprite : sprites) {
            int x = sprite.getX();
            int y = sprite.getY();
            int padX = Math.round(sprite.getU0() * width) - x;
            int padY = Math.round(sprite.getV0() * height) - y;
            int w = sprite.contents().width();
            int h = sprite.contents().height();
            regions.put(sprite, new Rect(x, y, w + 2 * padX, h + 2 * padY));
            grid = gcd(gcd(gcd(grid, x), y), gcd(gcd(w, h), gcd(padX, padY)));
        }
        step = "gcd".equals(LucioraConfig.current().materialLut()) ? grid : 1;
    }

    static int gcd(int x, int y) {
        while (y != 0) {
            int next = x % y;
            x = y;
            y = next;
        }
        return x;
    }

    private static void collect(Map<TextureAtlasSprite, Choice> choices, List<BakedQuad> quads, int id, int rank) {
        for (var quad : quads) {
            if (quad.materialInfo() != null && quad.materialInfo().sprite() != null) {
                choices.computeIfAbsent(quad.materialInfo().sprite(), unused -> new Choice()).add(id, rank);
            }
        }
    }

    private static void allParts(BlockStateModel model, RandomSource random, List<BlockStateModelPart> parts) {
        if (model instanceof WeightedVariantsAccessor variants) {
            for (var variant : variants.luciora$models().unwrap()) {
                allParts(variant.value(), random, parts);
            }
        } else if (model instanceof MultiPartModelAccessor multi) {
            if (multi.luciora$models() == null) {
                // The vanilla multipart selector initializes its state-specific selection lazily.
                int start = parts.size();
                model.collectParts(random, parts);
                parts.subList(start, parts.size()).clear();
            }
            for (var selected : multi.luciora$models()) {
                allParts(selected, random, parts);
            }
        } else {
            model.collectParts(random, parts);
        }
    }

    private static Map<TextureAtlasSprite, Choice> resolve(Minecraft client, MaterialTable table) {
        Map<TextureAtlasSprite, Choice> choices = new IdentityHashMap<>();
        var models = client.getModelManager();
        var blocks = models.getBlockStateModelSet();
        var directions = Direction.values();
        var random = RandomSource.create(0);
        List<BlockStateModelPart> parts = new ArrayList<>();
        for (var state : Block.BLOCK_STATE_REGISTRY) {
            var model = blocks.get(state);
            if (model == blocks.missingModel()) {
                continue;
            }
            int rank = state == state.getBlock().defaultBlockState() ? 2 : 1;
            int id = table.forBlock(state);
            parts.clear();
            random.setSeed(0);
            allParts(model, random, parts);
            for (var part : parts) {
                collect(choices, part.getQuads(null), id, rank);
                for (var side : directions) {
                    collect(choices, part.getQuads(side), id, rank);
                }
            }
        }
        for (var fluid : BuiltInRegistries.FLUID) {
            var state = fluid.defaultFluidState();
            if (state.isEmpty()) {
                continue;
            }
            var model = models.getFluidStateModelSet().get(state);
            int id = table.forFluid(state);
            choices.computeIfAbsent(model.stillMaterial().sprite(), unused -> new Choice()).add(id, 3);
            choices.computeIfAbsent(model.flowingMaterial().sprite(), unused -> new Choice()).add(id, 3);
            if (model.overlayMaterial() != null) {
                choices.computeIfAbsent(model.overlayMaterial().sprite(), unused -> new Choice()).add(id, 3);
            }
        }
        return choices;
    }

    Atlases bake(Minecraft client, MaterialTable table, Atlases atlas) {
        var choices = resolve(client, table);
        int width = atlas.width() / step;
        int height = atlas.height() / step;
        int bytes = Math.multiplyExact(Math.multiplyExact(width, height), Short.BYTES);
        var data = MemoryUtil.memCalloc(bytes).order(ByteOrder.nativeOrder());
        int shared = 0;
        try {
            var pixels = data.asShortBuffer();
            for (var entry : regions.entrySet()) {
                var choice = choices.get(entry.getKey());
                if (choice == null) {
                    continue;
                }
                if (choice.shared) {
                    shared++;
                }
                Rect rect = entry.getValue();
                for (int y = rect.y / step; y < (rect.y + rect.height) / step; y++) {
                    for (int x = rect.x / step; x < (rect.x + rect.width) / step; x++) {
                        pixels.put(y * width + x, (short) choice.id());
                    }
                }
            }
            var device = RenderSystem.getDevice();
            var next = device.createTexture("Luciora AtlasMaterialLut", GpuTexture.USAGE_COPY_DST | GpuTexture.USAGE_TEXTURE_BINDING,
                    GpuFormat.R16_UINT, width, height, 1, 1);
            try {
                device.createCommandEncoder().writeToTexture(next, data, 0, 0, 0, 0, width, height);
            } catch (RuntimeException | Error failure) {
                next.close();
                throw failure;
            }
            close();
            texture = next;
        } finally {
            MemoryUtil.memFree(data);
        }
        LucioraDiagnostics.info("AtlasMaterialLut " + width + "x" + height + " step=" + step + " bytes=" + bytes + " shared=" + shared);
        return new Atlases(atlas.block(), atlas.normal(), atlas.specular(), atlas.width(), atlas.height(), atlas.mipLevels(),
                SceneResources.id(texture), width, height);
    }

    GpuTexture texture() {
        return texture;
    }

    @Override
    public void close() {
        if (texture != null) {
            texture.close();
            texture = null;
        }
    }
}
