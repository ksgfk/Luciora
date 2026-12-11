package dev.luciora.client.renderpearl;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import dev.luciora.bridge.NativeEnvironment;
import dev.luciora.bridge.NativeShaderPack;
import dev.luciora.bridge.SrpShaderInterface;
import dev.luciora.client.renderpearl.ShaderVariantRoutes.Uniform;
import dev.luciora.client.renderpearl.spirv.SpirvPipelineTransformer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.regex.Pattern;
import org.lwjgl.system.MemoryStack;
import org.lwjgl.system.MemoryUtil;
import org.lwjgl.util.shaderc.Shaderc;
import org.lwjgl.util.spvc.Spv;
import org.lwjgl.util.spvc.Spvc;

final class GlslTranslator {
    static final String MODE = "luciora:immediate";
    static final String COMPAT_MODE = "luciora:vanilla_compat";
    static final long RESIDENT_MASK = 1;
    static final long LINEAR_WORLD_MASK = 1L << 31;
    static final String VARIANT = "Default";
    static final String LOGICAL_DRAW = "LcTerrainDraw";
    record Interface(Map<Integer, String> attributes, Map<String, Uniform> uniforms, boolean vertexBase, boolean instanceBase, int pushBytes, boolean resident, Map<Integer, String> residentAttributes, Map<String, Uniform> residentUniforms) {
        LucioraPrograms.Program program(String shader, NativeShaderPack pack, NativeEnvironment.Backend backend, String mode, long mask) {
            var iface = pack.shaderInterface(shader, mode, mask, VARIANT, backend);
            var names = attributes;
            var resources = uniforms;
            if (mask == RESIDENT_MASK && COMPAT_MODE.equals(mode)) {
                names = residentAttributes;
                resources = residentUniforms;
                var bindings = iface.bindings().stream().filter(b -> !b.name().equals("LcTerrainFrame") && !b.name().equals("LcOriginalQuads")).toList();
                iface = new SrpShaderInterface(iface.stages(), iface.vertices(), bindings, iface.constants(), iface.d3d12DrawBases());
                if (vertexBase || instanceBase) {
                    names = new HashMap<>(names);
                    if (names.put(6, LOGICAL_DRAW) != null)
                        throw new IllegalArgumentException("Unexpected multidraw vertex location 6");
                }
            }
            var routes = ShaderVariantRoutes.resolve(iface, names, resources);
            if (routes.pushBytes() > 0 && (pushBytes <= 0 || pushBytes > routes.pushBytes()))
                throw new IllegalArgumentException("Incompatible GLSL push constant size");
            return new LucioraPrograms.Program(VARIANT, routes.inputs(), routes.resources(), routes.pushBytes() == 0 ? 0 : pushBytes, null,
                                               new LucioraPrograms.MaterialPass(shader, mode, mask));
        }
    }
    record Sources(String hlsl, byte[] vertex, byte[] fragment) {}
    record Result(Sources ordinary, Sources resident, Sources linear, Sources linearResident, Interface hints) {}

    static List<SpirvPipelineTransformer.Attribute> pointLayout(RenderPipeline pipeline) {
        var result = new ArrayList<SpirvPipelineTransformer.Attribute>();
        var bindings = pipeline.getVertexFormatBindings();
        for (int slot = 0; slot < bindings.size(); slot++) {
            var format = bindings.get(slot);
            if (format == null)
                continue;
            for (var element : format.getElements()) {
                var gpu = element.format();
                String component = gpu.componentType().name();
                int separator = component.lastIndexOf('_');
                result.add(new SpirvPipelineTransformer.Attribute(element.name(), slot, format.getVertexSize(), format.getStepRate() != 0,
                                                                  element.offset(),
                                                                  separator < 0 ? component : component.substring(0, separator),
                                                                  gpu.blockSize() * 8 / gpu.componentCount(), gpu.componentCount()));
            }
        }
        return List.copyOf(result);
    }

    static final Pattern INPUT_ATTACHMENT = Pattern.compile(
        "layout\\s*\\(\\s*input_attachment_index\\s*=\\s*(\\d+)\\s*\\)\\s*uniform\\s+([iu]?)subpassInput\\s+(\\w+)\\s*;");
    private static final Pattern SUBPASS_LOAD = Pattern.compile("subpassLoad\\s*\\(\\s*(\\w+)\\s*\\)");

