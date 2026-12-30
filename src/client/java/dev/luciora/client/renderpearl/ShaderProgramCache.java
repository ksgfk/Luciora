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
import dev.luciora.client.renderpearl.spirv.SpirvPipelineTransformer;
import dev.luciora.client.rhi.NativeEnvironment;
import dev.luciora.client.rhi.NativeProgram;

import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileSystemException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HexFormat;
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

final class ShaderProgramCache {
    private enum CanvasVariant {
        ORDINARY,
        LINEAR,
        CRUMBLING_OVERLAY
    }

    record Artifact(LucioraPrograms.Program program, NativeProgram pack, LucioraPrograms.Program companion) {
    }

    private static final Gson JSON = new Gson();
    private static final Supplier<Map<String, String>> GLSL_LIBRARIES = Suppliers.memoize(() -> Map.of("shaderc.library", libraryDigest(Shaderc.getLibrary())));
    private final NativeEnvironment environment;
    private final Path directory;
    private final Cache<String, Artifact> compiled = CacheBuilder.newBuilder().maximumWeight(16L << 20).weigher((String key, Artifact value) -> Math.max(256, value.pack().size())).build();

    ShaderProgramCache(Path gameDirectory, NativeEnvironment environment) {
        this.environment = environment;
        directory = gameDirectory.resolve(".luciora/shader-cache/v8");
    }

    private static String libraryDigest(SharedLibrary library) {
        try {
            var file = Path.of(library.getPath()).toFile();
            return com.google.common.io.Files.asByteSource(file).hash(Hashing.sha256()).toString();
        } catch (IOException e) {
            throw new UncheckedIOException("Reading shader compiler " + library.getName(), e);
        }
    }

    Artifact resolve(RenderPipeline pipeline, ShaderSource source, String vertex, String fragment, boolean trusted, boolean zeroBase) {
        var inputs = GlslInputs.preprocess(pipeline, source, vertex, fragment);
        String key = key(pipeline, vertex, fragment, inputs, trusted, zeroBase);
        try {
            return compiled.get(key, () -> loadOrCompile(key, inputs, pipeline, trusted, zeroBase));
        } catch (ExecutionException | UncheckedExecutionException failure) {
            if (failure.getCause() instanceof RuntimeException cause)
                throw cause;
            if (failure.getCause() instanceof IOException cause)
                throw new UncheckedIOException(cause);
            throw new IllegalStateException("Could not prepare GLSL " + key, failure.getCause());
        }
    }

    Supplier<Artifact> canvas(RenderPipeline pipeline, ShaderSource source, String vertex, String fragment, boolean trusted, boolean zeroBase) {
        return canvas(pipeline, source, vertex, fragment, trusted, zeroBase, false);
    }

    Supplier<Artifact> canvas(RenderPipeline pipeline, ShaderSource source, String vertex, String fragment, boolean trusted, boolean zeroBase, boolean crumblingOverlay) {
        var inputs = GlslInputs.preprocess(pipeline, source, vertex, fragment);
        String prefix = crumblingOverlay ? "crumbling1-" : "linear1-";
        String key = prefix + key(pipeline, vertex, fragment, inputs, trusted, zeroBase);
        return () -> {
            try {
                return compiled.get(key, () -> loadOrCompile(key, inputs, pipeline, trusted, zeroBase));
            } catch (ExecutionException failure) {
                throw new IllegalArgumentException("Cannot derive canvas program", failure.getCause());
            }
        };
    }

    private String key(RenderPipeline pipeline, String vertex, String fragment, GlslInputs inputs, boolean trusted, boolean zeroBase) {
        var digest = sha256();
        var runtime = environment.manifest().runtime();
        var fields = new TreeMap<String, String>();
        fields.put("policy", "spirv-il-v12;shaderc-vulkan1.2-debug-performance-auto-bind;luisa-sm65");
        fields.put("backend", environment.backend().propertyValue());
        fields.put("luisa", runtime.dependencies().luisaCommit());
        runtime.companions().forEach(file -> fields.put(file.path(), file.sha256()));
        fields.put("instances", String.valueOf(InstanceShader.mode(pipeline)));
        fields.put("zeroBase", Boolean.toString(zeroBase));
        fields.put("trustedPipeline", Boolean.toString(trusted));
        fields.put("points", Boolean.toString(pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS));
        if (pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS)
            fields.put("pointLayout", GlslTranslator.pointLayout(pipeline).toString());
        fields.put("toolchain", Long.toHexString(environment.shaderToolchain()));
        fields.put("library", runtime.library().sha256());
        fields.put("lwjgl", Version.getVersion());
        fields.putAll(GLSL_LIBRARIES.get());
        try (var stack = MemoryStack.stackPush()) {
            var a = stack.mallocInt(1);
            var b = stack.mallocInt(1);
            Shaderc.shaderc_get_spv_version(a, b);
            fields.put("shaderc.spv", a.get(0) + "." + b.get(0));
        }
        fields.put("builtin", Boolean.toString(pipeline.getLocation().getNamespace().equals("minecraft")));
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
        fields.forEach((name, value) -> {
            field(digest, name);
            field(digest, value);
        });
        return HexFormat.of().formatHex(digest.digest());
    }

