package dev.luciora.client.renderpearl;

import com.google.common.base.Suppliers;
import com.google.common.cache.Cache;
import com.google.common.cache.CacheBuilder;
import com.google.common.hash.Hashing;
import com.google.common.util.concurrent.UncheckedExecutionException;
import com.google.gson.Gson;
import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.blaze3d.pipeline.ShaderSource;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import dev.luciora.bridge.NativeEnvironment;
import dev.luciora.bridge.NativeShaderPack;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileSystemException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.HexFormat;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.concurrent.ExecutionException;
import java.util.function.Supplier;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;
import org.lwjgl.Version;
import org.lwjgl.system.MemoryStack;
import org.lwjgl.system.SharedLibrary;
import org.lwjgl.util.shaderc.Shaderc;
import org.lwjgl.util.spvc.Spvc;

final class ShaderProgramCache {
    record Artifact(LucioraPrograms.Program program, NativeShaderPack pack, LucioraPrograms.Program resident) {}
    private static final Gson JSON = new Gson();
    private static final Supplier<Map<String, String>> GLSL_LIBRARIES = Suppliers.memoize(() -> Map.of("shaderc.library", libraryDigest(Shaderc.getLibrary()), "spvc.library", libraryDigest(Spvc.getLibrary())));
    private final NativeEnvironment environment;
    private final Path directory;
    private final Cache<String, Artifact> compiled = CacheBuilder.newBuilder().maximumWeight(16L << 20).weigher((String key, Artifact value) -> Math.max(256, value.pack().size())).build();

    ShaderProgramCache(Path gameDirectory, NativeEnvironment environment) {
        this.environment = environment;
        directory = gameDirectory.resolve(".luciora/shader-cache/v4");
    }

    private static String libraryDigest(SharedLibrary library) {
        try {
            var file = Path.of(library.getPath()).toFile();
            return com.google.common.io.Files.asByteSource(file).hash(Hashing.sha256()).toString();
        } catch (IOException e) {
            throw new UncheckedIOException("Reading shader compiler " + library.getName(), e);
        }
    }

    Artifact resolve(RenderPipeline pipeline, ShaderSource source, String vertex, String fragment, boolean terrain) {
        var inputs = GlslInputs.preprocess(pipeline, source, vertex, fragment);
        String key = key(pipeline, vertex, fragment, inputs, terrain);
        try {
            return compiled.get(key, () -> loadOrCompile(key, inputs, pipeline, terrain));
        } catch (ExecutionException | UncheckedExecutionException failure) {
            if (failure.getCause() instanceof RuntimeException cause)
                throw cause;
            if (failure.getCause() instanceof IOException cause)
                throw new UncheckedIOException(cause);
            throw new IllegalStateException("Could not prepare GLSL " + key, failure.getCause());
        }
    }

