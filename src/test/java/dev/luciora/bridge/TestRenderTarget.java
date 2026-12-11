package dev.luciora.bridge;

import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.pipeline.RenderPassLayout;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import java.util.OptionalDouble;
import java.util.function.Supplier;
import org.joml.Vector4f;
import org.joml.Vector4fc;

/** Builds a single-subpass fixture from its actual texture formats. */
public final class TestRenderTarget {
    private final Supplier<String> label;
    private final List<RenderPassDescriptor.Attachment> attachments = new ArrayList<>();
    private final RenderPassLayout.Builder layout;
    private final RenderPassLayout.Builder.Subpass subpass;

    public TestRenderTarget(Supplier<String> label) {
        this.label = label;
        layout = RenderPassLayout.builder(label.get());
        subpass = layout.withSubpass(label.get());
    }

    public TestRenderTarget withColorAttachment(GpuTextureView view) {
        return withColorAttachment(view, Optional.empty());
    }

    public TestRenderTarget withColorAttachment(GpuTextureView view, Optional<? extends Vector4fc> clear) {
        subpass.withColorAttachment(layout.withAttachment(view.texture().getFormat()));
        attachments.add(new RenderPassDescriptor.Attachment(view, true, true,
            clear.map(value -> new RenderPassDescriptor.Attachment.ClearValue(value, 0, (byte)0)).orElse(null)));
        return this;
    }

    public TestRenderTarget withInputAttachment(int index, GpuTextureView view) {
        subpass.withInputAttachment(layout.withAttachment(view.texture().getFormat()), index);
        attachments.add(new RenderPassDescriptor.Attachment(view, true, true, null));
        return this;
    }

    public TestRenderTarget withDepthAttachment(GpuTextureView view) {
        return withDepthAttachment(view, OptionalDouble.empty());
    }

    public TestRenderTarget withDepthAttachment(GpuTextureView view, OptionalDouble clear) {
        subpass.withDepthAttachment(layout.withAttachment(view.texture().getFormat()));
        attachments.add(new RenderPassDescriptor.Attachment(view, true, true, clear.isPresent()
            ? new RenderPassDescriptor.Attachment.ClearValue(new Vector4f(), (float)clear.getAsDouble(), (byte)0) : null));
        return this;
    }

    public RenderPassDescriptor build() {
        return build(new RenderPass.RenderArea(attachments.getFirst().textureView()));
    }

    public RenderPassDescriptor build(RenderPass.RenderArea area) {
        var builder = RenderPassDescriptor.builder(label, layout.build());
        attachments.forEach(builder::withAttachment);
        return builder.build(area);
    }
}
