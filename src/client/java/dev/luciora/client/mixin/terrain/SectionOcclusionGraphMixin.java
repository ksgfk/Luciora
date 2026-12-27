package dev.luciora.client.mixin.terrain;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.llamalad7.mixinextras.sugar.Local;
import dev.luciora.client.terrain.SectionOcclusionFix;
import it.unimi.dsi.fastutil.longs.LongOpenHashSet;
import it.unimi.dsi.fastutil.longs.LongSet;
import java.util.ArrayList;
import java.util.Queue;
import java.util.concurrent.BlockingQueue;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.Consumer;
import net.minecraft.client.renderer.SectionOcclusionGraph;
import net.minecraft.client.renderer.SectionOcclusionGraph.GraphState;
import net.minecraft.client.renderer.SectionOcclusionGraph.GraphStorage;
import net.minecraft.client.renderer.SectionOcclusionGraph.Node;
import net.minecraft.client.renderer.SectionOcclusionGraph.SectionToNodeMap;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import net.minecraft.core.Direction;
import net.minecraft.world.phys.Vec3;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(SectionOcclusionGraph.class)
abstract class SectionOcclusionGraphMixin {
    @Unique
    private static final ThreadLocal<BlockingQueue<RenderSection>> LUCIORA$PARTIAL_OVERFLOW = new ThreadLocal<>();

    @Shadow
    @Final
    private AtomicReference<GraphState> currentGraph;

    @Unique
    @SuppressWarnings("unchecked")
    private static SectionOcclusionFix.Dependencies<Node> luciora$deps(GraphStorage storage) {
        return ((SectionOcclusionFix.Storage<Node>) (Object) storage).luciora$dependencies();
    }

    @WrapMethod(method = "runPartialUpdate")
    private void luciora$wrapPartial(CameraRenderState camera, LongSet loadedExpectedChunks, Operation<Void> original) {
        var state = currentGraph.get();
        if (state != null) {
            LUCIORA$PARTIAL_OVERFLOW.set(state.sectionsToPropagateFrom());
        }
        try {
            original.call(camera, loadedExpectedChunks);
        } finally {
            LUCIORA$PARTIAL_OVERFLOW.remove();
        }
    }

    @Inject(method = "runUpdates", at = @At("HEAD"))
    private void luciora$beginRun(GraphStorage storage, Vec3 cameraPos, Queue<Node> queue, boolean smartCull,
                                  Consumer<RenderSection> onSectionAdded, LongOpenHashSet emptySections,
                                  LongOpenHashSet loadedChunks, CallbackInfo ci) {
        if (!SectionOcclusionFix.enabled()) {
            return;
        }
        var initial = new ArrayList<Integer>(queue.size());
        for (var node : queue) {
            if (node != null && node.section != null) {
                initial.add(node.section.index);
            }
        }
        var overflow = LUCIORA$PARTIAL_OVERFLOW.get();
        Consumer<Node> defer = overflow == null ? null : node -> {
            if (node.section != null) {
                overflow.add(node.section);
            }
        };
        int budget = overflow == null ? Integer.MAX_VALUE : SectionOcclusionFix.PARTIAL_WAKE_BUDGET;
        luciora$deps(storage).beginRun(queue, initial, defer, budget);
    }

    @Inject(method = "runUpdates", at = @At("RETURN"))
    private void luciora$endRun(GraphStorage storage, Vec3 cameraPos, Queue<Node> queue, boolean smartCull,
                                Consumer<RenderSection> onSectionAdded, LongOpenHashSet emptySections,
                                LongOpenHashSet loadedChunks, CallbackInfo ci) {
        if (SectionOcclusionFix.enabled()) {
            luciora$deps(storage).endRun();
        }
    }

    @WrapOperation(method = "runUpdates", at = @At(value = "INVOKE", target = "Ljava/util/Queue;poll()Ljava/lang/Object;"))
    private Object luciora$poll(Queue<Node> queue, Operation<Object> original,
                                @Local(argsOnly = true) GraphStorage storage) {
        Object result = original.call(queue);
        if (SectionOcclusionFix.enabled() && result instanceof Node node) {
            luciora$deps(storage).onPoll(node, node.section == null ? -1 : node.section.index);
        }
        return result;
    }

    @WrapOperation(method = "runUpdates", at = @At(value = "INVOKE", target = "Ljava/util/Queue;add(Ljava/lang/Object;)Z"))
    private boolean luciora$queueAdd(Queue<Node> queue, Object value, Operation<Boolean> original,
                                     @Local(argsOnly = true) GraphStorage storage) {
        boolean added = original.call(queue, value);
        if (SectionOcclusionFix.enabled() && added && value instanceof Node node && node.section != null) {
            luciora$deps(storage).onQueueAdd(node.section.index);
        }
        return added;
    }

    @WrapOperation(method = "runUpdates", at = @At(value = "INVOKE", ordinal = 0, target = "Lnet/minecraft/client/renderer/SectionOcclusionGraph$SectionToNodeMap;get(Lnet/minecraft/client/renderer/chunk/SectionRenderDispatcher$RenderSection;)Lnet/minecraft/client/renderer/SectionOcclusionGraph$Node;"))
    private Node luciora$checkDependency(SectionToNodeMap map, RenderSection checkSection, Operation<Node> original,
                                         @Local(argsOnly = true) GraphStorage storage) {
        Node found = original.call(map, checkSection);
        if (SectionOcclusionFix.enabled() && found == null && checkSection != null) {
            luciora$deps(storage).waitFor(checkSection.index);
        }
        return found;
    }

    @WrapOperation(method = "runUpdates", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/SectionOcclusionGraph$Node;addSourceDirection(Lnet/minecraft/core/Direction;)V"))
    private void luciora$addSourceDirection(Node existingNode, Direction direction, Operation<Void> original,
                                            @Local(argsOnly = true) GraphStorage storage) {
        boolean had = existingNode.hasSourceDirection(direction.ordinal());
        original.call(existingNode, direction);
        if (SectionOcclusionFix.enabled() && !had && existingNode.section != null) {
            luciora$deps(storage).enqueueIfAbsent(existingNode, existingNode.section.index);
        }
    }

    @WrapOperation(method = "runUpdates", at = @At(value = "INVOKE", target = "Lnet/minecraft/client/renderer/SectionOcclusionGraph$SectionToNodeMap;put(Lnet/minecraft/client/renderer/chunk/SectionRenderDispatcher$RenderSection;Lnet/minecraft/client/renderer/SectionOcclusionGraph$Node;)V"))
    private void luciora$putNode(SectionToNodeMap map, RenderSection section, Node node, Operation<Void> original,
                                 @Local(argsOnly = true) GraphStorage storage) {
        original.call(map, section, node);
        if (SectionOcclusionFix.enabled() && section != null) {
            luciora$deps(storage).wakeWaiters(section.index);
        }
    }
}
