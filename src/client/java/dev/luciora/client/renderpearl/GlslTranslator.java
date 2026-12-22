package dev.luciora.client.renderpearl;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.BindGroupLayout;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.UniformType;
import dev.luciora.client.rhi.NativeEnvironment;
import dev.luciora.client.rhi.NativeProgram;
import dev.luciora.client.rhi.ProgramInterface;
import dev.luciora.client.renderpearl.ShaderVariantRoutes.Uniform;
import dev.luciora.client.renderpearl.spirv.SpirvPipelineTransformer;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import org.lwjgl.util.shaderc.Shaderc;

final class GlslTranslator {
    static final String MODE = "luciora:immediate";
    static final String COMPAT_MODE = "luciora:vanilla_compat";
    static final long RESIDENT_MASK = 1;
    static final String VARIANT = "Default";
    static final String LOGICAL_DRAW = "LcTerrainDraw";
    record Interface(Map<Integer, String> attributes, Map<String, Uniform> uniforms, boolean vertexBase, boolean instanceBase, int pushBytes, boolean resident, Map<Integer, String> residentAttributes, Map<String, Uniform> residentUniforms) {
        LucioraPrograms.Program program(String shader, NativeProgram pack, NativeEnvironment.Backend backend, String mode, long mask) {
            var iface = pack.shaderInterface(shader, mode, mask, VARIANT, backend);
            var names = attributes;
            var resources = uniforms;
            if (mask == RESIDENT_MASK && COMPAT_MODE.equals(mode)) {
                names = residentAttributes;
                resources = residentUniforms;
                var bindings = iface.bindings().stream().filter(b -> !b.name().equals("LcTerrainParams") && !b.name().equals("LcOriginalQuads") && !b.name().equals("LcPackedTerrain")).toList();
                iface = new ProgramInterface(iface.stages(), iface.vertices(), bindings, iface.constants(), iface.d3d12DrawBases());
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
    record Result(SpirvPipelineTransformer.Program ordinary, SpirvPipelineTransformer.Program resident, Interface hints) {}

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

    static Result translate(GlslInputs inputs, RenderPipeline pipeline, boolean terrain) {
        var vs = compile(inputs.vertex(), pipeline.getShaders().get(ShaderType.VERTEX).toString(), true);
        var fs = compile(inputs.fragment(), pipeline.getShaders().get(ShaderType.FRAGMENT).toString(), false);
        var indices = SpirvPipelineTransformer.inputAttachments(fs);
        var texels = new TreeMap<String, String>();
        for (var u : BindGroupLayout.flattenUniforms(pipeline.getBindGroupLayouts()))
            if (u.type() == UniformType.TEXEL_BUFFER)
                texels.put(u.name(), u.gpuFormat().name());
        boolean points = pipeline.getPrimitiveTopology() == PrimitiveTopology.POINTS;
        var layout = points ? pointLayout(pipeline) : List.<SpirvPipelineTransformer.Attribute>of();
        boolean vanillaTerrain = pipeline.getShaders().get(ShaderType.VERTEX).toString().equals("minecraft:core/terrain")
                && pipeline.getLocation().getNamespace().equals("minecraft");
        var main = SpirvPipelineTransformer.transform(vs, fs, texels, layout, points, false, vanillaTerrain);
        var mode = InstanceShader.mode(pipeline);
        String adapted = mode == null ? null : InstanceShader.adapt(inputs.vertex(), mode);
        boolean resident = terrain || adapted != null;
        var companion = adapted != null ? SpirvPipelineTransformer.transform(compile(adapted, "instances", true),
                fs, texels, layout, false, false, false) : terrain
                ? SpirvPipelineTransformer.transform(vs, fs, texels, layout, points, true, false) : null;
        return new Result(main, companion,
            new Interface(new TreeMap<>(main.attributes()), uniforms(main, indices), resident && companion.vertexIndex(),
                          resident && companion.instanceIndex(), main.pushBytes(), resident,
                          resident ? new TreeMap<>(companion.attributes()) : Map.of(), resident ? uniforms(companion, indices) : Map.of()));
    }

    private static Map<String, Uniform> uniforms(SpirvPipelineTransformer.Program program, Map<String, Integer> indices) {
        var uniforms = new TreeMap<String, Uniform>();
        program.bindings().forEach((alias, b) -> uniforms.put(alias, new Uniform(b.name(), b.type(), b.format(), indices.get(b.name()))));
        return uniforms;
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
}
