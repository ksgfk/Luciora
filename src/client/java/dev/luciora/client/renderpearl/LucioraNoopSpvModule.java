package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.pipeline.ShaderType;
import com.mojang.renderpearl.api.pipeline.SpvModule;
import java.nio.ByteBuffer;
import java.util.List;
import org.lwjgl.system.MemoryUtil;

final class LucioraNoopSpvModule implements SpvModule {
    private static final Reflection EMPTY = new Reflection() {
        @Override public List<InterfaceVariable> inputs() { return List.of(); }
        @Override public List<InterfaceVariable> outputs() { return List.of(); }
        @Override public List<Descriptor> descriptors(int type) { return List.of(); }
        @Override public List<Descriptor> descriptors() { return List.of(); }
        @Override public List<PushConstant> pushConstants() { return List.of(); }
    };

    private final String name;
    private final ShaderType type;
    private final String entryPoint;
    private ByteBuffer spv;

    LucioraNoopSpvModule(String name, ByteBuffer spv, ShaderType type, String entryPoint) {
        this.name = name;
        this.spv = spv;
        this.type = type;
        this.entryPoint = entryPoint;
    }

    @Override public String name() { return name; }
    @Override public ShaderType type() { return type; }
    @Override public String entryPoint() { return entryPoint; }
    @Override public ByteBuffer spv() { return spv; }
    @Override public Reflection reflect() { return EMPTY; }
    @Override public Reflection getReflectionInfoIfAvailable() { return EMPTY; }

    @Override public void close() {
        // GlslCompiler transfers its memCalloc allocation to the module.
        if (spv != null && spv.isDirect()) MemoryUtil.memFree(spv);
        spv = null;
    }
}