    private Artifact loadOrCompile(String key, GlslInputs inputs, RenderPipeline pipeline, boolean trusted, boolean zeroBase) throws IOException {
        Path target = directory.resolve(key + ".zip");
        if (Files.isRegularFile(target)) {
            try {
                return read(target, key);
            } catch (IOException | RuntimeException invalid) { /* Replace the archive after a successful compile. */
            }
        }
        var result = GlslTranslator.translate(inputs, pipeline, trusted, zeroBase);
        byte[] hints = JSON.toJson(result.hints()).getBytes(StandardCharsets.UTF_8);
        String shader = shaderId(key, hints);
        CanvasVariant variant = key.startsWith("crumbling1-")
            ? CanvasVariant.CRUMBLING_OVERLAY
            : key.startsWith("linear1-")
                ? CanvasVariant.LINEAR
                : CanvasVariant.ORDINARY;
        var ordinary = stages(result.ordinary(), variant);
        var pairs = result.companion() == null ? List.of(ordinary) : List.of(ordinary, stages(result.companion(), variant));
        var pack = environment.compileProgram(shader, pairs);
        Files.createDirectories(directory);
        var archive = Files.createTempFile(directory, ".glsl-", ".zip");
        try {
            var artifact = artifact(result.hints(), shader, pack);
            try (var zip = new ZipOutputStream(Files.newOutputStream(archive))) {
                zip.putNextEntry(new ZipEntry("program.lcp"));
                zip.write(pack.bytes());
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
        }
    }

    private NativeProgram.Stages stages(SpirvPipelineTransformer.Program program, CanvasVariant variant) {
        boolean dx = environment.backend() == NativeEnvironment.Backend.D3D12;
        byte[] vertex = dx ? program.vertex().d3d() : program.vertex().vulkan();
        byte[] pixel = dx ? program.fragment().d3d() : program.fragment().vulkan();
        if (variant != CanvasVariant.ORDINARY) {
            if (program.pixelLocalFragment() != null) {
                throw new IllegalArgumentException("Pixel local subpass");
            }
            byte[] derived = variant == CanvasVariant.CRUMBLING_OVERLAY
                ? SpirvPipelineTransformer.crumblingOverlay(pixel)
                : SpirvPipelineTransformer.canvas(pixel);
            return new NativeProgram.Stages(vertex, derived, null);
        }
        return new NativeProgram.Stages(vertex, pixel, dx ? null : program.pixelLocalFragment());
    }

    private Artifact artifact(GlslTranslator.Interface hints, String shader, NativeProgram pack) {
        var immediate = hints.program(shader, pack, environment.backend(), GlslTranslator.MODE, 0);
        var compatible = hints.program(shader, pack, environment.backend(), GlslTranslator.COMPAT_MODE, 0);
        if (!immediate.inputs().equals(compatible.inputs()) || !immediate.resources().equals(compatible.resources()) || immediate.pushBytes() != compatible.pushBytes())
            throw new IllegalArgumentException("Incompatible ordinary world GLSL pass");
        return new Artifact(immediate, pack, hints.instanced() ? hints.program(shader, pack, environment.backend(), GlslTranslator.COMPAT_MODE, GlslTranslator.INSTANCED_MASK) : null);
    }

    private static String shaderId(String key, byte[] hints) {
        return "luciora:glsl/" + key + "/" + HexFormat.of().formatHex(sha256().digest(hints));
    }

    private static MessageDigest sha256() {
        try {
            return MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException impossible) {
            throw new AssertionError(impossible);
        }
    }

    private static void field(MessageDigest digest, String text) {
        byte[] data = text.getBytes(StandardCharsets.UTF_8);
        digest.update(ByteBuffer.allocate(4).putInt(data.length).array());
        digest.update(data);
    }

    private Artifact read(Path target, String key) throws IOException {
        try (var zip = new ZipFile(target.toFile())) {
            var binary = zip.getEntry("program.lcp");
            var metadata = zip.getEntry("interface.json");
            if (zip.size() != 2 || binary == null || binary.getSize() > NativeProgram.MAX_SIZE || metadata == null || metadata.getSize() <= 0 || metadata.getSize() > 1 << 20)
                throw new IOException("Invalid cached GLSL artifact");
            try (var input = zip.getInputStream(binary); var sidecar = zip.getInputStream(metadata)) {
                var pack = NativeProgram.read(input);
                byte[] hints = sidecar.readNBytes((int) metadata.getSize());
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
