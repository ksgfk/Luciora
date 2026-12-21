package dev.luciora.client.mixin.terrain;

import java.util.concurrent.atomic.AtomicReference;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import dev.luciora.client.terrain.SectionGeometry;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SectionRenderDispatcher.RenderSection.class)
abstract class RenderSectionMixin {
    @Shadow @Final private SectionRenderDispatcher this$0;

    // An empty compile publishes its replacement before taking the dispatcher's release lock.
    // Serialize just the exchange with extraction, leaving mesh callbacks outside this critical section.
    @WrapOperation(method = {"setSectionMesh", "reset"}, at = @At(value = "INVOKE",
            target = "Ljava/util/concurrent/atomic/AtomicReference;getAndSet(Ljava/lang/Object;)Ljava/lang/Object;"), require = 2)
    private Object luciora$publish(AtomicReference<?> slot, Object next, Operation<Object> original) {
        this$0.lock();
        try {
            return original.call(slot, next);
        } finally {
            this$0.unlock();
        }
    }

    @Inject(method = "vertexBufferUploadCallback", at = @At("HEAD"))
    private void luciora$vertex(CompiledSectionMesh mesh, ChunkSectionLayer layer, CallbackInfo ci) {
        SectionGeometry.uploaded(this$0, mesh, layer);
    }

    @Inject(method = "indexBufferUploadCallback", at = @At("HEAD"))
    private void luciora$index(CompiledSectionMesh mesh, ChunkSectionLayer layer, boolean resort, CallbackInfo ci) {
        SectionGeometry.uploaded(this$0, mesh, layer);
    }
}
