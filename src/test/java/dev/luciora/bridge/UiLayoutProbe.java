package dev.luciora.bridge;

import dev.luciora.bridge.UiLayouts.UiFrame;

import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;

public final class UiLayoutProbe {
    private UiLayoutProbe() {}

    public record Batch(int x, int y, int width, int height, int firstQuad, int quadCount) {}
    public record Vertex(float x, float y, int color) {}

    public static Batch batch(UiFrame ui, int index) {
        var data = ui.batches().asSlice(index * 40L, 40);
        return new Batch(data.get(JAVA_INT, 8), data.get(JAVA_INT, 12), data.get(JAVA_INT, 16), data.get(JAVA_INT, 20),
                data.get(JAVA_INT, 24), data.get(JAVA_INT, 28));
    }

    public static Vertex vertex(UiFrame ui, int index) {
        var data = ui.vertices().asSlice(index * 24L, 24);
        return new Vertex(data.get(JAVA_FLOAT, 0), data.get(JAVA_FLOAT, 4), data.get(JAVA_INT, 16));
    }
}
