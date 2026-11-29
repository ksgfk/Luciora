package dev.raynium.client.mixin.terrain;

import com.mojang.blaze3d.vertex.StagingBuffer;
import com.mojang.blaze3d.vertex.UberGpuBuffer;
import dev.raynium.client.terrain.PayloadOwner;
import dev.raynium.client.terrain.TerrainDrain;
import dev.raynium.client.terrain.TerrainVertexAddresses;
import it.unimi.dsi.fastutil.objects.Object2ObjectOpenHashMap;
import it.unimi.dsi.fastutil.objects.ObjectOpenHashSet;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(UberGpuBuffer.class)
abstract class UberBufferDrainMixin<T> implements TerrainDrain {
    @Shadow
    @Final
    private StagingBuffer stagingBuffer;
    @Shadow
    @Final
    private int heapSize;
    @Shadow
    @Final
    private int alignSize;
    @Shadow
    @Final
    private Object2ObjectOpenHashMap<T, UberGpuBuffer.StagedAllocationEntry<? extends T>> stagedAllocations;
    @Shadow
    @Final
    private ObjectOpenHashSet<T> skippedStagedAllocations;
    @Shadow
    private static <T, U extends T> void runCallbackUnchecked(T key, UberGpuBuffer.StagedAllocationEntry<U> entry) {
        throw new AssertionError();
    }
    @Unique
    private boolean raynium$largeTables;
    @Unique
    private int raynium$quietDrains;
    @Unique
    private TerrainVertexAddresses<T> raynium$addresses;
    @Unique
    private int raynium$layer;

    @Override
    public void raynium$trackVertices(int layer) {
        raynium$addresses = new TerrainVertexAddresses<>(heapSize, alignSize);
        raynium$layer = layer;
    }

    @Inject(method = "removeAllocation", at = @At("HEAD"))
    private void raynium$removeAddress(T key, CallbackInfo ci) {
        if (raynium$addresses != null)
            raynium$addresses.remove(key);
    }

    @Inject(method = "close", at = @At("RETURN"))
    private void raynium$closeAddresses(CallbackInfo ci) {
        raynium$addresses = null;
    }

    @Unique
    private void raynium$clearTables(int entries) {
        stagedAllocations.clear();
        skippedStagedAllocations.clear();
        if (entries >= 4096)
            raynium$largeTables = true;
        if (!raynium$largeTables)
            return;
        if (entries > 256)
            raynium$quietDrains = 0;
        else if (++raynium$quietDrains >= 120) {
            raynium$largeTables = !(stagedAllocations.trim() && skippedStagedAllocations.trim());
            raynium$quietDrains = 0;
        }
    }
    @Override
    public boolean raynium$drain(StagingBuffer.Uploader uploader) {
        uploader.checkValidFor(stagingBuffer);
        int entries = Math.max(stagedAllocations.size(), skippedStagedAllocations.size());
        if (stagedAllocations.isEmpty()) {
            raynium$clearTables(entries);
            return raynium$addresses != null && raynium$addresses.finishDrain();
        }
        if (raynium$addresses != null)
            stagedAllocations.keySet().forEach(raynium$addresses::remove);
        try {
            for (var entry : stagedAllocations.entrySet())
                try (var staged = entry.getValue()) {
                    var key = entry.getKey();
                    if (skippedStagedAllocations.contains(key))
                        continue;
                    if (raynium$addresses != null) {
                        int base = raynium$addresses.allocate(key, staged.buffer().size());
                        if (base < 0)
                            continue;
                        if (key instanceof PayloadOwner owner && owner.raynium$payload() != null) {
                            var mesh = owner.raynium$payload().layers[raynium$layer];
                            if (mesh != null)
                                mesh.logicalBaseVertex = base;
                        }
                    }
                    runCallbackUnchecked(key, staged);
                }
        } finally {
            stagedAllocations.values().forEach(UberGpuBuffer.StagedAllocationEntry::close);
            raynium$clearTables(entries);
        }
        return raynium$addresses != null && raynium$addresses.finishDrain();
    }
}
