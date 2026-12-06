package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.VertexConsumer;
import dev.luciora.client.world.ModelFastTrack;
import java.util.List;
import net.minecraft.client.renderer.StagedVertexBuffer;
import net.minecraft.client.renderer.feature.RenderTypeFeatureRenderer;
import net.minecraft.client.renderer.rendertype.PreparedRenderType;
import net.minecraft.client.renderer.rendertype.RenderType;
import org.jspecify.annotations.Nullable;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(RenderTypeFeatureRenderer.Group.class)
abstract class RenderTypeGroupMixin implements ModelFastTrack.GroupAccess {
    @Shadow
    @Final
    private boolean canReorder;
    @Shadow
    @Final
    private List<StagedVertexBuffer.Draw> draws;
    @Shadow
    @Final
    private List<PreparedRenderType> drawRenderTypes;
    @Shadow
    public abstract VertexConsumer getVertexBuilder(RenderType renderType);

    @Unique
    private ModelFastTrack.@Nullable GroupExtension luciora$ext;
    @Unique
    private @Nullable RenderType luciora$lastPreparedKey;
    @Unique
    private @Nullable PreparedRenderType luciora$lastPreparedValue;

    @Inject(method = "getOrAddDraw", at = @At("RETURN"))
    private void luciora$trackFallbackDraw(RenderType renderType, CallbackInfoReturnable<StagedVertexBuffer.Draw> cir) {
        if (luciora$ext != null) {
            luciora$ext.syncFallbackDraws(this.draws.size());
        }
    }

    @Override
    public ModelFastTrack.GroupExtension luciora$extension() {
        if (luciora$ext == null) {
            luciora$ext = ModelFastTrack.acquireGroupExtension(this.canReorder, this.draws.size());
        }
        return luciora$ext;
    }

    @Override
    public ModelFastTrack.@Nullable GroupExtension luciora$extensionOrNull() {
        return luciora$ext;
    }

    @Override
    public void luciora$recycleExtension() {
        ModelFastTrack.GroupExtension ext = luciora$ext;
        if (ext != null) {
            luciora$ext = null;
            ext.recycle();
        }
    }

    @Override
    public PreparedRenderType luciora$prepareRenderType(RenderType renderType) {
        if (luciora$lastPreparedKey == renderType && luciora$lastPreparedValue != null) {
            return luciora$lastPreparedValue;
        }
        PreparedRenderType prepared = renderType.prepare();
        luciora$lastPreparedKey = renderType;
        luciora$lastPreparedValue = prepared;
        return prepared;
    }

    @Override
    public VertexConsumer luciora$fallbackConsumer(RenderType renderType) {
        return this.getVertexBuilder(renderType);
    }

    @Override
    public List<StagedVertexBuffer.Draw> luciora$draws() {
        return this.draws;
    }

    @Override
    public List<PreparedRenderType> luciora$drawRenderTypes() {
        return this.drawRenderTypes;
    }
}
