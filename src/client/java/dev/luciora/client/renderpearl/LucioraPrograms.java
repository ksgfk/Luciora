package dev.luciora.client.renderpearl;

import com.google.gson.Gson;
import com.google.gson.reflect.TypeToken;
import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.BlendFactor;
import com.mojang.renderpearl.api.pipeline.PolygonMode;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.ShaderSource;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import dev.luciora.bridge.NativeEnvironment;
import dev.luciora.bridge.NativeShaderPack;
import dev.luciora.bridge.NativeTexture;
import dev.luciora.bridge.SrpShaderInterface;
import it.unimi.dsi.fastutil.ints.IntArrayList;
import it.unimi.dsi.fastutil.ints.IntList;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.UncheckedIOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.HexFormat;
import java.util.List;
import java.util.Map;
import java.util.Objects;
import java.util.TreeMap;
import java.util.concurrent.atomic.AtomicBoolean;
import net.minecraft.client.renderer.RenderPipelines;
import net.minecraft.client.renderer.ShaderDefines;
import net.minecraft.resources.Identifier;
import org.lwjgl.system.MemoryUtil;
import org.lwjgl.util.shaderc.ShadercIncludeResult;
import org.slf4j.LoggerFactory;
final class LucioraPrograms {
    record Input(int location, String type) {}
    record Resource(int group, int binding, String type, int sampler, String texelFormat) {}
    record InstancedProgram(String mode, String program, Map<String, Input> inputs, Map<String, Resource> resources, int pushBytes) {}
    record MaterialPass(String shader, String mode, long mask) {}
    record Program(String program, Map<String, Input> inputs, Map<String, Resource> resources, int pushBytes, InstancedProgram instanced, MaterialPass material) {}
    record Route(int group, int binding, int sampler, UniformType type, GpuFormat format, int dimension, char sampleType, int formatIndex) {}
    record InstancedPreparation(String mode, MaterialPass pass, String name, int[] words, List<Route> routes, List<String> uniforms, boolean logicalDrawIds) {}
    record Preparation(String name, int[] words, List<Route> routes, List<String> uniforms, NativeShaderPack pack, InstancedPreparation instanced,
                       ShaderOrigins.Kind origin, MaterialPass material, Preparation urpSource) {}
    private final Map<String, Program> programs;

    private final AtomicBoolean warnedTerrain = new AtomicBoolean();
    private final ShaderProgramCache cache;
    private final NativeEnvironment.Backend backend;
    private final ShaderPackReloader.Snapshot builtinPacks;

    LucioraPrograms(Path gameDirectory, NativeEnvironment environment, ShaderPackReloader.Snapshot builtinPacks) {
        cache = new ShaderProgramCache(gameDirectory, environment);
        backend = environment.backend();
        this.builtinPacks = builtinPacks;
        var stream = LucioraPrograms.class.getResourceAsStream("/assets/luciora/shaderpacks/srp-programs.json");
        if (stream == null)
            throw new IllegalStateException("Missing RenderPearl program catalog");
        try (var reader = new InputStreamReader(stream, StandardCharsets.UTF_8)) {
            var type = new TypeToken<Map<String, Program>>() {};
            programs = Map.copyOf(new Gson().fromJson(reader, type));
        } catch (IOException e) {
            throw new UncheckedIOException(e);
        }
    }

    static String include(ShaderSource shaders, Identifier id) {
        var entry = shaders.getInclude(id);
        if (entry == null)
            throw new IllegalArgumentException("Missing shader include " + id);
        return includeText(entry);
    }

    static String includeText(ShaderSource.CachedIncludeSource entry) {
        var include = ShadercIncludeResult.create(entry.includeResultPtr());
        long address = MemoryUtil.memGetAddress(include.address() + ShadercIncludeResult.CONTENT);
        return StandardCharsets.UTF_8.decode(MemoryUtil.memByteBuffer(address, Math.toIntExact(include.content_length()))).toString();
    }

