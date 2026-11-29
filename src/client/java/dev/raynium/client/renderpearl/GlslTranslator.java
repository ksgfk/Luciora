package dev.raynium.client.renderpearl;

import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_into_spv;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_options_initialize;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_options_release;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_options_set_auto_bind_uniforms;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_options_set_generate_debug_info;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_options_set_optimization_level;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_options_set_target_env;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compiler_initialize;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compiler_release;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_env_version_vulkan_1_2;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_fragment_shader;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_optimization_level_performance;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_result_release;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_target_env_vulkan;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_vertex_shader;
import static org.lwjgl.util.spvc.Spv.SpvBuiltInInstanceIndex;
import static org.lwjgl.util.spvc.Spv.SpvBuiltInVertexIndex;
import static org.lwjgl.util.spvc.Spv.SpvDecorationBinding;
import static org.lwjgl.util.spvc.Spv.SpvDecorationDescriptorSet;
import static org.lwjgl.util.spvc.Spv.SpvDecorationLocation;
import static org.lwjgl.util.spvc.Spv.SpvDecorationMatrixStride;
import static org.lwjgl.util.spvc.Spv.SpvDecorationOffset;
import static org.lwjgl.util.spvc.Spv.SpvDim2D;
import static org.lwjgl.util.spvc.Spv.SpvDimBuffer;
import static org.lwjgl.util.spvc.Spv.SpvDimCube;
import static org.lwjgl.util.spvc.Spv.SpvExecutionModelFragment;
import static org.lwjgl.util.spvc.Spv.SpvExecutionModelVertex;
import static org.lwjgl.util.spvc.Spv.SpvStorageClassInput;
import static org.lwjgl.util.spvc.Spvc.SPVC_BACKEND_HLSL;
import static org.lwjgl.util.spvc.Spvc.SPVC_CAPTURE_MODE_TAKE_OWNERSHIP;
import static org.lwjgl.util.spvc.Spvc.SPVC_COMPILER_OPTION_HLSL_POINT_SIZE_COMPAT;
import static org.lwjgl.util.spvc.Spvc.SPVC_COMPILER_OPTION_HLSL_SHADER_MODEL;
import static org.lwjgl.util.spvc.Spvc.SPVC_COMPILER_OPTION_HLSL_USE_ENTRY_POINT_NAME;
import static org.lwjgl.util.spvc.Spvc.SPVC_RESOURCE_TYPE_PUSH_CONSTANT;
import static org.lwjgl.util.spvc.Spvc.SPVC_RESOURCE_TYPE_SAMPLED_IMAGE;
import static org.lwjgl.util.spvc.Spvc.SPVC_RESOURCE_TYPE_STAGE_INPUT;
import static org.lwjgl.util.spvc.Spvc.SPVC_RESOURCE_TYPE_UNIFORM_BUFFER;
import static org.lwjgl.util.spvc.Spvc.SPVC_SUCCESS;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_compile;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_create_compiler_options;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_create_shader_resources;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_get_declared_struct_size;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_get_decoration;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_get_member_decoration;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_get_type_handle;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_has_active_builtin;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_install_compiler_options;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_options_set_bool;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_options_set_uint;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_rename_entry_point;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_set_decoration;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_set_name;
import static org.lwjgl.util.spvc.Spvc.spvc_compiler_update_active_builtins;
import static org.lwjgl.util.spvc.Spvc.spvc_context_create;
import static org.lwjgl.util.spvc.Spvc.spvc_context_create_compiler;
import static org.lwjgl.util.spvc.Spvc.spvc_context_destroy;
import static org.lwjgl.util.spvc.Spvc.spvc_context_get_last_error_string;
import static org.lwjgl.util.spvc.Spvc.spvc_context_parse_spirv;
import static org.lwjgl.util.spvc.Spvc.spvc_resources_get_resource_list_for_type;
import static org.lwjgl.util.spvc.Spvc.spvc_type_get_image_arrayed;
import static org.lwjgl.util.spvc.Spvc.spvc_type_get_image_dimension;
import static org.lwjgl.util.spvc.Spvc.spvc_type_get_num_array_dimensions;
import static org.lwjgl.util.spvc.Spvc.spvc_type_get_num_member_types;

