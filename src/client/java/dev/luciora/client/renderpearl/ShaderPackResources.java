package dev.luciora.client.renderpearl;

import dev.luciora.client.rhi.NativeProgram;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.List;
import net.minecraft.server.packs.resources.ResourceManager;

/** Resource packs may supply precompiled programs for the active renderer. */
public final class ShaderPackResources {
    public List<NativeProgram> prepare(ResourceManager manager) throws IOException {
        var programs = new ArrayList<NativeProgram>();
        var files = manager.listResources("luciora/shaders", id -> id.getPath().endsWith(".lcp"));
        for (var resource : files.values()) {
            try (var input = resource.open()) {
                var program = NativeProgram.read(input);
                program.shaderIds();
                programs.add(program);
            }
        }
        return List.copyOf(programs);
    }

    static MessageDigest sha256() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException impossible) {
            throw new AssertionError(impossible);
        }
    }

    static void field(MessageDigest digest, String text) {
        byte[] data = text.getBytes(StandardCharsets.UTF_8);
        digest.update(ByteBuffer.allocate(4).putInt(data.length).array());
        digest.update(data);
    }
}