    static Result translate(GlslInputs inputs, RenderPipeline pipeline, boolean terrain) {
        var vs = compile(inputs.vertex(), pipeline.getShaders().get(ShaderType.VERTEX).toString(), true);
        var indices = new HashMap<String, Integer>();
        var declarations = INPUT_ATTACHMENT.matcher(inputs.fragment());
        String fragment = declarations.replaceAll(match -> {
            indices.put(match.group(3), Integer.parseInt(match.group(1)));
            return "uniform " + match.group(2) + "sampler2D " + match.group(3) + ";";
        });
        fragment = SUBPASS_LOAD.matcher(fragment).replaceAll("texelFetch($1, ivec2(gl_FragCoord.xy), 0)");
        var fs = compile(fragment, pipeline.getShaders().get(ShaderType.FRAGMENT).toString(), false);
        var texels = new TreeMap<String, String>();
        for (var u : BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts()))
            if (u.type() == UniformType.TEXEL_BUFFER)
                texels.put(u.name(), u.gpuFormat().name());
        boolean points = pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS;
        var layout = points ? pointLayout(pipeline) : List.<SpirvPipelineTransformer.Attribute>of();
        var main = SpirvPipelineTransformer.transform(vs, fs, texels, layout, points, false);
        boolean resident = terrain && main.pushBytes() == 0;
        var residentVs = resident ? compile(residentVertex(inputs.vertex()), pipeline.getLocation().toString(), true) : null;
        var companion = resident ? SpirvPipelineTransformer.transform(residentVs, fs, texels, layout, points, true) : null;
        return new Result(sources(main), resident ? sources(companion) : null,
            sources(SpirvPipelineTransformer.transform(vs, fs, texels, layout, points, false, true)),
            resident ? sources(SpirvPipelineTransformer.transform(residentVs, fs, texels, layout, points, true, true)) : null,
            new Interface(new TreeMap<>(main.attributes()), uniforms(main, indices), resident && companion.vertexIndex(),
                          resident && companion.instanceIndex(), main.pushBytes(), resident,
                          resident ? new TreeMap<>(companion.attributes()) : Map.of(), resident ? uniforms(companion, indices) : Map.of()));
    }

    private static Map<String, Uniform> uniforms(SpirvPipelineTransformer.Program program, Map<String, Integer> indices) {
        var uniforms = new TreeMap<String, Uniform>();
        program.bindings().forEach((alias, b) -> uniforms.put(alias, new Uniform(b.name(), b.type(), b.format(), indices.get(b.name()))));
        return uniforms;
    }

    private static String residentVertex(String source) {
        if (!source.contains("BufferStartOffsets"))
            return source;
        String layout = "layout\\s*\\(\\s*location\\s*=\\s*";
        return source.replaceAll(layout + "0\\s*\\)\\s*in\\s+ivec3\\s+ChunkPosition", "layout(location=4) in ivec3 ChunkPosition")
            .replaceAll(layout + "1\\s*\\)\\s*in\\s+float\\s+ChunkVisibility", "layout(location=5) in float ChunkVisibility")
            .replaceAll(layout + "2\\s*\\)\\s*in\\s+ivec2\\s+BufferStartOffsets\\s*;",
                        "layout(location=0) in vec3 Position; layout(location=1) in vec4 Color; layout(location=2) in vec2 UV0; layout(location=3) in ivec2 UV2;")
            .replaceAll("decodeVertex\\s*\\(\\s*TerrainVertexBuffer\\s*,\\s*BufferStartOffsets\\s*,\\s*gl_VertexIndex\\s*\\)",
                        "VertexData(Position, Color, UV0, vec2(UV2) / 255.0)");
    }

    static byte[] compile(String text, String name, boolean vertex) {
        long compiler = Shaderc.shaderc_compiler_initialize(), options = Shaderc.shaderc_compile_options_initialize(), result = 0;
        try {
            GlslInputs.requireCompiler(compiler, options);
            Shaderc.shaderc_compile_options_set_target_env(options, Shaderc.shaderc_target_env_vulkan, Shaderc.shaderc_env_version_vulkan_1_2);
            Shaderc.shaderc_compile_options_set_auto_bind_uniforms(options, true);
            Shaderc.shaderc_compile_options_set_generate_debug_info(options);
            Shaderc.shaderc_compile_options_set_optimization_level(options, Shaderc.shaderc_optimization_level_performance);
            result = Shaderc.shaderc_compile_into_spv(compiler, text, vertex ? Shaderc.shaderc_vertex_shader : Shaderc.shaderc_fragment_shader,
                                                      name, "main", options);
            var buffer = GlslInputs.resultBytes(result);
            var bytes = new byte[buffer.remaining()];
            buffer.get(bytes);
            return bytes;
        } finally {
            if (result != 0)
                Shaderc.shaderc_result_release(result);
            if (options != 0)
                Shaderc.shaderc_compile_options_release(options);
            if (compiler != 0)
                Shaderc.shaderc_compiler_release(compiler);
        }
    }
    private static void check(long context, int result) {
        if (result != Spvc.SPVC_SUCCESS)
            throw new IllegalArgumentException("SPIRV-Cross " + result +
                                               (context == 0 ? "" : " " + Spvc.spvc_context_get_last_error_string(context)));
    }
    static String hlsl(SpirvPipelineTransformer.Stage stage, boolean vertex) {
        long context = 0;
        var buffer = MemoryUtil.memAlloc(Math.max(stage.d3d().length, stage.vulkan().length)).order(ByteOrder.LITTLE_ENDIAN);
        try (var stack = MemoryStack.stackPush()) {
            var out = stack.callocPointer(1);
            check(0, Spvc.spvc_context_create(out));
            context = out.get(0);
            var vk = buffer.put(stage.vulkan()).flip().asIntBuffer();
            check(context, Spvc.spvc_context_parse_spirv(context, vk, vk.remaining(), out));
            var words = buffer.clear().put(stage.d3d()).flip().asIntBuffer();
            check(context, Spvc.spvc_context_parse_spirv(context, words, words.remaining(), out));
            check(context,
                  Spvc.spvc_context_create_compiler(context, Spvc.SPVC_BACKEND_HLSL, out.get(0), Spvc.SPVC_CAPTURE_MODE_TAKE_OWNERSHIP, out));
            long cross = out.get(0);
            check(context, Spvc.spvc_compiler_create_compiler_options(cross, out));
            long options = out.get(0);
            check(context, Spvc.spvc_compiler_options_set_uint(options, Spvc.SPVC_COMPILER_OPTION_HLSL_SHADER_MODEL, 60));
            check(context, Spvc.spvc_compiler_options_set_bool(options, Spvc.SPVC_COMPILER_OPTION_HLSL_USE_ENTRY_POINT_NAME, true));
            check(context, Spvc.spvc_compiler_install_compiler_options(cross, options));
            String entry = vertex ? "VSMain" : "PSMain";
            check(context, Spvc.spvc_compiler_rename_entry_point(cross, entry, "LcMain",
                                                                 vertex ? Spv.SpvExecutionModelVertex : Spv.SpvExecutionModelFragment));
            check(context, Spvc.spvc_compiler_compile(cross, out));
            return MemoryUtil.memUTF8(out.get(0));
        } finally {
            if (context != 0)
                Spvc.spvc_context_destroy(context);
            MemoryUtil.memFree(buffer);
        }
    }
    private static String entrySource(SpirvPipelineTransformer.Stage stage, boolean vertex) {
        String scope = vertex ? "LcVS" : "LcFS";
        String result = stage.output() ? "SPIRV_Cross_Output" : "void";
        String arg = stage.input() ? "SPIRV_Cross_Input input" : "";
        String stub =
            (stage.input() ? "struct SPIRV_Cross_Input { " + (vertex ? "uint value : SV_VertexID" : "float4 value : SV_Position") + "; };\n"
                           : "") +
            (stage.output() ? "struct SPIRV_Cross_Output { float4 value : " + (vertex ? "SV_Position" : "SV_Target0") + "; };\n" : "") + result +
            " LcMain(" + arg + ") { " + (stage.output() ? "return (SPIRV_Cross_Output)0;" : "") + " }\n";
        return "namespace " + scope + " {\n#if __SHADER_TARGET_STAGE == __SHADER_STAGE_" + (vertex ? "VERTEX" : "PIXEL") + "\n" +
            hlsl(stage, vertex) + "\n#else\n" + stub + "#endif\n}\n[shader(\"" + (vertex ? "vertex" : "pixel") + "\")] " +
            (stage.output() ? scope + "::" + result : "void") + " " + (vertex ? "VSMain" : "PSMain") + "(" +
            (stage.input() ? scope + "::" + arg : "") + ") { " + (stage.output() ? "return " : "") + scope + "::LcMain(" +
            (stage.input() ? "input" : "") + "); }\n";
    }
    private static Sources sources(SpirvPipelineTransformer.Program p) {
        String source = entrySource(p.vertex(), true) + entrySource(p.fragment(), false);
        return new Sources(source, p.vertex().vulkan(), p.fragment().vulkan());
    }
}
