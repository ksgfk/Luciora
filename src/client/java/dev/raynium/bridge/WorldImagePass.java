package dev.raynium.bridge;

import java.util.List;
import java.util.HashSet;
import java.util.Map;

/** Named textures belong to one execution of the world pipeline. Unbound output names create temporary images. */
public record WorldImagePass(int event, String shader, String lightMode, String variant, long keywordMask, String output,
                             Map<String, String> textures, List<Constants> constants, Dispatch dispatch) implements WorldPass {
    public static final String MAIN_COLOR = "raynium:color/0";
    public static final String MAIN_DEPTH = "raynium:depth";

    public record Constants(String binding, byte[] bytes) {
        public Constants {
            name(binding);
            if (bytes.length == 0 || bytes.length > 65536) throw new IllegalArgumentException("Invalid world constant block size");
            bytes = bytes.clone();
        }
        @Override public byte[] bytes() { return bytes.clone(); }
    }

    public record Dispatch(String outputBinding, int groupsX, int groupsY, int groupsZ) {
        public Dispatch {
            name(outputBinding);
            if (groupsX <= 0 || groupsY <= 0 || groupsZ <= 0 || Math.max(groupsX, Math.max(groupsY, groupsZ)) > 65535)
                throw new IllegalArgumentException("Invalid compute group counts");
        }
    }

    public WorldImagePass {
        WorldDrawPass.requireId(shader);
        WorldDrawPass.requireId(lightMode);
        WorldDrawPass.requireId(output);
        if (MAIN_DEPTH.equals(output)) throw new IllegalArgumentException("An image pass requires a color output");
        name(variant);
        textures = Map.copyOf(textures);
        constants = List.copyOf(constants);
        textures.forEach((binding, texture) -> {
            name(binding);
            WorldDrawPass.requireId(texture);
            if (texture.equals(output)) throw new IllegalArgumentException("Input and output refer to the same world texture");
        });
        var names = new HashSet<>(textures.keySet());
        for (var block : constants) if (!names.add(block.binding())) throw new IllegalArgumentException("Duplicate binding " + block.binding());
        if (dispatch != null && names.contains(dispatch.outputBinding())) throw new IllegalArgumentException("Compute output is also bound as an input");
    }

    private static void name(String value) {
        if (value.isEmpty() || value.indexOf('\0') >= 0) throw new IllegalArgumentException("Invalid shader name");
    }
}
