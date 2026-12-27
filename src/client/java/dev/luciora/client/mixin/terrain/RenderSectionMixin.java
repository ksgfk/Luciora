package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import dev.luciora.client.terrain.GpuWorldScene;
import dev.luciora.client.terrain.SectionGeometry;
import dev.luciora.client.terrain.SectionTicket;
import dev.luciora.diagnostics.SceneTelemetry;

import java.nio.ByteBuffer;
import java.util.concurrent.atomic.AtomicReference;

import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(SectionRenderDispatcher.RenderSection.class)
abstract class RenderSectionMixin implements SectionTicket.Slot {
    @Shadow
    @Final
    private SectionRenderDispatcher this$0;

    @Shadow
    @Final
    public AtomicReference<SectionMesh> sectionMesh;

    @Shadow
    private volatile long sectionNode;

    @Shadow
    private void vertexBufferUploadCallback(CompiledSectionMesh mesh, ChunkSectionLayer layer) {
        throw new AssertionError();
    }

    @Shadow
    private void indexBufferUploadCallback(CompiledSectionMesh mesh, ChunkSectionLayer layer, boolean resort) {
        throw new AssertionError();
    }

    @Shadow
    private SectionMesh setSectionMesh(SectionMesh next) {
        throw new AssertionError();
    }

    @Shadow
    private void releaseSectionMesh(SectionMesh oldMesh) {
        throw new AssertionError();
    }

    @Unique
    private long luciora$slotGeneration;

    @Unique
    private long luciora$compileGeneration;

    @Unique
    private boolean luciora$hasPublished;

    @Unique
    private long luciora$publishedStartTime;

    @Unique
    private CompiledSectionMesh luciora$inflightMesh;

    @Override
    public SectionRenderDispatcher luciora$dispatcher() {
        return this$0;
    }

    @Override
    public long luciora$slotGeneration() {
        return luciora$slotGeneration;
    }

    @Override
    public long luciora$compileGeneration() {
        return luciora$compileGeneration;
    }

    @Override
    public SectionTicket luciora$beginCompile() {
        this$0.lock();
        try {
            long compileGen = ++luciora$compileGeneration;
            return SectionTicket.of(this, sectionNode, luciora$slotGeneration, compileGen);
        } finally {
            this$0.unlock();
        }
    }

    @Override
    public boolean luciora$isCurrentCompile(SectionTicket ticket) {
        return ticket != null
            && ticket.owner() == this
            && ticket.slotGeneration() == luciora$slotGeneration
            && ticket.compileGeneration() == luciora$compileGeneration
            && ticket.sectionNode() == sectionNode;
    }

    @Override
    public boolean luciora$acceptUpload(CompiledSectionMesh mesh, boolean resort) {
        if (mesh == null) {
            return false;
        }
        var ticket = ((SectionTicket.Carrier) (Object) mesh).luciora$ticket();
        if (resort) {
            if (sectionMesh.get() != mesh) {
                return false;
            }
            return ticket == null
                || (ticket.owner() == this
                    && ticket.slotGeneration() == luciora$slotGeneration
                    && ticket.sectionNode() == sectionNode);
        }
        if (ticket != null) {
            return luciora$isCurrentCompile(ticket);
        }
        return !luciora$hasPublished || (mesh.getCompileTaskStartTime() - luciora$publishedStartTime) >= 0L;
    }

    @Override
    public void luciora$trackInflight(CompiledSectionMesh mesh) {
        if (luciora$inflightMesh != null && luciora$inflightMesh != mesh && luciora$inflightMesh != sectionMesh.get()) {
            releaseSectionMesh(luciora$inflightMesh);
        }
        luciora$inflightMesh = mesh;
    }

    @Override
    public void luciora$rejectMesh(CompiledSectionMesh mesh) {
        if (mesh == null) {
            return;
        }
        if (luciora$inflightMesh == mesh) {
            luciora$inflightMesh = null;
        }
        if (sectionMesh.get() != mesh) {
            releaseSectionMesh(mesh);
        }
    }

    @Override
    public SectionMesh luciora$publishEmpty(SectionMesh next, SectionTicket ticket, long startTimeNs) {
        SectionMesh old = setSectionMesh(next);
        luciora$hasPublished = true;
        luciora$publishedStartTime = startTimeNs;
        if (luciora$inflightMesh != null && luciora$inflightMesh != next) {
            CompiledSectionMesh stale = luciora$inflightMesh;
            luciora$inflightMesh = null;
            if (stale != old) {
                releaseSectionMesh(stale);
            }
        }
        releaseSectionMesh(old);
        return old;
    }

