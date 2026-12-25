package dev.luciora.client.material;

import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.bridge.SceneFrameWriter.Atlases;
import dev.luciora.client.SceneResources;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.diagnostics.ExtractionProfile;
import dev.luciora.diagnostics.LucioraDiagnostics;

import java.io.IOException;
import java.util.IdentityHashMap;

import net.fabricmc.fabric.api.client.renderer.v1.mesh.QuadView;
import net.fabricmc.fabric.api.client.renderer.v1.sprite.SpriteFinder;
import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;
import net.minecraft.client.model.geom.builders.UVPair;
import net.minecraft.client.renderer.texture.SpriteLoader;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.renderer.texture.atlas.SpriteResourceLoader;
import net.minecraft.client.renderer.texture.atlas.SpriteSource;
import net.minecraft.client.resources.model.geometry.BakedQuad;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.ResourceManager;

/**
 * Publish the new sprite identities and the corresponding atlas handles together after all uploads.
 */
public final class PbrAtlases {
    private static volatile PbrAtlases current;
    private final IdentityHashMap<TextureAtlasSprite, Integer> flags = new IdentityHashMap<>();
    private final GpuTexture block;
    private final AtlasMaterialLut materials;
    private volatile Atlases descriptor;
    private final Object finder;
    private PbrTexture normal;
    private PbrTexture specular;

    private PbrAtlases(GpuTexture block, SpriteLoader.Preparations layout, ResourceManager resources) {
        this.block = block;
        var profile = ExtractionProfile.current();
        materials = profile.materialLut() ? new AtlasMaterialLut(layout.regions().values(), block.getWidth(0), block.getHeight(0)) : null;
        try {
            if (profile.pbrAtlases()) {
                boolean oldPbr = "oldpbr".equalsIgnoreCase(LucioraConfig.current().pbrFormat());
                var files = resources.listResources("textures", id -> id.getPath().endsWith(PbrMap.NORMAL.suffix) || id.getPath().endsWith(PbrMap.SPECULAR.suffix));
                for (var entry : files.entrySet()) {
                    Identifier file = entry.getKey();
                    PbrMap map = file.getPath().endsWith(PbrMap.NORMAL.suffix) ? PbrMap.NORMAL : PbrMap.SPECULAR;
                    Identifier id = SpriteSource.TEXTURE_ID_CONVERTER.fileToId(file);
                    TextureAtlasSprite base = layout.getSprite(baseId(id));
                    if (base == null) {
                        continue;
                    }
                    PbrSprite sprite;
                    try {
                        sprite = PbrSprite.load(entry.getValue(), map, oldPbr, base.contents().width(), base.contents().height(), block.getMipLevels());
                    } catch (IOException | RuntimeException invalid) {
                        LucioraDiagnostics.warn("Ignoring invalid PBR texture " + file, invalid);
                        continue;
                    }
                    if (map == PbrMap.NORMAL) {
                        if (normal == null) {
                            normal = new PbrTexture(map, block);
                        }
                        normal.add(base, sprite);
                    } else {
                        if (specular == null) {
                            specular = new PbrTexture(map, block);
                        }
                        specular.add(base, sprite);
                    }
                    flags.merge(base, map.flag, (a, b) -> a | b);
                }
            }
            finder = flags.isEmpty() ? null : FabricLoader.getInstance().isModLoaded("fabric-renderer-api-v1") ? layout.spriteFinder() : layout;
            descriptor = new Atlases(SceneResources.id(block), normal == null ? 0 : normal.id(), specular == null ? 0 : specular.id(), block.getWidth(0), block.getHeight(0), block.getMipLevels());
        } catch (RuntimeException | Error failure) {
            close();
            throw failure;
        }
    }

    private static Identifier baseId(Identifier id) {
        String path = id.getPath();
        return id.withPath(path.substring(0, path.length() - 2));
    }

    /**
     * Directory sources also enumerate companions. Keep them out of the ordinary color mip generator.
     */
    public static SpriteResourceLoader colors(SpriteResourceLoader original, ResourceManager resources) {
        return (id, resource) -> {
            String path = id.getPath();
            if ((path.endsWith("_n") || path.endsWith("_s")) && resources.getResource(SpriteSource.TEXTURE_ID_CONVERTER.idToFile(baseId(id))).isPresent()) {
                return null;
            }
            return original.loadSprite(id, resource);
        };
    }

    public static void upload(GpuTexture block, SpriteLoader.Preparations layout, ResourceManager resources) {
        current = new PbrAtlases(block, layout, resources);
    }

    static void reload(Minecraft client, MaterialTable table) {
        var atlas = current;
        if (atlas != null && atlas.materials != null) {
            atlas.descriptor = atlas.materials.bake(client, table, atlas.descriptor);
        }
    }

    public static GpuTexture blockTexture() {
        return current.block;
    }

    public static GpuTexture normalTexture() {
        return current.normal == null ? null : current.normal.texture();
    }

    public static GpuTexture specularTexture() {
        return current.specular == null ? null : current.specular.texture();
    }

    public static GpuTexture lutTexture() {
        return current == null || current.materials == null ? null : current.materials.texture();
    }

    public static Atlases descriptor() {
        return current.descriptor;
    }

    /**
     * Section workers only hold immutable lookup data from their generation.
     */
    public static PbrAtlases active() {
        PbrAtlases atlas = current;
        return atlas != null && atlas.finder != null ? atlas : null;
    }

    public int flags(TextureAtlasSprite sprite) {
        return flags.getOrDefault(sprite, 0);
    }

    public int flags(BakedQuad quad) {
        if (quad.materialInfo() != null && quad.materialInfo().sprite() != null) {
            return flags.getOrDefault(quad.materialInfo().sprite(), 0);
        }
        // Vanilla fluid quads carry UVs without MaterialInfo.
        float u = 0;
        float v = 0;
        for (int i = 0; i < 4; i++) {
            long uv = quad.packedUV(i);
            u += UVPair.unpackU(uv);
            v += UVPair.unpackV(uv);
        }
        if (finder instanceof SpriteLoader.Preparations) {
            for (var entry : flags.entrySet()) {
                var sprite = entry.getKey();
                if (u >= sprite.getU0() * 4 && u < sprite.getU1() * 4 && v >= sprite.getV0() * 4 && v < sprite.getV1() * 4) {
                    return entry.getValue();
                }
            }
            return 0;
        }
        return flags.getOrDefault(((SpriteFinder) finder).find(u * 0.25F, v * 0.25F), 0);
    }

    public int flags(QuadView quad) {
        return flags.getOrDefault(((SpriteFinder) finder).find(quad), 0);
    }

    public static void cycle() {
        PbrAtlases atlas = active();
        if (atlas != null) {
            if (atlas.normal != null) {
                atlas.normal.tick();
            }
            if (atlas.specular != null) {
                atlas.specular.tick();
            }
        }
    }

    public static void clear() {
        PbrAtlases old = current;
        current = null;
        if (old != null) {
            old.close();
        }
    }

    private void close() {
        if (materials != null) {
            materials.close();
        }
        if (normal != null) {
            normal.close();
        }
        if (specular != null) {
            specular.close();
        }
    }
}