    static String digest(String input) {
        try {
            return HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(input.getBytes(StandardCharsets.UTF_8)));
        } catch (NoSuchAlgorithmException impossible) {
            throw new AssertionError(impossible);
        }
    }

    private static List<String> defineFields(ShaderDefines defines) {
        var sorted = new TreeMap<String, String>();
        defines.flags().forEach(flag -> sorted.put(flag, ""));
        sorted.putAll(defines.values());
        var fields = new ArrayList<String>(2 * sorted.size());
        sorted.forEach((name, value) -> { fields.add(name); fields.add(value); });
        return fields;
    }

    static String key(String vertex, String fragment, ShaderDefines defines) {
        var definitions = defineFields(defines);
        var fields = new ArrayList<String>(2 + definitions.size());
        fields.add(digest(vertex));
        fields.add(digest(fragment));
        fields.addAll(definitions);
        return "p_" + digest(String.join("\0", fields));
    }

    Preparation prepare(RenderPipeline pipeline, ShaderSource source, ShaderPackReloader.Snapshot packs) {
        var base = prepareBase(pipeline, source, packs);
        if (base.origin() == ShaderOrigins.Kind.CUSTOM)
            return base;
        var original = VanillaShaderInputs.INSTANCE.variant(pipeline);
        if (original == null)
            return base;
        var canonical = programs.get(original.program());
        var family = canonical.material();
        if (family.mode().startsWith("luciora:oit_"))
            return base;
        var pack = packs.shaders().get(family.shader());
        if (pack == null || !pack.hasUrpForward(family.shader(), family.mask()))
            return base;
        var pass = new MaterialPass(family.shader(), "luciora:urp_forward", family.mask());
        String variant = canonical.program();
        SrpShaderInterface iface;
        try {
            iface = pack.shaderInterface(pass.shader(), pass.mode(), pass.mask(), variant, backend);
        } catch (SrpShaderInterface.MissingVariant missing) {
            variant = "Default";
            try {
                iface = pack.shaderInterface(pass.shader(), pass.mode(), pass.mask(), variant, backend);
            } catch (SrpShaderInterface.MissingVariant unavailable) {
                return base;
            }
        }
        var routes = ShaderVariantRoutes.fromCatalog(iface, canonical.inputs(), canonical.resources(), true);
        var stage = prepare(pipeline, new Program(variant, routes.inputs(), routes.resources(), routes.pushBytes(), null, pass), pack, base.origin());
        var fast = canonical.instanced();
        if (fast != null && pipeline.getPrimitiveTopology() == PrimitiveTopology.QUADS) {
            try {
                var inst = pack.shaderInterface(pass.shader(), pass.mode(), pass.mask(), fast.program(), backend);
                var bindings = ShaderVariantRoutes.fromCatalog(inst, fast.inputs(), fast.resources(), true);
                var fastProgram = new InstancedProgram(fast.mode(), fast.program(), bindings.inputs(), bindings.resources(), bindings.pushBytes());
                var prepared = prepareInstanced(pipeline, BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts()), fastProgram, pass);
                stage = new Preparation(stage.name(), stage.words(), stage.routes(), stage.uniforms(), pack, prepared, base.origin(), pass, null);
            } catch (SrpShaderInterface.MissingVariant unavailable) {
                // The pass is also valid with the original immediate vertex stream.
            }
        }
        return new Preparation(base.name(), base.words(), base.routes(), base.uniforms(), base.pack(), base.instanced(), base.origin(), base.material(), stage);
    }

    private Preparation prepareBase(RenderPipeline pipeline, ShaderSource source, ShaderPackReloader.Snapshot packs) {
        var stages = pipeline.getShaders();
        var defines = pipeline.getShaderDefines();
        var terrain = Identifier.parse("minecraft:core/terrain");
        var inputs = VanillaShaderInputs.INSTANCE;
        boolean original = inputs.isOriginal(pipeline, source);
        var origin = original ? ShaderOrigins.Kind.OVERRIDDEN_VANILLA : ShaderOrigins.Kind.CUSTOM;
        var variant = inputs.variant(pipeline);
        boolean terrainFallback = variant != null && original && terrain.equals(stages.get(ShaderType.VERTEX)) && terrain.equals(stages.get(ShaderType.FRAGMENT));
        try {
            var vertex = source.getShader(stages.get(ShaderType.VERTEX), ShaderType.VERTEX);
            var fragment = source.getShader(stages.get(ShaderType.FRAGMENT), ShaderType.FRAGMENT);
            var match = inputs.match(pipeline, source, vertex, fragment, variant);
            Program candidate = null;
            if (match != null) {
                candidate = Objects.requireNonNull(programs.get(match.program()), "Missing program " + match.program());
                origin = match.origin();
            } else if (vertex != null && fragment != null) {
                candidate = programs.get(key(vertex, fragment, defines));
            }
            if (candidate != null && acceptsCatalogTopology(candidate, pipeline)) {
                try {
                    return fromCatalog(pipeline, candidate, packs, origin);
                } catch (TexelFormatMismatch mismatch) {
                    // The same GLSL can require a different typed Buffer declaration in SPIR-V.
                }
            }
            boolean resident = terrainFallback && defines.flags().contains("MULTIDRAW_TERRAIN");
            var external = cache.resolve(pipeline, source, vertex, fragment, resident);
            var immediate = prepare(pipeline, external.program(), external.pack(), origin);
            if (!resident)
                return immediate;
            if (external.resident() == null) {
                if (warnedTerrain.compareAndSet(false, true))
                    LoggerFactory.getLogger("luciora").warn("Using packaged resident terrain for unsupported push constants in {}", pipeline.getLocation());
                return immediate;
            }
            var adapted = prepare(pipeline, external.resident(), external.pack(), origin);
            var companion = new InstancedPreparation("terrain", adapted.material(), adapted.name(), adapted.words(), adapted.routes(), adapted.uniforms(),
                                                     external.resident().inputs().containsKey(GlslTranslator.LOGICAL_DRAW));
            return new Preparation(immediate.name(), immediate.words(), immediate.routes(), immediate.uniforms(), immediate.pack(), companion, origin, immediate.material(), null);
        } catch (IllegalArgumentException | IllegalStateException | UncheckedIOException error) {
            if (terrainFallback) {
                if (warnedTerrain.compareAndSet(false, true))
                    LoggerFactory.getLogger("luciora").warn("Using packaged terrain shader after override failed for {}", pipeline.getLocation(), error);
                return fromCatalog(pipeline, Objects.requireNonNull(programs.get(variant.program())), builtinPacks, ShaderOrigins.Kind.OVERRIDDEN_VANILLA);
            }
            throw error;
        }
    }

    private static boolean acceptsCatalogTopology(Program candidate, RenderPipeline pipeline) {
        boolean points = pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS;
        boolean pointVariant = candidate.material().shader().equals("luciora:strokes") && candidate.program().equals("STROKE=POINT");
        if (points != pointVariant)
            return false;
        return !points || GlslTranslator.pointLayout(pipeline).equals(GlslTranslator.pointLayout(RenderPipelines.DEBUG_POINTS));
    }

    private Preparation fromCatalog(RenderPipeline pipeline, Program program, ShaderPackReloader.Snapshot packs, ShaderOrigins.Kind origin) {
        var pass = program.material();
        var pack = packs.shaders().get(pass.shader());
        if (pack == null)
            throw new IllegalArgumentException("Missing shader " + pass.shader());
        var iface = pack.shaderInterface(pass.shader(), pass.mode(), pass.mask(), program.program(), backend);
        var routes = ShaderVariantRoutes.fromCatalog(iface, program.inputs(), program.resources());
        InstancedProgram instanced = null;
        if (program.instanced() != null && origin == ShaderOrigins.Kind.VANILLA && pipeline.getPrimitiveTopology() == PrimitiveTopology.QUADS) {
            var inst = program.instanced();
            try {
                var fast = pack.shaderInterface(pass.shader(), pass.mode(), pass.mask(), inst.program(), backend);
                var bindings = ShaderVariantRoutes.fromCatalog(fast, inst.inputs(), inst.resources());
                instanced = new InstancedProgram(inst.mode(), inst.program(), bindings.inputs(), bindings.resources(), bindings.pushBytes());
            } catch (IllegalArgumentException unavailable) {
                LoggerFactory.getLogger("luciora").debug("Using immediate geometry for {}", pipeline.getLocation(), unavailable);
            }
        }
        var active = new Program(program.program(), routes.inputs(), routes.resources(), routes.pushBytes(), instanced, pass);
        return prepare(pipeline, active, pack, origin);
    }

    private static Preparation prepare(RenderPipeline pipeline, Program program, NativeShaderPack pack, ShaderOrigins.Kind origin) {
        if (program.pushBytes() > pipeline.pushConstantSize())
            throw new IllegalArgumentException("Push constant range exceeds pipeline layout");
        var declared = BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts());
        int resourceCount = program.resources().size();
        var routes = new ArrayList<Route>(resourceCount);
        var names = new ArrayList<String>(resourceCount);
        resolveResources(declared, program.resources(), routes, names);
        var formats = pipeline.getVertexFormatBindings();
        int bindingCount = 0;
        for (var format : formats)
            if (format != null)
                ++bindingCount;
        var bindings = new IntArrayList(3 * bindingCount);
        var attributes = new IntArrayList(4 * program.inputs().size());
        var used = HashSet.<String>newHashSet(program.inputs().size());
        boolean adaptedTerrain = GlslTranslator.COMPAT_MODE.equals(program.material().mode()) && program.material().mask() == GlslTranslator.RESIDENT_MASK;
        var logical = adaptedTerrain ? program.inputs().get(GlslTranslator.LOGICAL_DRAW) : null;
        for (int slot = 0; slot < formats.size(); ++slot) {
            var format = formats.get(slot);
            if (format == null)
                continue;
            bindings.add(slot);
            bindings.add(slot == 1 && logical != null ? 32 : format.getVertexSize());
            bindings.add(format.getStepRate());
            for (var element : format.getElements()) {
                var input = program.inputs().get(element.name());
                if (input == null)
                    continue;
                if (!used.add(element.name()))
                    throw new IllegalArgumentException("Duplicate active vertex element " + element.name());
                var formatForInput = element.format();
                if (adaptedTerrain && element.name().equals("ChunkVisibility"))
                    formatForInput = GpuFormat.R32_UINT;
                int value = vertexFormat(formatForInput, input.type());
                attributes.add(slot);
                attributes.add(input.location());
                attributes.add(element.offset());
                attributes.add(value);
            }
        }
        if (logical != null) {
            used.add(GlslTranslator.LOGICAL_DRAW);
            attributes.add(1);
            attributes.add(logical.location());
            attributes.add(16);
            attributes.add(vertexFormat(GpuFormat.RGBA32_UINT, logical.type()));
        }
        if (used.size() != program.inputs().size())
            throw new IllegalArgumentException("Missing active vertex input");
        if (pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS) {
            bindings.clear();
            attributes.clear();
        }
        int[] words = encodeStateWords(pipeline, bindings, attributes);
        InstancedPreparation instanced = null;
        if (origin == ShaderOrigins.Kind.VANILLA && program.instanced() != null && pipeline.getPrimitiveTopology() == PrimitiveTopology.QUADS) {
            instanced = prepareInstanced(pipeline, declared, program.instanced(), program.material());
        }
        return new Preparation(program.program(), words, List.copyOf(routes), List.copyOf(names), pack, instanced, origin, program.material(), null);
    }

    private static final class TexelFormatMismatch extends IllegalArgumentException {
        TexelFormatMismatch(String uniform) {
            super("Texel buffer format mismatch for " + uniform);
        }
    }

    private static void resolveResources(List<BindGroupLayout.UniformDescription> declared, Map<String, Resource> resources,
                                         List<Route> routes, List<String> names) {
        for (var entry : new TreeMap<>(resources).entrySet()) {
            var r = entry.getValue();
            var uniform = declared.stream().filter(u -> u.name().equals(entry.getKey())).findFirst().orElseThrow(() -> new IllegalArgumentException("Missing shader resource " + entry.getKey()));
            String shape = ShaderVariantRoutes.shape(r.type());
            var type = switch (shape) {
                case "ubo" -> UniformType.UNIFORM_BUFFER;
                case "sampler2D", "samplerCube", "sampler2DRect", "sampler2DArray", "samplerCubeArray" -> UniformType.COMBINED_IMAGE_SAMPLER;
                case "samplerBuffer" -> UniformType.TEXEL_BUFFER;
                default -> throw new IllegalArgumentException("Unsupported shader resource type " + r.type());
            };
            if (uniform.type() != type)
                throw new IllegalArgumentException("Resource type mismatch for " + entry.getKey());
            if (type == UniformType.TEXEL_BUFFER) {
                Objects.requireNonNull(uniform.gpuFormat());
                if (!uniform.gpuFormat().name().equals(r.texelFormat()))
                    throw new TexelFormatMismatch(uniform.name());
            }
            names.add(uniform.name());
            routes.add(new Route(r.group(), r.binding(), type == UniformType.COMBINED_IMAGE_SAMPLER ? r.sampler() : -1, type,
                                 uniform.gpuFormat(), (shape.startsWith("samplerCube") ? 2 : 0) | (shape.endsWith("Array") ? 1 : 0),
                                 r.type().charAt(0), type == UniformType.TEXEL_BUFFER ? NativeTexture.Format.from(uniform.gpuFormat()).ordinal() : -1));
        }
    }

    private record InstancedAttr(int slot, String name, int offset, GpuFormat format) {}
    private static final List<InstancedAttr> ENTITY_INSTANCED_ATTRS = List.of(
        new InstancedAttr(0, "LocalPos", 0, GpuFormat.RGB32_FLOAT),
        new InstancedAttr(0, "UV0", 12, GpuFormat.RG32_FLOAT),
        new InstancedAttr(0, "LocalNormal", 20, GpuFormat.RGBA8_SNORM),
        new InstancedAttr(1, "InstRow0", 0, GpuFormat.RGBA32_FLOAT),
        new InstancedAttr(1, "InstRow1", 16, GpuFormat.RGBA32_FLOAT),
        new InstancedAttr(1, "InstRow2", 32, GpuFormat.RGBA32_FLOAT),
        new InstancedAttr(1, "InstColor", 48, GpuFormat.RGBA8_UNORM),
        new InstancedAttr(1, "InstUV1", 52, GpuFormat.RG16_SINT),
        new InstancedAttr(1, "InstUV2", 56, GpuFormat.RG16_SINT),
        new InstancedAttr(1, "InstNormalX", 60, GpuFormat.RGBA8_SNORM),
        new InstancedAttr(1, "InstNormalY", 64, GpuFormat.RGBA8_SNORM),
        new InstancedAttr(1, "InstNormalZ", 68, GpuFormat.RGBA8_SNORM));
    private static final List<InstancedAttr> PARTICLE_INSTANCED_ATTRS = List.of(
        new InstancedAttr(0, "CornerPos", 0, GpuFormat.RG32_FLOAT),
        new InstancedAttr(0, "CornerUvMask", 12, GpuFormat.RG32_FLOAT),
        new InstancedAttr(1, "InstPosScale", 0, GpuFormat.RGBA32_FLOAT),
        new InstancedAttr(1, "InstRot", 16, GpuFormat.RGBA32_FLOAT),
        new InstancedAttr(1, "InstUvRect", 32, GpuFormat.RGBA32_FLOAT),
        new InstancedAttr(1, "InstColor", 48, GpuFormat.RGBA8_UNORM),
        new InstancedAttr(1, "InstUV2", 52, GpuFormat.RG16_SINT));

    private static final List<InstancedAttr> SHADOW_INSTANCED_ATTRS = List.of(
        new InstancedAttr(0, "LocalPos", 0, GpuFormat.RGB32_FLOAT),
        new InstancedAttr(1, "InstOriginU0", 0, GpuFormat.RGBA32_FLOAT),
        new InstancedAttr(1, "InstEdgeXU1", 16, GpuFormat.RGBA32_FLOAT),
        new InstancedAttr(1, "InstEdgeZV0", 32, GpuFormat.RGBA32_FLOAT),
        new InstancedAttr(1, "InstV1", 48, GpuFormat.R32_FLOAT),
        new InstancedAttr(1, "InstColor", 52, GpuFormat.RGBA8_UNORM));

    private static InstancedPreparation prepareInstanced(RenderPipeline pipeline, List<BindGroupLayout.UniformDescription> declared, InstancedProgram inst, MaterialPass pass) {
        if (inst.pushBytes() > pipeline.pushConstantSize())
            return null;
        int stride0, stride1;
        List<InstancedAttr> spec;
        if ("entity".equals(inst.mode())) {
            stride0 = 24;
            stride1 = 80;
            spec = ENTITY_INSTANCED_ATTRS;
        } else if ("particle".equals(inst.mode())) {
            stride0 = 24;
            stride1 = 56;
            spec = PARTICLE_INSTANCED_ATTRS;
        } else if ("shadow".equals(inst.mode())) {
            stride0 = 24;
            stride1 = 56;
            spec = SHADOW_INSTANCED_ATTRS;
        } else
            return null;
        int resourceCount = inst.resources().size();
        var routes = new ArrayList<Route>(resourceCount);
        var names = new ArrayList<String>(resourceCount);
        resolveResources(declared, inst.resources(), routes, names);
        var bindings = IntList.of(0, stride0, 0, 1, stride1, 1);
        var attributes = new IntArrayList(4 * inst.inputs().size());
        for (var attr : spec) {
            var input = inst.inputs().get(attr.name());
            if (input == null)
                continue;
            attributes.add(attr.slot());
            attributes.add(input.location());
            attributes.add(attr.offset());
            attributes.add(vertexFormat(attr.format(), input.type()));
        }
        if (attributes.size() / 4 != inst.inputs().size())
            throw new IllegalArgumentException("Missing active instanced vertex input for " + inst.program());
        return new InstancedPreparation(inst.mode(), pass, inst.program(), encodeStateWords(pipeline, bindings, attributes), List.copyOf(routes), List.copyOf(names), false);
    }

    private static int[] encodeStateWords(RenderPipeline pipeline, IntList bindings, IntList attributes) {
        int topology = switch (pipeline.getPrimitiveTopology()) {
            case DEBUG_LINES -> 1;
            case DEBUG_LINE_STRIP -> 2;
            case TRIANGLE_STRIP -> 3;
            default -> 0;
        };
        var depth = pipeline.getDepthStencilState();
        int compare = depth == null ? 8 : switch (depth.depthTest()) {
            case NEVER_PASS -> 0;
            case LESS_THAN -> 1;
            case EQUAL -> 2;
            case LESS_THAN_OR_EQUAL -> 3;
            case GREATER_THAN -> 4;
            case NOT_EQUAL -> 5;
            case GREATER_THAN_OR_EQUAL -> 6;
            case ALWAYS_PASS -> 7;
        };
        var colors = pipeline.getColorTargetStates();
        int[] words = new int[9 + bindings.size() + attributes.size() + 9 * colors.size()];
        words[0] = topology;
        words[1] = (pipeline.isCull() ? 1 : 0) | (pipeline.getPolygonMode() == PolygonMode.WIREFRAME ? 2 : 0) |
                   (pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS ? 4 : 0);
        words[2] = compare;
        words[3] = depth != null && depth.writeDepth() ? 1 : 0;
        words[4] = depth == null ? 0 : Float.floatToIntBits(depth.depthBiasConstant());
        words[5] = depth == null ? 0 : Float.floatToIntBits(depth.depthBiasScaleFactor());
        words[6] = bindings.size() / 3;
        words[7] = attributes.size() / 4;
        words[8] = colors.size();
        int offset = 9;
        bindings.getElements(0, words, offset, bindings.size());
        offset += bindings.size();
        attributes.getElements(0, words, offset, attributes.size());
        offset += attributes.size();
        for (var color : colors) {
            if (color == null)
                throw new IllegalArgumentException("Unbound color target slot");
            var blend = color.blendFunction().orElse(null);
            words[offset++] = NativeTexture.Format.from(color.format()).ordinal();
            words[offset++] = color.writeMask();
            words[offset++] = blend == null ? 0 : 1;
            if (blend == null)
                offset += 6;
            else
                for (var equation : List.of(blend.color(), blend.alpha())) {
                    words[offset++] = blendFactor(equation.sourceFactor());
                    words[offset++] = blendFactor(equation.destFactor());
                    words[offset++] = equation.op().ordinal();
                }
        }
        return words;
    }

    private static int blendFactor(BlendFactor f) {
        return switch (f) {
            case ZERO -> 0;
            case ONE -> 1;
            case SRC_COLOR -> 2;
            case ONE_MINUS_SRC_COLOR -> 3;
            case SRC_ALPHA -> 4;
            case ONE_MINUS_SRC_ALPHA -> 5;
            case DST_COLOR -> 6;
            case ONE_MINUS_DST_COLOR -> 7;
            case DST_ALPHA -> 8;
            case ONE_MINUS_DST_ALPHA -> 9;
            case SRC_ALPHA_SATURATE -> 10;
            case CONSTANT_ALPHA, CONSTANT_COLOR -> 11;
            case ONE_MINUS_CONSTANT_ALPHA, ONE_MINUS_CONSTANT_COLOR -> 12;
        };
    }

    private static int vertexFormat(GpuFormat format, String type) {
        int c = format.componentCount();
        String base = switch (format.componentType()) {
            case UINT_8, UINT_16, UINT_32 -> "u";
            case SINT_8, SINT_16, SINT_32 -> "i";
            default -> "";
        };
        boolean compatible = false;
        for (int n = 1; n <= c; ++n)
            compatible |= type.equals(n == 1 ? (base.isEmpty() ? "float" : base.equals("i") ? "int"
                                                                                            : "uint")
                                             : base + "vec" + n);
        if (!compatible || (format.blockSize() / c != 4 && c != 2 && c != 4))
            throw new IllegalArgumentException("Vertex " + format + " cannot supply " + type);
        int start = switch (format.componentType()) {
            case UINT_8 -> 1;
            case SINT_8 -> 3;
            case UNORM_8 -> 5;
            case SNORM_8 -> 7;
            case UINT_16 -> 9;
            case SINT_16 -> 11;
            case UNORM_16 -> 13;
            case SNORM_16 -> 15;
            case FLOAT_16 -> 17;
            case UINT_32 -> 19;
            case SINT_32 -> 23;
            case FLOAT_32 -> 27;
            default -> throw new IllegalArgumentException("Unsupported vertex format " + format);
        };
        return start + (start >= 19 ? c - 1 : c / 2 - 1);
    }
}