import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import dev.raynium.bridge.NativeEnvironment;
import dev.raynium.bridge.NativeShaderPack;
import dev.raynium.bridge.SrpShaderInterface;
import dev.raynium.client.renderpearl.ShaderVariantRoutes.Uniform;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import net.minecraft.resources.Identifier;
import org.lwjgl.PointerBuffer;
import org.lwjgl.system.MemoryStack;
import org.lwjgl.system.MemoryUtil;
import org.lwjgl.util.spvc.SpvcReflectedResource;

final class GlslTranslator {
    static final String MODE = "raynium:immediate";
    static final String COMPAT_MODE = "raynium:vanilla_compat";
    static final long RESIDENT_MASK = 1;
    static final String VARIANT = "Default";
    static final String LOGICAL_DRAW = "RnTerrainDraw";
    record Interface(Map<Integer, String> attributes, Map<String, Uniform> uniforms, boolean vertexBase, boolean instanceBase, int pushBytes, boolean resident) {
        RayniumPrograms.Program program(String shader, NativeShaderPack pack, NativeEnvironment.Backend backend, String mode, long mask) {
            var iface = pack.shaderInterface(shader, mode, mask, VARIANT, backend);
            var names = attributes;
            if (mask == RESIDENT_MASK && COMPAT_MODE.equals(mode)) {
                var bindings = iface.bindings().stream().filter(b -> !b.name().equals("RnTerrainFrame") && !b.name().equals("RnOriginalQuads")).toList();
                iface = new SrpShaderInterface(iface.stages(), iface.vertices(), bindings, iface.constants(), iface.d3d12DrawBases());
                if (vertexBase || instanceBase) {
                    names = new HashMap<>(attributes);
                    if (names.put(6, LOGICAL_DRAW) != null)
                        throw new IllegalArgumentException("Unexpected multidraw vertex location 6");
                }
            }
            var routes = ShaderVariantRoutes.resolve(iface, names, uniforms);
            if (routes.pushBytes() > 0 && (pushBytes <= 0 || pushBytes > routes.pushBytes()))
                throw new IllegalArgumentException("Incompatible GLSL push constant size");
            return new RayniumPrograms.Program(VARIANT, routes.inputs(), routes.resources(), routes.pushBytes() == 0 ? 0 : pushBytes, null,
                                               new RayniumPrograms.MaterialPass(shader, mode, mask));
        }
    }
    record Result(String hlsl, Interface hints) {}
    private static final Pattern BLOCK = Pattern.compile("(?s)\\bcbuffer (\\w+)(?:\\s*:\\s*register\\([^)]*\\))?\\s*\\{(.*?)\\};");
    private static final Pattern MEMBER = Pattern.compile("\\s*(?:(row_major|column_major) )?(float|uint|int)([1-4])?(?:x([1-4]))?\\s+(\\w+)\\s*:\\s*packoffset\\(c(\\d+)(?:\\.([xyzw]))?\\);\\s*");
    private static final Pattern IMAGE = Pattern.compile("(?m)^(Texture\\w*<[^>]+>|Buffer<[^>]+>|SamplerState) (\\w+) : register\\([ts]\\d+(?:, space\\d+)?\\);");
    private static final Pattern ENTRY = Pattern.compile("(\\w+) RnMain\\(([^)]*)\\)");
    private static final Pattern PIXEL_INPUT = Pattern.compile("struct SPIRV_Cross_Input\\s*\\{([^}]*)};");
    private static final Pattern VERTEX_OUTPUT = Pattern.compile("struct SPIRV_Cross_Output\\s*\\{([^}]*)};");
    private static final Pattern VARYING = Pattern.compile(":\\s*(TEXCOORD\\d+)\\b");
    private static final Pattern OUTPUT_FIELD = Pattern.compile("\\b(\\w+)(?:\\s*\\[[^]]*])*\\s*:\\s*(\\w+)\\s*;");
    private static final Pattern TEXEL_FORMAT = Pattern.compile("(R|RG|RGBA)(8|16|32)_(SINT|UINT|FLOAT|SNORM|UNORM)");
    private final Map<String, Integer> indices = new LinkedHashMap<>();
    private final Map<String, Uniform> uniforms = new LinkedHashMap<>();
    private final Map<String, String> globals = new LinkedHashMap<>();
    private final Map<Integer, String> attributes = new HashMap<>();
    private final Set<String> fragmentInputs = new HashSet<>();
    private final Map<String, Integer> blockBytes = new LinkedHashMap<>();
    // The offset is in 32-bit words. std430 may place two mat2 vectors in a single uint4.
    private final Map<String, Map<Integer, Integer>> matrixStrides = new HashMap<>();
    private boolean vertexBase, instanceBase;
    private boolean expandPoints;
    private int pushBytes;