    @Inject(method = "addSectionBuffersToUberBuffer", at = @At("HEAD"), cancellable = true)
    private void luciora$enqueue(ChunkSectionLayer layer, CompiledSectionMesh mesh, ByteBuffer vertices, ByteBuffer indices, CallbackInfoReturnable<Boolean> ci) {
        boolean vertex = vertices != null;
        boolean index = indices != null;
        boolean resort = !vertex;
        var scene = GpuWorldScene.current();
        if (scene == null) {
            this$0.lock();
            try {
                if (!luciora$acceptUpload(mesh, resort)) {
                    if (!resort) {
                        luciora$rejectMesh(mesh);
                    }
                    ci.setReturnValue(true);
                    return;
                }
                if (!resort) {
                    luciora$trackInflight(mesh);
                }
            } finally {
                this$0.unlock();
            }
            if (vertex) {
                SectionGeometry.ensureAnalyzed(mesh, layer, vertices);
            }
            return;
        }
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

    // Serialize mesh swap with extraction and update slot/publication tracking under copyLock.
    @WrapOperation(method = "setSectionMesh", at = @At(value = "INVOKE", target = "Ljava/util/concurrent/atomic/AtomicReference;getAndSet(Ljava/lang/Object;)Ljava/lang/Object;"))
    private Object luciora$publishSet(AtomicReference<?> slot, Object next, Operation<Object> original) {
        this$0.lock();
        try {
            var previous = original.call(slot, next);
            if (next instanceof CompiledSectionMesh compiled) {
                luciora$hasPublished = true;
                luciora$publishedStartTime = compiled.getCompileTaskStartTime();
                if (luciora$inflightMesh == compiled) {
                    luciora$inflightMesh = null;
                }
            }
            var scene = GpuWorldScene.current();
            if (scene != null && previous != next) {
                scene.invalidateVisibility();
            }
            return previous;
        } finally {
            this$0.unlock();
        }
    }

    @WrapOperation(method = "reset", at = @At(value = "INVOKE", target = "Ljava/util/concurrent/atomic/AtomicReference;getAndSet(Ljava/lang/Object;)Ljava/lang/Object;"))
    private Object luciora$publishReset(AtomicReference<?> slot, Object next, Operation<Object> original) {
        this$0.lock();
        try {
            luciora$slotGeneration++;
            luciora$compileGeneration++;
            luciora$hasPublished = false;
            var previous = original.call(slot, next);
            if (luciora$inflightMesh != null) {
                CompiledSectionMesh stale = luciora$inflightMesh;
                luciora$inflightMesh = null;
                if (stale != previous) {
                    releaseSectionMesh(stale);
                }
            }
            var scene = GpuWorldScene.current();
            if (scene != null && previous != next) {
                scene.invalidateVisibility();
            }
            return previous;
        } finally {
            this$0.unlock();
        }
    }

    @Inject(method = "checkSectionMesh", at = @At("HEAD"), cancellable = true)
    private void luciora$checkMesh(CompiledSectionMesh mesh, CallbackInfo ci) {
        if (!luciora$acceptUpload(mesh, false)) {
            luciora$rejectMesh(mesh);
            ci.cancel();
        }
    }

    @Inject(method = "vertexBufferUploadCallback", at = @At("HEAD"), cancellable = true)
    private void luciora$vertex(CompiledSectionMesh mesh, ChunkSectionLayer layer, CallbackInfo ci) {
        if (!luciora$acceptUpload(mesh, false)) {
            luciora$rejectMesh(mesh);
            ci.cancel();
            return;
        }
        SectionGeometry.uploaded(this$0, mesh, layer);
        var observer = SceneTelemetry.frameObserver();
        if (observer != null) {
            observer.geometryReady();
        }
    }

    @Inject(method = "indexBufferUploadCallback", at = @At("HEAD"), cancellable = true)
    private void luciora$index(CompiledSectionMesh mesh, ChunkSectionLayer layer, boolean resort, CallbackInfo ci) {
        if (!luciora$acceptUpload(mesh, resort)) {
            if (!resort) {
                luciora$rejectMesh(mesh);
            }
            ci.cancel();
            return;
        }
        SectionGeometry.uploaded(this$0, mesh, layer);
        var observer = SceneTelemetry.frameObserver();
        if (observer != null) {
            observer.geometryReady();
        }
    }
}
