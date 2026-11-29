package dev.raynium.worldprobe;

import static dev.raynium.worldprobe.WorldIntegrationProbe.require;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Objects;
import java.util.concurrent.CompletableFuture;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;
import net.minecraft.client.Minecraft;

final class WorldResourceOverrides {
    private static final String PACK = "raynium-world-overrides.zip";
    private static final String TERRAIN = "assets/minecraft/shaders/core/terrain.vsh";
    private static final String POSITION = "gl_Position = ProjMat * ModelViewMat * vec4(pos, 1.0);";

    static CompletableFuture<Void> enable(Minecraft client) throws IOException {
        var directory = client.gameDirectory.toPath().resolve("resourcepacks");
        Files.createDirectories(directory);
        try (var zip = new ZipOutputStream(Files.newOutputStream(directory.resolve(PACK)));
             var terrain = Objects.requireNonNull(WorldResourceOverrides.class.getResourceAsStream("/" + TERRAIN))) {
            var source = new String(terrain.readAllBytes(), StandardCharsets.UTF_8);
            require(source.contains(POSITION), "terrain override found the Minecraft vertex transform");
            put(zip, "pack.mcmeta", """
                {"pack":{"description":"World shader overrides","min_format":[97,1],"max_format":[97,1]}}
                """);
            put(zip, TERRAIN, source.replace(POSITION, POSITION + """

                #ifdef MULTIDRAW_TERRAIN
                    gl_Position.x += float(gl_VertexIndex & 1) * 0.000001;
                #endif
                """));
            put(zip, "assets/minecraft/shaders/core/oit_composite.fsh", """
                #version 450
                layout(location = 0) out vec4 color;
                void main() {
                    color = vec4(1, 0, 1, 1);
                    gl_FragDepth = 1.0;
                }
                """);
        }
        var repository = client.getResourcePackRepository();
        repository.reload();
        require(repository.addPack("file/" + PACK), "selected the world shader override ZIP");
        return client.reloadResourcePacks();
    }

    private static void put(ZipOutputStream zip, String name, String source) throws IOException {
        zip.putNextEntry(new ZipEntry(name));
        zip.write(source.getBytes(StandardCharsets.UTF_8));
        zip.closeEntry();
    }
}
