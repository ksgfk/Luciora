package dev.luciora.client.renderpearl;

import com.google.gson.JsonParser;
import dev.luciora.client.rhi.NativeEnvironment;
import dev.luciora.client.rhi.NativeShaderPack;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HexFormat;
import java.util.List;
import java.util.Map;
import java.util.SortedMap;
import java.util.TreeMap;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import net.minecraft.resources.Identifier;
import net.minecraft.server.packs.resources.IoSupplier;
import net.minecraft.server.packs.resources.ResourceManager;

public final class ShaderPackResources {
    private static final String ROOT = "luciora/shaders/";
    static final String POLICY = "lcsp3;radray-layout2;packer2;hlsl2021;sm60;dxil+spirv-vulkan1.2;optimize1;debug0;allResourcesBound0;warnings-default";
    private static final Pattern COMMENTS = Pattern.compile("\"(?:\\\\.|[^\"\\\\])*\"|'(?:\\\\.|[^'\\\\])*'|/\\*[\\s\\S]*?\\*/|//[^\\n]*");
    private static final Pattern INCLUDE = Pattern.compile("(?m)^\\h*(?:#|%:)\\h*(include(?:_next)?|import)\\b([^\\n]*)");
    private static final Pattern PATH = Pattern.compile("(?:\"([^\"]+)\"|<([^>]+)>)");

    private final NativeEnvironment environment;
    private final Path cache;
    private final NativeShaderPack bundled;

    public ShaderPackResources(NativeEnvironment environment, Path gameDirectory) {
        this(environment, gameDirectory, null);
    }

    ShaderPackResources(NativeEnvironment environment, Path gameDirectory, NativeShaderPack bundled) {
        this.bundled = bundled;
        this.environment = environment;
        this.cache = gameDirectory.resolve(".luciora/shader-cache/v3");
    }

    public List<NativeShaderPack> prepare(ResourceManager manager) throws IOException {
        var files = new TreeMap<Identifier, IoSupplier<InputStream>>();
        manager.listResources("luciora/shaders", id -> true).forEach((id, resource) -> files.put(Identifier.fromNamespaceAndPath(id.getNamespace(), id.getPath().substring(ROOT.length())), resource::open));
        return prepare(files);
    }

    List<NativeShaderPack> prepare(Map<Identifier, IoSupplier<InputStream>> files) throws IOException {
        var packs = new ArrayList<NativeShaderPack>();
        for (var id : files.keySet().stream().sorted().toList()) {
            if (id.getPath().endsWith(".lcsp")) {
                try (var input = files.get(id).get()) {
                    packs.add(NativeShaderPack.readSrp(input, bundled));
                }
            } else if (id.getPath().endsWith(".shader.json")) {
                packs.add(compile(id, files));
            }
        }
        return List.copyOf(packs);
    }

    private NativeShaderPack compile(Identifier descriptorId, Map<Identifier, IoSupplier<InputStream>> files) throws IOException {
        String descriptor = read(files.get(descriptorId));
        var json = JsonParser.parseString(descriptor).getAsJsonObject();
        var pending = new ArrayDeque<Identifier>();
        var roots = new TreeMap<String, Identifier>();
        for (var pass : json.getAsJsonArray("passes")) {
            String path = pass.getAsJsonObject().get("source").getAsString();
            var id = Identifier.fromNamespaceAndPath(descriptorId.getNamespace(), path);
            roots.put(path, id);
            pending.add(id);
        }
        var sources = new TreeMap<Identifier, String>();
        var rewritten = new HashMap<Identifier, String>();
        while (!pending.isEmpty()) {
            var id = pending.removeFirst();
            if (sources.containsKey(id))
                continue;
            var file = files.get(id);
            if (file == null)
                file = systemHeader(id);
            if (file == null)
                throw new IOException("Missing HLSL root " + id + " for " + descriptorId);
            String source = read(file);
            sources.put(id, source);
            rewritten.put(id, rewriteIncludes(id, source, files, pending));
        }

        var manifest = environment.manifest();
        String compilerIdentity = Long.toUnsignedString(environment.shaderToolchain(), 16) + manifest.worker().map(worker -> worker.sha256()).orElse("") + manifest.compiler().sha256();
        String key = cacheKey(POLICY, compilerIdentity, manifest.library().sha256(), descriptorId, descriptor, sources);
        Path output = cache.resolve(key + ".lcsp");
        try (var input = Files.newInputStream(output)) {
            return NativeShaderPack.readSrp(input);
        } catch (NoSuchFileException missing) {
            // The first successful compiler atomically publishes this key.
        } catch (IOException invalid) {
            if (!Files.isRegularFile(output))
                throw invalid;
            // A failed replacement leaves the previous file intact.
        }

        Files.createDirectories(cache);
        Path snapshot = Files.createTempDirectory(cache, ".includes-");
        var staged = new ArrayList<Path>();
        try {
            var input = new TreeMap<String, byte[]>();
            for (var entry : rewritten.entrySet()) {
                Path header = snapshot.resolve(includeName(entry.getKey()));
                staged.add(header);
                Files.writeString(header, entry.getValue(), StandardCharsets.UTF_8);
            }
            roots.forEach((path, id) -> input.put(path, rewritten.get(id).getBytes(StandardCharsets.UTF_8)));
            return environment.compileShaderPack(descriptor, input, List.of(snapshot), output);
        } finally {
            for (var file : staged)
                Files.deleteIfExists(file);
            Files.deleteIfExists(snapshot);
        }
    }

