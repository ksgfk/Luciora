package dev.luciora.client.material;

import java.io.IOException;
import java.util.Arrays;
import java.util.List;
import java.util.Optional;

import com.mojang.blaze3d.platform.NativeImage;
import net.minecraft.client.resources.metadata.animation.AnimationFrame;
import net.minecraft.client.resources.metadata.animation.AnimationMetadataSection;
import net.minecraft.client.resources.metadata.animation.FrameSize;
import net.minecraft.server.packs.resources.Resource;

/** One companion owns its entire schedule. Only animated companions survive the initial upload. */
final class PbrSprite {
    private record Frame(int time, int[][] levels) {
    }

    private final Frame[] frames;
    private final PbrMap map;
    private final int[][] blend;
    private int index;
    private int elapsed;

    static PbrSprite load(Resource resource, PbrMap map, boolean oldPbr, int width, int height, int levels) throws IOException {
        var animation = resource.metadata().getSection(AnimationMetadataSection.TYPE);
        try (var image = NativeImage.read(resource.open())) {
            return new PbrSprite(map, oldPbr, image.getPixelsABGR(), image.getWidth(), image.getHeight(),
                    animation, width, height, levels);
        }
    }

    PbrSprite(PbrMap map, boolean oldPbr, int[] sheet, int sheetWidth, int sheetHeight,
              Optional<AnimationMetadataSection> animation, int width, int height, int levels) {
        this.map = map;
        FrameSize size = animation.map(a -> a.calculateFrameSize(sheetWidth, sheetHeight))
                .orElseGet(() -> new FrameSize(sheetWidth, sheetHeight));
        int w = size.width();
        int h = size.height();
        if (w <= 0 || h <= 0 || sheetWidth % w != 0 || sheetHeight % h != 0) {
            throw new IllegalArgumentException("Invalid companion frame dimensions " + size);
        }
        int columns = sheetWidth / w;
        int count = columns * (sheetHeight / h);
        int defaultTime = animation.map(AnimationMetadataSection::defaultFrameTime).orElse(1);
        List<AnimationFrame> sequence = animation.flatMap(AnimationMetadataSection::frames).orElse(List.of());
        frames = new Frame[sequence.isEmpty() ? count : sequence.size()];
        int[][][] decoded = new int[count][][];
        for (int i = 0; i < frames.length; i++) {
            int tile = sequence.isEmpty() ? i : sequence.get(i).index();
            int time = sequence.isEmpty() ? defaultTime : sequence.get(i).timeOr(defaultTime);
            if (tile < 0 || tile >= count || time < 1) {
                throw new IllegalArgumentException("Invalid companion frame " + tile + " of " + count + " duration " + time);
            }
            if (decoded[tile] == null) {
                int start = tile / columns * h * sheetWidth + tile % columns * w;
                int[] pixels = new int[w * h];
                for (int y = 0; y < h; y++) {
                    for (int x = 0; x < w; x++) {
                        pixels[y * w + x] = map.transcode(sheet[start + y * sheetWidth + x], oldPbr);
                    }
                }
                decoded[tile] = map.mipmaps(map.resize(pixels, w, h, width, height), width, height, levels);
            }
            frames[i] = new Frame(time, decoded[tile]);
        }
        blend = animated() && animation.orElseThrow().interpolatedFrames()
                ? Arrays.stream(frames[0].levels).map(pixels -> new int[pixels.length]).toArray(int[][]::new) : null;
    }

    boolean animated() {
        return frames.length > 1;
    }

    int[][] first() {
        return frames[0].levels;
    }

    /** Return null when the GPU already holds this frame. */
    int[][] tick() {
        if (!animated()) {
            return null;
        }
        Frame current = frames[index];
        int next = (index + 1) % frames.length;
        int[][] target = frames[next].levels;
        if (++elapsed == current.time) {
            elapsed = 0;
            index = next;
            return current.levels == target ? null : target;
        }
        if (blend == null || current.levels == target) {
            return null;
        }
        double fraction = (double) elapsed / current.time;
        for (int level = 0; level < blend.length; level++) {
            map.interpolate(current.levels[level], target[level], fraction, blend[level]);
        }
        return blend;
    }
}
