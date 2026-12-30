package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.llamalad7.mixinextras.injector.wrapoperation.WrapOperation;
import com.llamalad7.mixinextras.sugar.Share;
import com.llamalad7.mixinextras.sugar.ref.LocalRef;
import dev.luciora.client.world.Pipelines;

import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.Executor;

import net.minecraft.server.packs.resources.PreparableReloadListener;
import net.minecraft.server.packs.resources.ResourceManager;
import net.minecraft.server.packs.resources.SimpleReloadInstance;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Coerce;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(SimpleReloadInstance.class)
abstract class SimpleReloadInstanceMixin<S> {
    @WrapOperation(
        method = "prepareTasks",
        at = @At(
            value = "NEW",
            target = "(Lnet/minecraft/server/packs/resources/ResourceManager;)Lnet/minecraft/server/packs/resources/PreparableReloadListener$SharedState;"))
    private PreparableReloadListener.SharedState luciora$beginReload(
        ResourceManager resourceManager,
        Operation<PreparableReloadListener.SharedState> original,
        @Share("reloadSharedState") LocalRef<PreparableReloadListener.SharedState> sharedStateRef,
        @Share("reloadSignal") LocalRef<CompletableFuture<Void>> reloadSignalRef
    ) {
        var sharedState = original.call(resourceManager);
        sharedStateRef.set(sharedState);
        reloadSignalRef.set(Pipelines.beginReload(sharedState));
        return sharedState;
    }

    @WrapOperation(
        method = "prepareTasks",
        at = @At(
            value = "INVOKE",
            target = "Lnet/minecraft/server/packs/resources/SimpleReloadInstance$StateFactory;create(Lnet/minecraft/server/packs/resources/PreparableReloadListener$SharedState;Lnet/minecraft/server/packs/resources/PreparableReloadListener$PreparationBarrier;Lnet/minecraft/server/packs/resources/PreparableReloadListener;Ljava/util/concurrent/Executor;Ljava/util/concurrent/Executor;)Ljava/util/concurrent/CompletableFuture;"))
    private CompletableFuture<S> luciora$watchListenerStart(
        @Coerce Object instance,
        PreparableReloadListener.SharedState sharedState,
        PreparableReloadListener.PreparationBarrier barrier,
        PreparableReloadListener listener,
        Executor backgroundExecutor,
        Executor gameExecutor,
        Operation<CompletableFuture<S>> original,
        @Share("reloadSignal") LocalRef<CompletableFuture<Void>> reloadSignalRef
    ) {
        try {
            return original.call(instance, sharedState, barrier, listener, backgroundExecutor, gameExecutor);
        } catch (Throwable failure) {
            CompletableFuture<Void> signal = reloadSignalRef.get();
            if (signal != null) {
                signal.completeExceptionally(failure);
            }
            Pipelines.endReload(sharedState);
            throw failure;
        }
    }

    @Inject(method = "prepareTasks", at = @At("RETURN"))
    private void luciora$watchAggregateReload(
        CallbackInfoReturnable<CompletableFuture<List<S>>> cir,
        @Share("reloadSharedState") LocalRef<PreparableReloadListener.SharedState> sharedStateRef,
        @Share("reloadSignal") LocalRef<CompletableFuture<Void>> reloadSignalRef
    ) {
        var sharedState = sharedStateRef.get();
        var signal = reloadSignalRef.get();
        if (signal == null) {
            return;
        }
        var aggregate = cir.getReturnValue();
        if (aggregate == null) {
            signal.complete(null);
            Pipelines.endReload(sharedState);
            return;
        }
        aggregate.whenComplete((ignored, error) -> {
            if (error != null) {
                signal.completeExceptionally(error);
            } else {
                signal.complete(null);
            }
            Pipelines.endReload(sharedState);
        });
    }
}
