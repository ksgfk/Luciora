package dev.luciora.client.renderpearl;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.pipeline.ShaderSource;
import dev.luciora.bridge.NativeShaderPack;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.ResourceManager;

public final class ShaderPackReloader {
    record Snapshot(List<NativeShaderPack> packs, Map<String, NativeShaderPack> shaders) {
        static Snapshot of(List<NativeShaderPack> packs) {
            var shaders = new HashMap<String, NativeShaderPack>();
            for (var pack : packs) {
                for (String id : pack.shaderIds()) {
                    if (shaders.putIfAbsent(id, pack) != null)
                        throw new IllegalArgumentException("Duplicate shader " + id);
                }
            }
            return new Snapshot(List.copyOf(packs), Map.copyOf(shaders));
        }
    }

    private ShaderPackReloader() {}

    public static void prepare(ShaderSource source, Set<Identifier> vanillaFiles, ResourceManager manager) {
        if (!(RenderSystem.getDevice() instanceof LucioraGpuDevice device))
            return;
        try {
            prepare(source, vanillaFiles, device.shaderPacks().prepare(manager));
        } catch (IOException error) {
            throw new UncheckedIOException("Cannot prepare Luciora shader resources", error);
        }
    }

    public static void prepare(ShaderSource source, Set<Identifier> vanillaFiles, List<NativeShaderPack> packs) {
        ShaderOrigins.attach(source, vanillaFiles, Snapshot.of(packs));
    }

    public static void publish(ShaderSource source, LucioraGpuDevice device) {
        device.publishShaderReload(ShaderOrigins.reload(source));
    }
}
