package dev.raynium.client.renderpearl;

import static org.lwjgl.util.shaderc.Shaderc.shaderc_compilation_status_success;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_into_preprocessed_text;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_options_add_macro_definition;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_options_initialize;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_options_release;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_options_set_include_callbacks;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compile_options_set_target_env;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compiler_initialize;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_compiler_release;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_env_version_vulkan_1_2;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_fragment_shader;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_result_get_bytes;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_result_get_compilation_status;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_result_get_error_message;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_result_release;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_target_env_vulkan;
import static org.lwjgl.util.shaderc.Shaderc.shaderc_vertex_shader;

import com.mojang.renderpearl.api.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.ShaderSource;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Map;
import java.util.Objects;
import java.util.TreeMap;
import java.util.concurrent.atomic.AtomicReference;
import net.minecraft.resources.Identifier;
import org.lwjgl.system.MemoryStack;
import org.lwjgl.system.MemoryUtil;
import org.lwjgl.util.shaderc.ShadercIncludeResolve;
import org.lwjgl.util.shaderc.ShadercIncludeResultRelease;

/** Runs the same GLSL include callbacks as MC and retains only the dependencies selected by preprocessing. */
record GlslInputs(String vertex, String fragment, Map<String, String> includes) {
    static GlslInputs preprocess(RenderPipeline pipeline, ShaderSource source, String vertex, String fragment) {
        if (vertex == null || fragment == null)
            throw new IllegalArgumentException("Missing GLSL stage for " + pipeline.getLocation());
        var includes = new TreeMap<String, String>();
        var includeFailure = new AtomicReference<RuntimeException>();
        try (var missing = ShaderSource.CachedIncludeSource.createError("Missing or recursive GLSL include");
             var resolve = ShadercIncludeResolve.create((user, request, kind, from, depth) -> {
                 var id = Identifier.tryParse(MemoryUtil.memUTF8(request));
                 if (id == null || depth > 128)
                     return missing.includeResultPtr();
                 try {
                     var entry = source.getInclude(id);
                     if (entry == null)
                         return missing.includeResultPtr();
                     includes.computeIfAbsent(id.toString(), unused -> RayniumPrograms.digest(RayniumPrograms.includeText(entry)));
                     return entry.includeResultPtr();
                 } catch (RuntimeException failure) {
                     includeFailure.compareAndSet(null, failure);
                     return missing.includeResultPtr();
                 }
             });
             var release = ShadercIncludeResultRelease.create((user, result) -> {})) {
            long compiler = 0, options = 0;
            try {
                compiler = shaderc_compiler_initialize();
                options = shaderc_compile_options_initialize();
                requireCompiler(compiler, options);
                shaderc_compile_options_set_target_env(options, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_2);
                shaderc_compile_options_set_include_callbacks(options, resolve, release, 0);
                shaderc_compile_options_add_macro_definition(options, "RENDERPEARL_DEPTH_IS_ZERO_TO_ONE", "");
                var defines = pipeline.getShaderDefines();
                for (String flag : defines.flags())
                    shaderc_compile_options_add_macro_definition(options, flag, "");
                for (var entry : defines.values().entrySet())
                    shaderc_compile_options_add_macro_definition(options, entry.getKey(), entry.getValue());
                String vs = preprocess(compiler, options, vertex, shaderc_vertex_shader, pipeline.getShaders().get(ShaderType.VERTEX));
                String fs = preprocess(compiler, options, fragment, shaderc_fragment_shader, pipeline.getShaders().get(ShaderType.FRAGMENT));
                return new GlslInputs(vs, fs, Map.copyOf(includes));
            } catch (RuntimeException failure) {
                if (includeFailure.get() != null)
                    throw new IllegalArgumentException("Could not read GLSL include", includeFailure.get());
                throw failure;
            } finally {
                if (options != 0)
                    shaderc_compile_options_release(options);
                if (compiler != 0)
                    shaderc_compiler_release(compiler);
            }
        }
    }

    private static String preprocess(long compiler, long options, String source, int stage, Identifier name) {
        ByteBuffer text = MemoryUtil.memUTF8(source, false);
        try (var stack = MemoryStack.stackPush()) {
            long result = shaderc_compile_into_preprocessed_text(compiler, text, stage, stack.UTF8(name.toString()), stack.UTF8("main"), options);
            try {
                return StandardCharsets.UTF_8.decode(resultBytes(result)).toString();
            } finally {
                if (result != 0)
                    shaderc_result_release(result);
            }
        } finally {
            MemoryUtil.memFree(text);
        }
    }

    static void requireCompiler(long compiler, long options) {
        if (compiler == 0 || options == 0)
            throw new IllegalStateException("Cannot initialize shaderc");
    }
    static ByteBuffer resultBytes(long result) {
        if (result == 0)
            throw new IllegalStateException("shaderc returned no result");
        if (shaderc_result_get_compilation_status(result) != shaderc_compilation_status_success)
            throw new IllegalArgumentException(shaderc_result_get_error_message(result));
        return Objects.requireNonNull(shaderc_result_get_bytes(result));
    }
}