    static Result translate(GlslInputs inputs, RenderPipeline pipeline, boolean terrain) {
        var generator = new GlslTranslator();
        generator.expandPoints = pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS;
        String fs = generator.stage(inputs.fragment(), pipeline, ShaderType.FRAGMENT);
        String vertex = inputs.vertex();
        if (generator.expandPoints) {
            // A direct point draw uses one instance per original vertex and six synthetic corners.
            vertex = vertex.replaceAll("\\bgl_InstanceIndex\\b", "0").replaceAll("\\bgl_VertexIndex\\b", "gl_InstanceIndex");
        }
        String vs = generator.stage(vertex, pipeline, ShaderType.VERTEX);
        // The default MC path supplies float visibility. The resident stream stores an unsigned upload timestamp.
        boolean resident = terrain && generator.pushBytes == 0;
        if (resident && generator.attributes.containsValue("ChunkVisibility")) {
            var field = generator.attributes.entrySet().stream().filter(a -> a.getValue().equals("ChunkVisibility")).findFirst().orElseThrow();
            vs = withResidentVisibility(vs, field.getKey());
        }
        var source = new StringBuilder("#include <core/platform.hlsli>\n");
        if (resident && (generator.vertexBase || generator.instanceBase)) {
            var input = PIXEL_INPUT.matcher(vs);
            if (!input.find())
                throw new IllegalArgumentException("Missing multidraw input for draw IDs");
            vs = vs.substring(0, input.start(1)) + "\n#ifdef RN_RESIDENT_TERRAIN\nuint4 rnDrawIds : TEXCOORD6;\n#endif\n" + vs.substring(input.start(1));
            if (generator.vertexBase)
                source.append("""
                #ifdef RN_RESIDENT_TERRAIN
                VK_IMAGE_FORMAT("r32ui") VK_BINDING(1,0) Buffer<uint> RnOriginalQuads : register(t1,space0);
                uint RnTerrainVertex(uint vertex, uint4 ids) {
                    #ifdef __spirv__
                    vertex -= ids.z;
                    #endif
                    uint quad = vertex >> 2;
                    if (ids.w != 0xffffffffu) quad = RnOriginalQuads[ids.w + quad];
                    return ids.y + (quad << 2) + (vertex & 3u);
                }
                #endif
                """);
        }
        generator.blockBytes.forEach((name, bytes) -> {
            int words = (bytes + 15) / 16;
            if (name.equals("RnPush")) {
                source.append("struct RnPushData { uint4 raw[").append(words).append("]; };\nVK_PUSH_CONSTANT ").append("ConstantBuffer<RnPushData> RnPush : register(b0, space3);\n");
            } else {
                int slot = Integer.parseInt(name.substring("RnBlock".length())) * 2;
                source.append("VK_BINDING(").append(slot).append(",2) cbuffer ").append(name).append(" : register(b").append(slot).append(",space2) { uint4 Raw").append(name).append("[").append(words).append("]; };\n");
            }
        });
        if (generator.vertexBase || generator.instanceBase)
            source.append("#ifndef __spirv__\ncbuffer RnDrawBases : register(b1,space3) { int RnFirstVertex; uint RnFirstInstance; };\n#endif\n");
        generator.globals.values().forEach(global -> source.append(global).append('\n'));
        return new Result(source.append(locations(vs)).append(locations(fs)).toString(), new Interface(new TreeMap<>(generator.attributes), new TreeMap<>(generator.uniforms),
                                                                                                       generator.vertexBase, generator.instanceBase, generator.pushBytes, resident));
    }