    static String cacheKey(String policy, String compilerDigest, String libraryDigest, Identifier descriptorId, String descriptor,
                           SortedMap<Identifier, String> sources) {
        var hash = sha256();
        NativeShaderPack.headers().forEach((name, source) -> { field(hash, name); field(hash, source); });
        field(hash, policy);
        field(hash, compilerDigest);
        field(hash, libraryDigest);
        field(hash, descriptorId.toString());
        field(hash, descriptor);
        sources.forEach((id, source) -> { field(hash, id.toString()); field(hash, source); });
        return HexFormat.of().formatHex(hash.digest());
    }

    private static String read(IoSupplier<InputStream> open) throws IOException {
        try (var input = open.get()) {
            byte[] bytes = input.readNBytes(NativeShaderPack.MAX_SIZE + 1);
            if (bytes.length > NativeShaderPack.MAX_SIZE)
                throw new IOException("Shader source exceeds the pack size limit");
            return StandardCharsets.UTF_8.newDecoder().decode(ByteBuffer.wrap(bytes)).toString();
        }
    }

    private static String rewriteIncludes(Identifier source, String text, Map<Identifier, ?> files, ArrayDeque<Identifier> pending) throws IOException {
        // Splice logical lines before discarding comments. Preserve physical newlines in multiline comments for diagnostics.
        String spliced = text.replace("\r\n", "\n").replace('\r', '\n').replace("\\\n", "");
        String clean = COMMENTS.matcher(spliced).replaceAll(token -> Matcher.quoteReplacement(token.group().startsWith("/") ? " "
                                                                                                                                  + "\n".repeat((int)token.group().chars().filter(c -> c == '\n').count())
                                                                                                                            : token.group()));
        var directives = INCLUDE.matcher(clean);
        var output = new StringBuilder();
        while (directives.find()) {
            var path = PATH.matcher(directives.group(2).strip());
            if (!directives.group(1).equals("include") || !path.matches())
                throw new IOException("Expected a literal resource include in " + source + ": " + directives.group());
            boolean relative = path.group(1) != null;
            String name = relative ? path.group(1) : path.group(2);
            if (name.startsWith("/") || name.contains("\\") || name.indexOf('\0') >= 0)
                throw new IOException("Invalid shader resource include " + name);
            Identifier target;
            if (name.contains(":")) {
                var explicit = Identifier.parse(name);
                target = resourcePath(explicit.getNamespace(), explicit.getPath());
            } else {
                String dir = source.getPath().substring(0, source.getPath().lastIndexOf('/') + 1);
                target = resourcePath(source.getNamespace(), relative ? dir + name : name);
                if (relative && !files.containsKey(target) && systemHeader(target) == null)
                    target = resourcePath(source.getNamespace(), name);
                if (!relative && !files.containsKey(target))
                    target = resourcePath("radray", name);
            }
            String replacement;
            if (files.containsKey(target) || systemHeader(target) != null) {
                pending.addLast(target);
                replacement = "#include <" + includeName(target) + ">";
            } else {
                // DXC evaluates target/keyword conditionals; only an active missing dependency is an error.
                replacement = "#error Missing shader resource " + target;
            }
            directives.appendReplacement(output, Matcher.quoteReplacement(replacement));
        }
        return directives.appendTail(output).toString();
    }

    private static IoSupplier<InputStream> systemHeader(Identifier id) {
        if (!id.getNamespace().equals("radray"))
            return null;
        var resource = ShaderPackResources.class.getResource("/assets/radray/" + ROOT + id.getPath());
        return resource == null ? null : resource::openStream;
    }

    private static Identifier resourcePath(String namespace, String name) throws IOException {
        var parts = new ArrayDeque<String>();
        for (String segment : name.split("/", -1)) {
            if (segment.equals("."))
                continue;
            if (segment.equals("..")) {
                if (parts.isEmpty())
                    throw new IOException("Include escapes shader resource root: " + name);
                parts.removeLast();
            } else {
                if (segment.isEmpty())
                    throw new IOException("Empty shader path segment: " + name);
                parts.addLast(segment);
            }
        }
        return Identifier.fromNamespaceAndPath(namespace, String.join("/", parts));
    }

    private static String includeName(Identifier id) {
        return HexFormat.of().formatHex(sha256().digest(id.toString().getBytes(StandardCharsets.UTF_8))) + ".hlsli";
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
