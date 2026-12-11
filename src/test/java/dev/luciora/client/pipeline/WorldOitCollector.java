package dev.luciora.client.pipeline;

import com.mojang.renderpearl.api.commands.RenderPass;
import com.mojang.renderpearl.api.commands.RenderPassDescriptor;
import com.mojang.renderpearl.api.textures.GpuTextureView;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.renderpearl.WorldFrameData;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.function.BiConsumer;
import java.util.function.Consumer;
import net.minecraft.client.renderer.RenderPassLayouts;
import net.minecraft.client.renderer.oit.OitStage;
import org.joml.Matrix4f;

public final class WorldOitCollector {
    private WorldOitCollector() {}

    public static WorldFrameData view(Matrix4f projection, int flags) {
        return destination -> {
            var bytes = destination.fill((byte)0).asByteBuffer().order(ByteOrder.nativeOrder());
            projection.get(0, bytes);
            var identity = new Matrix4f();
            identity.get(64, bytes);
            identity.get(128, bytes);
            bytes.putInt(204, flags);
            bytes.putFloat(240, 100).putFloat(244, 200).putFloat(248, 100).putFloat(252, 200);
        };
    }

    public static void record(LucioraGpuDevice device, RenderPassDescriptor main,
                              Consumer<RenderPass> defaults, BiConsumer<OitStage, RenderPass> geometry) {
        var layout = RenderPassLayouts.OIT;
        var descriptor = RenderPassDescriptor.builder(layout);
        main.attachments().forEach(descriptor::withAttachment);
        var locals = new ArrayList<GpuTextureView>();
        var area = main.renderArea();
        for (int i = main.attachments().size(); i < layout.attachmentFormats().size(); ++i) {
            var view = new WorldFrameData.StageView("OIT " + i, layout.attachmentFormats().get(i), area.width(), area.height());
            descriptor.withAttachment(view);
            locals.add(view);
        }
        try (var pass = device.openWorldStage(descriptor.build(area))) {
            defaults.accept(pass);
            pass.setUniform("DepthBoundsSampler", locals.get(0));
            pass.setUniform("Bins0", locals.get(2));
            pass.setUniform("Bins1", locals.get(3));
            for (var stage : OitStage.values()) {
                geometry.accept(stage, pass);
                pass.nextSubpass();
                if (stage == OitStage.DEPTH_BOUNDS) {
                    pass.setUniform("DepthBoundsSampler", locals.get(1));
                    pass.nextSubpass();
                }
            }
        }
    }
}
