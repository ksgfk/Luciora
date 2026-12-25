package dev.luciora.harness;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.textures.GpuTexture;
import dev.luciora.diagnostics.ExtractionProfile;

import java.nio.ByteBuffer;

import net.minecraft.client.Minecraft;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.data.AtlasIds;
import net.minecraft.resources.Identifier;

/**
 * Observe RenderPearl input before a backend can discard labels or consume the upload buffer.
 */
public final class PbrAudit {
    private static final int[] WATER_RED = {160, 144, 128, 112, 96, 128};
    private static PbrAudit normal;
    private static PbrAudit specular;
    private final GpuTexture texture;
    private final TextureAtlasSprite iron;
    private final TextureAtlasSprite other;
    private final int[] rows;
    private final int[] ironWrites;
    private final int[] otherWrites;
    private final boolean replaced;

    private PbrAudit(GpuTexture texture, boolean isNormal, PbrAudit previous) {
        this.texture = texture;
        replaced = previous != null;
        if (replaced && !previous.texture.isClosed()) {
            throw new IllegalStateException("Companion texture survived atlas reload");
        }
        var atlas = Minecraft.getInstance().getAtlasManager().getAtlasOrThrow(AtlasIds.BLOCKS);
        var block = atlas.getTexture().texture();
        if (texture.getFormat() != GpuFormat.RGBA8_UNORM || texture.getMipLevels() != block.getMipLevels() || texture.getWidth(0) != block.getWidth(0) || texture.getHeight(0) != block.getHeight(0)) {
            throw new IllegalStateException("Mismatched PBR atlas geometry");
        }
        iron = atlas.getSprite(Identifier.parse("minecraft:block/iron_block"));
        other = atlas.getSprite(Identifier.parse(isNormal ? "minecraft:block/water_still" : "minecraft:block/glowstone"));
        rows = new int[texture.getMipLevels()];
        ironWrites = new int[rows.length];
        otherWrites = new int[rows.length];
    }

    public static void created(GpuTexture texture, boolean isNormal) {
        if (isNormal) {
            normal = new PbrAudit(texture, true, normal);
        } else {
            specular = new PbrAudit(texture, false, specular);
        }
    }

    public static void write(GpuTexture texture, ByteBuffer data, int level, int x, int y, int w, int h) {
        if (normal != null && normal.texture == texture) {
            normal.observe(data, level, x, y, w, h);
        } else if (specular != null && specular.texture == texture) {
            specular.observe(data, level, x, y, w, h);
        }
    }

    private void observe(ByteBuffer data, int level, int x, int y, int w, int h) {
        if (w == texture.getWidth(level)) {
            if (x != 0 || y != rows[level]) {
                throw new IllegalStateException("Gap in PBR atlas fill");
            }
            rows[level] += h;
            pixel(data, 0, this == normal ? 0x8080FFFF : 0xD9000A00);
            return;
        }
        boolean metal = x == iron.getX() >> level && y == iron.getY() >> level;
        var sprite = metal ? iron : other;
        int padding = Math.round(sprite.getU0() * texture.getWidth(0)) - sprite.getX();
        if (x != sprite.getX() >> level || y != sprite.getY() >> level || w != (sprite.contents().width() + 2 * padding) >> level || h != (sprite.contents().height() + 2 * padding) >> level) {
            throw new IllegalStateException("Unexpected PBR sprite region at mip " + level);
        }
        int expected;
        if (metal) {
            ironWrites[level]++;
            expected = this == normal ? 0x8080E0FF : 0x2AFF8300;
        } else {
            int index = otherWrites[level]++;
            expected = this == normal ? WATER_RED[index % WATER_RED.length] << 24 | 0x80FFFF : 0xD9000AFF;
        }
        pixel(data, 0, expected);
        pixel(data, (h / 2 * w + w / 2) * 4, expected);
    }

    private static void pixel(ByteBuffer data, int offset, int expected) {
        for (int i = 0; i < 4; i++) {
            if (data.get(data.position() + offset + i) != (byte) (expected >>> (24 - 8 * i))) {
                throw new IllegalStateException("Unexpected PBR pixel, expected RGBA " + Integer.toHexString(expected));
            }
        }
    }

    static void verify() {
        boolean expectPbr = SceneProbe.PBR && ExtractionProfile.current().pbrAtlases();
        if (!expectPbr) {
            if (normal != null || specular != null) {
                throw new IllegalStateException("Allocated PBR texture when disabled by pack or ExtractionProfile");
            }
            return;
        }
        if (normal == null || specular == null || !normal.replaced || !specular.replaced) {
            throw new IllegalStateException("Missing companion upload or reload");
        }
        normal.verifyLevels();
        specular.verifyLevels();
    }

    private void verifyLevels() {
        for (int i = 0; i < rows.length; i++) {
            if (rows[i] != texture.getHeight(i) || ironWrites[i] != 1 || otherWrites[i] != otherWrites[0] || (this == normal ? otherWrites[i] <= WATER_RED.length : otherWrites[i] != 1)) {
                throw new IllegalStateException("Unexpected PBR upload counts at mip " + i);
            }
        }
    }
}
