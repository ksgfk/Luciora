package dev.raynium.client.renderpearl;

import com.mojang.blaze3d.pipeline.RenderTarget;
import com.mojang.blaze3d.resource.RenderTargetDescriptor;

/** A Minecraft view of attachments whose storage is allocated by the current native render graph. */
public final class WorldFrameTarget extends RenderTarget {
    boolean matches(RenderTargetDescriptor descriptor) {
        return width == descriptor.width() && height == descriptor.height() &&
            colorFormat == (descriptor.color() == null ? null : descriptor.color().format()) &&
            depthFormat == (descriptor.depth() == null ? null : descriptor.depth().format());
    }

    WorldFrameTarget(String name, RenderTargetDescriptor descriptor, RayniumGpuDevice device) {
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
            release();
            throw failure;
        }
    }

    // Owned by the device, including in hosts without a global RenderSystem.
    void release() {
        if (colorTextureView != null)
            colorTextureView.close();
        if (depthTextureView != null)
            depthTextureView.close();
        if (colorTexture != null)
            colorTexture.close();
        if (depthTexture != null)
            depthTexture.close();
        colorTextureView = depthTextureView = null;
        colorTexture = depthTexture = null;
    }
}
