package dev.raynium.client.renderpearl;

import com.mojang.renderpearl.api.commands.GpuQueryPool;
import com.mojang.renderpearl.api.commands.RenderPass.RenderArea;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.CompiledRenderPipeline;
import com.mojang.renderpearl.frontend.FrontendRenderPass;
import com.mojang.renderpearl.frontend.FrontendRenderPipeline;
import it.unimi.dsi.fastutil.objects.ObjectArrayList;
import java.util.Arrays;
import java.util.Optional;
import java.util.function.Consumer;
import org.joml.Vector4fc;

/** Uses RenderPearl's normal draw validation and uniform replay, before a world pass has physical attachments. */
final class WorldCollectorRenderPass extends FrontendRenderPass {
    private final ObjectArrayList<RenderPassDescriptor.Attachment<Optional<Vector4fc>>> colorSlots;
    private RenderArea area;
    private Consumer<Boolean> onClosed;

    WorldCollectorRenderPass(RayniumRenderPassBackend recorder, RayniumGpuDeviceBackend device) {
        this(recorder, device, new ObjectArrayList<>());
    }

    private WorldCollectorRenderPass(RayniumRenderPassBackend recorder, RayniumGpuDeviceBackend device,
                                     ObjectArrayList<RenderPassDescriptor.Attachment<Optional<Vector4fc>>> slots) {
        super(recorder, device, slots, true, () -> {}, null);
        colorSlots = slots;
        isClosed = true;
    }

    void open(RenderArea area, Consumer<Boolean> onClosed) {
        this.area = area;
        this.onClosed = onClosed;
        isClosed = false;
    }

    @Override
    public void close() {
        if (isClosed) return;
        boolean valid = false;
        try {
            super.close();
            valid = true;
        } finally {
            if (onClosed != null) onClosed.accept(valid);
        }
    }

    void reset() {
        isClosed = true;
        area = null;
        onClosed = null;
        uniforms.clear();
        Arrays.fill(vertexBuffers, null);
        indexBuffer = null;
        boundPipeline = null;
        pushedDebugGroups = 0;
        constantsPushed = false;
        colorSlots.clear();
    }

    @Override
    public void setPipeline(CompiledRenderPipeline pipeline) {
        if (isClosed) throw new IllegalStateException("World draw collection is closed");
        if (pipeline instanceof FrontendRenderPipeline compiled) colorSlots.size(compiled.colorTargetStates().size());
        super.setPipeline(pipeline);
    }

    @Override
    public void enableScissor(int x, int y, int width, int height) {
        if (isClosed || width <= 0 || height <= 0 || x < area.x() || y < area.y() ||
            (long)x + width > (long)area.x() + area.width() || (long)y + height > (long)area.y() + area.height())
            throw new IllegalArgumentException("Scissor outside world render area");
        backend.enableScissor(x, y, width, height);
    }

    @Override
    public void writeTimestamp(GpuQueryPool pool, int index) {
        throw new UnsupportedOperationException("A GPU timestamp must be recorded at a specific execution of a world draw stream");
    }
}