    private String key(RenderPipeline pipeline, String vertex, String fragment, GlslInputs inputs, boolean terrain) {
        var digest = ShaderPackResources.sha256();
        var manifest = environment.manifest();
        var fields = new TreeMap<String, String>();
        fields.put("core/platform.hlsli", NativeShaderPack.platformHeader());
        fields.put("policy", ShaderPackResources.POLICY + ";spirv-il-v4-resident-terrain;shaderc-vulkan1.2-debug-performance-auto-bind;spvc-hlsl60");
        fields.put("residentTerrain", Boolean.toString(terrain));
        fields.put("points", Boolean.toString(pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS));
        if (pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS)
            fields.put("pointLayout", GlslTranslator.pointLayout(pipeline).toString());
        fields.put("toolchain", Long.toHexString(NativeShaderPack.TOOLCHAIN_IDENTITY));
        fields.put("library", manifest.library().sha256());
        manifest.worker().ifPresent(worker -> fields.put("worker", worker.sha256()));
        fields.put("dxc", manifest.compiler().sha256());
        fields.put("lwjgl", Version.getVersion());
        fields.putAll(GLSL_LIBRARIES.get());
        try (var stack = MemoryStack.stackPush()) {
            var a = stack.mallocInt(1);
            var b = stack.mallocInt(1);
            var c = stack.mallocInt(1);
            Shaderc.shaderc_get_spv_version(a, b);
            fields.put("shaderc.spv", a.get(0) + "." + b.get(0));
            Spvc.spvc_get_version(a, b, c);
            fields.put("spvc", a.get(0) + "." + b.get(0) + "." + c.get(0));
        }
        fields.put("vs.id", pipeline.getShaders().get(ShaderType.VERTEX).toString());
        fields.put("fs.id", pipeline.getShaders().get(ShaderType.FRAGMENT).toString());
        fields.put("vs.main", vertex);
        fields.put("fs.main", fragment);
        fields.put("engine.defines", "RENDERPEARL_DEPTH_IS_ZERO_TO_ONE");
        pipeline.getShaderDefines().flags().forEach(flag -> fields.put("flag." + flag, ""));
        pipeline.getShaderDefines().values().forEach((name, value) -> fields.put("define." + name, value));
        inputs.includes().forEach((id, hash) -> fields.put("include." + id, hash));
        for (var uniform : BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts()))
            if (uniform.type() == UniformType.TEXEL_BUFFER)
                fields.put("texel." + uniform.name(), uniform.gpuFormat().name());
        fields.forEach((name, value) -> { ShaderPackResources.field(digest, name); ShaderPackResources.field(digest, value); });
        return HexFormat.of().formatHex(digest.digest());
    }

    private Artifact loadOrCompile(String key, GlslInputs inputs, RenderPipeline pipeline, boolean terrain) throws IOException {
        Path target = directory.resolve(key + ".zip");
        if (Files.isRegularFile(target)) {
            try {
                return read(target, key);
            } catch (IOException | RuntimeException invalid) { /* Replace the archive after a successful compile. */
            }
        }
        var result = GlslTranslator.translate(inputs, pipeline, terrain);
        byte[] hints = JSON.toJson(result.hints()).getBytes(StandardCharsets.UTF_8);
        String shader = shaderId(key, hints);
        var pass = new LinkedHashMap<String, Object>();
        pass.put("lightMode", GlslTranslator.MODE);
        pass.put("source", "translated.hlsl");
        pass.put("spirv", Map.of("vertex", "ordinary.vs.spv", "pixel", "ordinary.fs.spv"));
        if (result.hints().pushBytes() > 0)
            pass.put("pushConstants", List.of("LcPush"));
        var sources = new LinkedHashMap<String, byte[]>();
        sources.put("translated.hlsl", result.ordinary().hlsl().getBytes(StandardCharsets.UTF_8));
        sources.put("ordinary.vs.spv", result.ordinary().vertex());
        sources.put("ordinary.fs.spv", result.ordinary().fragment());
        var passes = new ArrayList<Map<String, Object>>();
        passes.add(pass);
        var compat = new LinkedHashMap<>(pass);
        compat.put("lightMode", GlslTranslator.COMPAT_MODE);
        passes.add(compat);
        if (result.hints().resident()) {
            sources.put("resident.hlsl", result.resident().hlsl().getBytes(StandardCharsets.UTF_8));
            sources.put("resident.vs.spv", result.resident().vertex());
            sources.put("resident.fs.spv", result.resident().fragment());
            passes.add(Map.of("lightMode", GlslTranslator.COMPAT_MODE, "keywordMask", GlslTranslator.RESIDENT_MASK, "source", "resident.hlsl",
                              "spirv", Map.of("vertex", "resident.vs.spv", "pixel", "resident.fs.spv")));
        }
        var linear = addLinearPass(compat, result.linear(), sources, "linear", GlslTranslator.LINEAR_WORLD_MASK);
        passes.add(linear);
        var viewModel = new LinkedHashMap<>(linear);
        viewModel.put("lightMode", GlslTranslator.MODE);
        passes.add(viewModel);
        if (result.linearResident() != null)
            passes.add(addLinearPass(compat, result.linearResident(), sources, "linearResident",
                                     GlslTranslator.LINEAR_WORLD_MASK | GlslTranslator.RESIDENT_MASK));
        var descriptor = JSON.toJson(Map.of("id", shader, "tags", Map.of("luciora:draw_bases", "d3d12"), "passes", passes));
        Files.createDirectories(directory);
        var work = Files.createTempDirectory(directory, ".glsl-");
        var packed = work.resolve("program.lcsp");
        var archive = work.resolve("program.zip");
        try {
            var pack = environment.compileShaderPack(descriptor, sources, List.of(), packed);
            var artifact = artifact(result.hints(), shader, pack);
            try (var zip = new ZipOutputStream(Files.newOutputStream(archive))) {
                zip.putNextEntry(new ZipEntry("program.lcsp"));
                Files.copy(packed, zip);
                zip.closeEntry();
                zip.putNextEntry(new ZipEntry("interface.json"));
                zip.write(hints);
                zip.closeEntry();
            }
            try {
                Files.move(archive, target, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            } catch (FileSystemException race) {
                if (!Files.isRegularFile(target))
                    throw race;
                return read(target, key);
            }
            return artifact;
        } finally {
            Files.deleteIfExists(archive);
            Files.deleteIfExists(packed);
            Files.deleteIfExists(work);
        }
    }

    private static Map<String, Object> addLinearPass(Map<String, Object> base, GlslTranslator.Sources program, Map<String, byte[]> sources,
                                                     String name, long mask) {
        var pass = new LinkedHashMap<>(base);
        pass.put("keywordMask", mask);
        pass.put("source", name + ".hlsl");
        pass.put("spirv", Map.of("vertex", name + ".vs.spv", "pixel", name + ".fs.spv"));
        sources.put(name + ".hlsl", program.hlsl().getBytes(StandardCharsets.UTF_8));
        sources.put(name + ".vs.spv", program.vertex());
        sources.put(name + ".fs.spv", program.fragment());
        return pass;
    }
    private Artifact artifact(GlslTranslator.Interface hints, String shader, NativeShaderPack pack) {
        var immediate = hints.program(shader, pack, environment.backend(), GlslTranslator.MODE, 0);
        var compatible = hints.program(shader, pack, environment.backend(), GlslTranslator.COMPAT_MODE, 0);
        if (!immediate.inputs().equals(compatible.inputs()) || !immediate.resources().equals(compatible.resources()) ||
            immediate.pushBytes() != compatible.pushBytes())
            throw new IllegalArgumentException("Incompatible ordinary world GLSL pass");
        return new Artifact(immediate, pack, hints.resident() ? hints.program(shader, pack, environment.backend(), GlslTranslator.COMPAT_MODE, GlslTranslator.RESIDENT_MASK) : null);
    }

    private static String shaderId(String key, byte[] hints) {
        return "luciora:glsl/" + key + "/" + HexFormat.of().formatHex(ShaderPackResources.sha256().digest(hints));
    }

    private Artifact read(Path target, String key) throws IOException {
        try (var zip = new ZipFile(target.toFile())) {
            var binary = zip.getEntry("program.lcsp");
            var metadata = zip.getEntry("interface.json");
            if (zip.size() != 2 || binary == null || binary.getSize() > NativeShaderPack.MAX_SIZE ||
                metadata == null || metadata.getSize() <= 0 || metadata.getSize() > 1 << 20)
                throw new IOException("Invalid cached GLSL artifact");
            try (var input = zip.getInputStream(binary); var sidecar = zip.getInputStream(metadata)) {
                var pack = NativeShaderPack.readSrp(input);
                byte[] hints = sidecar.readNBytes((int)metadata.getSize());
                if (hints.length != metadata.getSize() || sidecar.read() != -1)
                    throw new IOException("Invalid GLSL metadata size");
                var crc = new CRC32();
                crc.update(hints);
                if (crc.getValue() != metadata.getCrc())
                    throw new IOException("Invalid GLSL metadata checksum");
                var metadataValue = JSON.fromJson(new String(hints, StandardCharsets.UTF_8), GlslTranslator.Interface.class);
                return artifact(metadataValue, shaderId(key, hints), pack);
            }
        }
    }
}
