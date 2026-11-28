package dev.raynium.client.pipeline;

import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.resource.RenderTargetDescriptor;
import dev.raynium.client.renderpearl.RayniumGpuDevice;

/** A Minecraft view of attachments whose storage is allocated by the current native render graph. */
public final class WorldFrameTarget extends RenderTarget {
    public WorldFrameTarget(String name, RenderTargetDescriptor descriptor, RayniumGpuDevice device) {
        super(name, descriptor.color() == null ? null : descriptor.color().format(), descriptor.depth() == null ? null : descriptor.depth().format());
        width = descriptor.width();
        height = descriptor.height();
        try {
            if (colorFormat != null) {
                colorTexture = device.nativeRenderer().createFrameAttachment(name, colorFormat, width, height);
                colorTextureView = device.createTextureView(colorTexture);
            }
            if (depthFormat != null) {
                depthTexture = device.nativeRenderer().createFrameAttachment(name, depthFormat, width, height);
                depthTextureView = device.createTextureView(depthTexture);
            }
        } catch (RuntimeException | Error failure) {
            destroyBuffers();
            throw failure;
        }
    }
}