    private static final Pattern LOCATION_FIELD = Pattern.compile("(?m)^(\\h*)((?:\\w+\\h+)+\\w+(?:\\[[^]]*])?\\h*:\\h*TEXCOORD(\\d+)\\h*;)");

    private static String locations(String stage) {
        return LOCATION_FIELD.matcher(stage).replaceAll("$1VK_LOCATION($3) $2");
    }

    private String stage(String text, RenderPipeline pipeline, ShaderType stage) {
        long compiler = 0, options = 0;
        long result = 0, context = 0;
        var source = MemoryUtil.memUTF8(text, false);
        try (var stack = MemoryStack.stackPush()) {
            compiler = shaderc_compiler_initialize();
            options = shaderc_compile_options_initialize();
            GlslInputs.requireCompiler(compiler, options);
            shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
            shaderc_compile_options_set_auto_bind_uniforms(options, true);
            shaderc_compile_options_set_generate_debug_info(options);
            shaderc_compile_options_set_optimization_level(options, shaderc_optimization_level_performance);
            boolean vertex = stage == ShaderType.VERTEX;
            Identifier id = pipeline.getShaders().get(stage);
            result = shaderc_compile_into_spv(compiler, source, vertex ? shaderc_vertex_shader : shaderc_fragment_shader,
                                              stack.UTF8(id.toString()), stack.UTF8("main"), options);
            var spirv = GlslInputs.resultBytes(result).order(ByteOrder.nativeOrder()).asIntBuffer();
            var out = stack.callocPointer(1);
            check(0, spvc_context_create(out));
            context = out.get(0);
            check(context, spvc_context_parse_spirv(context, spirv, spirv.remaining(), out));
            check(context, spvc_context_create_compiler(context, SPVC_BACKEND_HLSL, out.get(0), SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, out));
            long cross = out.get(0);
            check(context, spvc_compiler_create_compiler_options(cross, out));
            long hlslOptions = out.get(0);
            check(context, spvc_compiler_options_set_uint(hlslOptions, SPVC_COMPILER_OPTION_HLSL_SHADER_MODEL, 60));
            check(context, spvc_compiler_options_set_bool(hlslOptions, SPVC_COMPILER_OPTION_HLSL_USE_ENTRY_POINT_NAME, true));
            if (vertex && expandPoints)
                check(context, spvc_compiler_options_set_bool(hlslOptions, SPVC_COMPILER_OPTION_HLSL_POINT_SIZE_COMPAT, true));
            check(context, spvc_compiler_install_compiler_options(cross, hlslOptions));
            check(context, spvc_compiler_rename_entry_point(cross, "main", "RnMain", vertex ? SpvExecutionModelVertex : SpvExecutionModelFragment));
            check(context, spvc_compiler_create_shader_resources(cross, out));
            long resources = out.get(0);
            var count = stack.callocPointer(1);
            if (vertex) {
                for (var attr : list(context, resources, SPVC_RESOURCE_TYPE_STAGE_INPUT, out, count)) {
                    int location = spvc_compiler_get_decoration(cross, attr.id(), SpvDecorationLocation);
                    attributes.put(location, attr.nameString());
                }
                spvc_compiler_update_active_builtins(cross);
                vertexBase = spvc_compiler_has_active_builtin(cross, SpvBuiltInVertexIndex, SpvStorageClassInput);
                instanceBase = spvc_compiler_has_active_builtin(cross, SpvBuiltInInstanceIndex, SpvStorageClassInput);
            }
            matrixStrides.clear();
            for (var block : list(context, resources, SPVC_RESOURCE_TYPE_UNIFORM_BUFFER, out, count)) {
                String name = block.nameString();
                int index = index(name);
                String alias = "RnBlock" + index;
                uniforms.put(alias, new Uniform(name, "ubo", null));
                reflectBlock(cross, block, alias);
                blockBytes.merge(alias, blockSize(context, cross, block, out), Math::max);
            }
            for (var push : list(context, resources, SPVC_RESOURCE_TYPE_PUSH_CONSTANT, out, count)) {
                reflectBlock(cross, push, "RnPush");
                pushBytes = Math.max(pushBytes, blockSize(context, cross, push, out));
                blockBytes.put("RnPush", pushBytes);
            }
            var declared = BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts());
            for (var image : list(context, resources, SPVC_RESOURCE_TYPE_SAMPLED_IMAGE, out, count)) {
                String name = image.nameString();
                int index = index(name);
                String alias = "RnTexture" + index;
                var type = spvc_compiler_get_type_handle(cross, image.type_id());
                String shape = switch (spvc_type_get_image_dimension(type)) {
                    case SpvDim2D -> "sampler2D";
                    case SpvDimCube -> "samplerCube";
                    case SpvDimBuffer -> "samplerBuffer";
                    default -> throw new IllegalArgumentException("Unsupported GLSL texture dimension for " + name);
                };
                if (spvc_type_get_image_arrayed(type) || spvc_type_get_num_array_dimensions(type) != 0)
                    throw new IllegalArgumentException("Unsupported GLSL texture array " + name);
                String format = null;
                if (shape.equals("samplerBuffer")) {
                    var binding = declared.stream().filter(u -> u.name().equals(name) && u.type() == UniformType.TEXEL_BUFFER).findFirst().orElseThrow(() -> new IllegalArgumentException("Missing texel buffer format for " + name));
                    format = binding.gpuFormat().name();
                }
                var hint = new Uniform(name, shape, format);
                var previous = uniforms.put(alias, hint);
                if (previous != null && !previous.equals(hint))
                    throw new IllegalArgumentException("Incompatible stage declarations for " + name);
                spvc_compiler_set_name(cross, image.id(), alias);
                spvc_compiler_set_decoration(cross, image.id(), SpvDecorationDescriptorSet, 2);
                spvc_compiler_set_decoration(cross, image.id(), SpvDecorationBinding, index * 2);
            }
            check(context, spvc_compiler_compile(cross, out));
            return wrap(MemoryUtil.memUTF8(out.get(0)), vertex);
        } finally {
            if (context != 0)
                spvc_context_destroy(context);
            if (result != 0)
                shaderc_result_release(result);
            if (options != 0)
                shaderc_compile_options_release(options);
            if (compiler != 0)
                shaderc_compiler_release(compiler);
            MemoryUtil.memFree(source);
        }
    }

    private int index(String name) {
        return indices.computeIfAbsent(name, k -> indices.size());
    }
    private void reflectBlock(long cross, SpvcReflectedResource block, String name) {
        int id = block.base_type_id();
        long type = spvc_compiler_get_type_handle(cross, id);
        var strides = new HashMap<Integer, Integer>();
        for (int i = 0; i < spvc_type_get_num_member_types(type); ++i) {
            int stride = spvc_compiler_get_member_decoration(cross, id, i, SpvDecorationMatrixStride);
            if (stride == 0)
                continue;
            int offset = spvc_compiler_get_member_decoration(cross, id, i, SpvDecorationOffset);
            strides.put(offset / 4, stride / 4);
        }
        matrixStrides.put(name, strides);
        matrixStrides.put(name + "Instance", strides);
        spvc_compiler_set_name(cross, block.base_type_id(), name);
        spvc_compiler_set_name(cross, block.id(), name + "Instance");
    }
    private static int blockSize(long ctx, long cross, SpvcReflectedResource block, PointerBuffer out) {
        check(ctx, spvc_compiler_get_declared_struct_size(cross, spvc_compiler_get_type_handle(cross, block.base_type_id()), out));
        return Math.toIntExact(out.get(0));
    }
    private static SpvcReflectedResource.Buffer list(long ctx, long resources, int kind, PointerBuffer out, PointerBuffer count) {
        check(ctx, spvc_resources_get_resource_list_for_type(resources, kind, out, count));
        return SpvcReflectedResource.create(out.get(0), Math.toIntExact(count.get(0)));
    }
    private static void check(long context, int result) {
        if (result != SPVC_SUCCESS)
            throw new IllegalArgumentException("SPIRV-Cross " + result + (context == 0 ? "" : " " + spvc_context_get_last_error_string(context)));
    }

    private String wrap(String hlsl, boolean vertex) {
        if (!vertex) {
            var input = PIXEL_INPUT.matcher(hlsl);
            if (input.find())
                VARYING.matcher(input.group(1)).results().forEach(m -> fragmentInputs.add(m.group(1)));
        }
        var undef = new StringBuilder();
        hlsl = BLOCK.matcher(hlsl).replaceAll(m -> Matcher.quoteReplacement(members(m.group(1), m.group(2), undef)));
        var images = IMAGE.matcher(hlsl);
        while (images.find()) {
            String type = images.group(1), emitted = images.group(2);
            String name = emitted, samplerSuffix = "_sampler";
            boolean sampler = type.equals("SamplerState");
            if (sampler && emitted.startsWith("_") && emitted.endsWith(samplerSuffix))
                name = emitted.substring(1, emitted.length() - samplerSuffix.length());
            var hint = uniforms.get(name);
            if (hint == null)
                throw new IllegalArgumentException("Unrecognized HLSL resource " + emitted);
            int slot = 2 * indices.get(hint.name()) + (sampler ? 1 : 0);
            String id = sampler ? name + "State" : name;
            String annotation = type.startsWith("Buffer<") ? texelAnnotation(type, hint.format()) : "";
            String declaration = annotation + "VK_BINDING(" + slot + ",2) " + type + " " + id + " : register(" + (sampler ? "s" : "t") + slot + ",space2);";
            String prior = globals.putIfAbsent(id, declaration);
            if (prior != null && !prior.equals(declaration))
                throw new IllegalArgumentException("Conflicting GLSL resources " + hint.name());
        }
        hlsl = images.replaceAll("").replaceAll("\\b_(RnTexture\\d+)_sampler\\b", "$1State");
        if (vertex) {
            if (vertexBase)
                hlsl = addBase(hlsl, "gl_VertexIndex", "RnFirstVertex");
            if (instanceBase)
                hlsl = addBase(hlsl, "gl_InstanceIndex", "RnFirstInstance");
        } else {
            hlsl = hlsl.replace("gl_FragCoord.w = 1.0 / gl_FragCoord.w;", "\n#ifndef __spirv__\n    gl_FragCoord.w = 1.0 / gl_FragCoord.w;\n#endif\n");
        }
        var signature = ENTRY.matcher(hlsl);
        if (!signature.find())
            throw new IllegalArgumentException("Missing SPIRV-Cross stage entry");
        String scope = vertex ? "RnVertex" : "RnPixel";
        String result = signature.group(1), arg = signature.group(2).isBlank() ? "" : scope + "::SPIRV_Cross_Input input";
        String call = scope + "::RnMain(" + (arg.isEmpty() ? "" : "input") + ")";
        String expand = "";
        if (vertex && expandPoints) {
            String globalsBlock = "RnBlock" + index("Globals");
            uniforms.putIfAbsent(globalsBlock, new Uniform("Globals", "ubo", null));
            blockBytes.merge(globalsBlock, 40, Math::max);
            String size = hlsl.contains("static float gl_PointSize;") ? scope + "::gl_PointSize" : "1.0";
            arg += (arg.isEmpty() ? "" : ", ") + "uint corner : SV_VertexID";
            expand = "static const float2 corners[6] = {float2(-1,-1),float2(1,-1),float2(1,1),float2(1,1),float2(-1,1),float2(-1,-1)};\n"
                     + "output.gl_Position.xy += corners[corner % 6] * (" + size + " / asfloat(Raw" + globalsBlock + "[2].xy)) * output.gl_Position.w;\n";
        }
        String body;
        String returnType = result.equals("void") ? result : scope + "::" + result;
        var linked = new StringBuilder();
        if (vertex) {
            // DXC packs the two stage signatures independently. Producer-only varyings can shift SV_Position and live TEXCOORDs.
            var output = VERTEX_OUTPUT.matcher(hlsl);
            if (!output.find())
                throw new IllegalArgumentException("Missing SPIRV-Cross vertex output");
            var copies = new StringBuilder();
            linked.append("struct RnLinkedOutput {\n");
            for (String declaration : output.group(1).split(";")) {
                if (declaration.isBlank())
                    continue;
                var field = OUTPUT_FIELD.matcher(declaration + ";");
                if (!field.find())
                    throw new IllegalArgumentException("Unsupported SPIRV-Cross output " + declaration);
                if (field.group(2).startsWith("TEXCOORD") && !fragmentInputs.contains(field.group(2)))
                    continue;
                linked.append(declaration.strip()).append(";\n");
                copies.append("linked.").append(field.group(1)).append(" = output.").append(field.group(1)).append(";\n");
            }
            linked.append("};\n");
            returnType = scope + "::RnLinkedOutput";
            body = "auto output = " + call + ";\n" + expand + "#ifndef __spirv__\noutput.gl_Position.y = -output.gl_Position.y;\n#endif\n" + returnType + " linked;\n" + copies + "return linked;";
        } else {
            body = (result.equals("void") ? "" : "return ") + call + ";";
        }
        return "namespace " + scope + " {\n" + hlsl + "\n" + linked + "}\n" + undef + "[shader(\"" + (vertex ? "vertex" : "pixel") + "\")] " + returnType + (vertex ? " VSMain(" : " PSMain(") + arg + ") {\n" + body + "\n}\n";
    }

    private static String withResidentVisibility(String vs, int location) {
        var input = PIXEL_INPUT.matcher(vs);
        if (!input.find())
            throw new IllegalArgumentException("Missing multidraw vertex input");
        var field = Pattern.compile("(?m)^\\h*float (\\w+) : TEXCOORD" + location + ";").matcher(input.group(1));
        if (!field.find())
            throw new IllegalArgumentException("Expected float ChunkVisibility");
        var member = "stage_input." + field.group(1);
        var type = "#ifdef RN_RESIDENT_TERRAIN\nuint " + field.group(1) + " : TEXCOORD" + location + ";\n#else\n" + field.group() + "\n#endif";
        var replaced = vs.substring(0, input.start(1)) + field.replaceFirst(Matcher.quoteReplacement(type)) + vs.substring(input.end(1));
        String read = "= " + member + ";";
        if (!replaced.contains(read))
            throw new IllegalArgumentException("Missing multidraw visibility assignment");
        return """
            #ifdef RN_RESIDENT_TERRAIN
            VK_BINDING(0,0) cbuffer RnTerrainFrame : register(b0,space0) { uint4 RnFade : packoffset(c13); };
            float RnVisibility(uint start) {
                if (start == 0 || RnFade.x == 0 || RnFade.y == 0) return 1;
                uint elapsed = RnFade.x > start ? RnFade.x - start : 0;
                return elapsed >= RnFade.y ? 1 : saturate(float(elapsed) * asfloat(RnFade.z));
            }
            #define RN_VISIBILITY(x) RnVisibility(x)
            #else
            #define RN_VISIBILITY(x) (x)
            #endif
            """ + replaced.replace(read, "= RN_VISIBILITY(" + member + ");") + "\n#undef RN_VISIBILITY\n";
    }

    private static String addBase(String source, String builtin, String base) {
        var assignment = Pattern.compile("\\b" + builtin + "\\s*=\\s*[^;]*stage_input\\." + builtin + "[^;]*;").matcher(source);
        if (!assignment.find())
            throw new IllegalArgumentException("Missing SPIRV-Cross input for " + builtin);
        String logical = builtin.equals("gl_VertexIndex") ? "RnTerrainVertex(uint(gl_VertexIndex), stage_input.rnDrawIds)" : "stage_input.rnDrawIds.x";
        return assignment.replaceFirst(Matcher.quoteReplacement(assignment.group() + "\n#ifdef RN_RESIDENT_TERRAIN\n" + builtin + " = int(" + logical +
                                                                ");\n#elif !defined(__spirv__)\n" + builtin + " += int(" + base + ");\n#endif\n"));
    }

    private String members(String name, String body, StringBuilder undef) {
        String raw = name.equals("RnPush") || name.equals("RnPushInstance") ? "RnPush.raw" : "Raw" + name;
        var macros = new StringBuilder();
        var members = MEMBER.matcher(body);
        int end = 0;
        while (members.find()) {
            if (!body.substring(end, members.start()).isBlank())
                throw new IllegalArgumentException("Unsupported HLSL block member in " + name);
            end = members.end();
            String scalar = members.group(2), member = members.group(5);
            int rows = members.group(3) == null ? 1 : Integer.parseInt(members.group(3));
            int columns = members.group(4) == null ? 1 : Integer.parseInt(members.group(4));
            int first = Integer.parseInt(members.group(6)), offset = members.group(7) == null ? 0 : "xyzw".indexOf(members.group(7));
            String cast = scalar.equals("float") ? "asfloat" : scalar.equals("int") ? "asint"
                                                                                    : "";
            String expression;
            if (columns == 1)
                expression = word(raw, first, offset, rows, cast);
            else {
                boolean rowMajor = "row_major".equals(members.group(1));
                int vectors = rowMajor ? rows : columns, width = rowMajor ? columns : rows;
                var parts = new ArrayList<String>(vectors);
                int start = 4 * first + offset;
                int stride = matrixStrides.getOrDefault(name, Map.of()).getOrDefault(start, 4);
                for (int i = 0; i < vectors; ++i) {
                    int index = start + i * stride;
                    parts.add(word(raw, index / 4, index % 4, width, cast));
                }
                expression = scalar + vectors + "x" + width + "(" + String.join(",", parts) + ")";
                if (!rowMajor)
                    expression = "transpose(" + expression + ")";
            }
            macros.append("#define ").append(member).append(" (").append(expression).append(")\n");
            undef.append("#undef ").append(member).append('\n');
        }
        if (end == 0 || !body.substring(end).isBlank())
            throw new IllegalArgumentException("Unsupported HLSL constant layout in " + name);
        return macros.toString();
    }
    private static String word(String raw, int row, int offset, int width, String cast) {
        String field = raw + "[" + row + "]" + (width == 4 ? "" : "."
                                                                      + "xyzw".substring(offset, offset + width));
        return cast.isEmpty() ? field : cast + "(" + field + ")";
    }
    private static String texelAnnotation(String type, String format) {
        var match = TEXEL_FORMAT.matcher(format);
        if (!match.matches())
            throw new IllegalArgumentException("Unsupported texel format " + format);
        String bits = match.group(2), encoding = match.group(3);
        String scalar = encoding.equals("SINT") ? "int" : encoding.equals("UINT") ? "uint"
                                                                                  : "float";
        if (!type.startsWith("Buffer<" + scalar) || (bits.equals("32") && encoding.endsWith("NORM")) || (bits.equals("8") && encoding.equals("FLOAT")))
            throw new IllegalArgumentException("Incompatible texel buffer " + type + " and " + format);
        String suffix = switch (encoding) { case "SINT" -> "i"; case "UINT" -> "ui"; case "FLOAT" -> "f"; case "SNORM" -> "_snorm"; default -> ""; };
        return "VK_IMAGE_FORMAT(\"" + match.group(1).toLowerCase(Locale.ROOT) + bits + suffix + "\") ";
    }
}
