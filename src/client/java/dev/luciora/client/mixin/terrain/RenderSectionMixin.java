package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import dev.luciora.client.terrain.GpuWorldScene;
import dev.luciora.client.terrain.SectionGeometry;
import dev.luciora.diagnostics.SceneTelemetry;

import java.nio.ByteBuffer;
import java.util.concurrent.atomic.AtomicReference;

import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(SectionRenderDispatcher.RenderSection.class)
abstract class RenderSectionMixin {
    @Shadow
    @Final
    private SectionRenderDispatcher this$0;

    @Shadow
    private void vertexBufferUploadCallback(CompiledSectionMesh mesh, ChunkSectionLayer layer) {
        throw new AssertionError();
    }

    @Shadow
    private void indexBufferUploadCallback(CompiledSectionMesh mesh, ChunkSectionLayer layer, boolean resort) {
        throw new AssertionError();
    }

    @Inject(method = "addSectionBuffersToUberBuffer", at = @At("HEAD"), cancellable = true)
    private void luciora$enqueue(ChunkSectionLayer layer, CompiledSectionMesh mesh, ByteBuffer vertices, ByteBuffer indices, CallbackInfoReturnable<Boolean> ci) {
        var scene = GpuWorldScene.current();
        if (scene == null) {
            if (vertices != null) {
                SectionGeometry.ensureAnalyzed(mesh, layer, vertices);
            }
            return;
        }
        boolean vertex = vertices != null;
        boolean index = indices != null;
        scene.enqueue(this$0, (SectionRenderDispatcher.RenderSection) (Object) this, mesh, layer, vertices, indices, () -> {
            if (!index) {
                mesh.setIndexBufferUploaded(layer);
            }
            if (vertex) {
                vertexBufferUploadCallback(mesh, layer);
            }
            if (index) {
                indexBufferUploadCallback(mesh, layer, !vertex);
            }
        });
        ci.setReturnValue(true);
    }

    // An empty compile publishes its replacement before taking the dispatcher's release lock.
    // Serialize just the exchange with extraction, leaving mesh callbacks outside this critical section.
    @WrapOperation(method = {"setSectionMesh", "reset"}, at = @At(value = "INVOKE", target = "Ljava/util/concurrent/atomic/AtomicReference;getAndSet(Ljava/lang/Object;)Ljava/lang/Object;"), require = 2)
    private Object luciora$publish(AtomicReference<?> slot, Object next, Operation<Object> original) {
        this$0.lock();
        try {
            var previous = original.call(slot, next);
            var scene = GpuWorldScene.current();
            if (scene != null && previous != next) {
                scene.invalidateVisibility();
            }
            return previous;
        } finally {
            this$0.unlock();
        }
    }

    @Inject(method = "vertexBufferUploadCallback", at = @At("HEAD"))
    private void luciora$vertex(CompiledSectionMesh mesh, ChunkSectionLayer layer, CallbackInfo ci) {
        SectionGeometry.uploaded(this$0, mesh, layer);
        var observer = SceneTelemetry.frameObserver();
        if (observer != null) {
            observer.geometryReady();
        }
    }

    @Inject(method = "indexBufferUploadCallback", at = @At("HEAD"))
    private void luciora$index(CompiledSectionMesh mesh, ChunkSectionLayer layer, boolean resort, CallbackInfo ci) {
        SectionGeometry.uploaded(this$0, mesh, layer);
        var observer = SceneTelemetry.frameObserver();
        if (observer != null) {
            observer.geometryReady();
        }
    }
}
