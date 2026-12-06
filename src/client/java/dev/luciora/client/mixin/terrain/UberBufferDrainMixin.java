package dev.luciora.client.mixin.terrain;

import com.mojang.blaze3d.vertex.StagingBuffer;
import com.mojang.blaze3d.vertex.UberGpuBuffer;
import dev.luciora.client.terrain.PayloadOwner;
import dev.luciora.client.terrain.TerrainDrain;
import dev.luciora.client.terrain.TerrainVertexAddresses;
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
    private boolean luciora$largeTables;
    @Unique
    private int luciora$quietDrains;
    @Unique
    private TerrainVertexAddresses<T> luciora$addresses;
    @Unique
    private int luciora$layer;

    @Override
    public void luciora$trackVertices(int layer) {
        luciora$addresses = new TerrainVertexAddresses<>(heapSize, alignSize);
        luciora$layer = layer;
    }

    @Inject(method = "removeAllocation", at = @At("HEAD"))
    private void luciora$removeAddress(T key, CallbackInfo ci) {
        if (luciora$addresses != null)
            luciora$addresses.remove(key);
    }

    @Inject(method = "close", at = @At("RETURN"))
    private void luciora$closeAddresses(CallbackInfo ci) {
        luciora$addresses = null;
    }

    @Unique
    private void luciora$clearTables(int entries) {
        stagedAllocations.clear();
        skippedStagedAllocations.clear();
        if (entries >= 4096)
            luciora$largeTables = true;
        if (!luciora$largeTables)
            return;
        if (entries > 256)
            luciora$quietDrains = 0;
        else if (++luciora$quietDrains >= 120) {
            luciora$largeTables = !(stagedAllocations.trim() && skippedStagedAllocations.trim());
            luciora$quietDrains = 0;
        }
    }
    @Override
    public boolean luciora$drain(StagingBuffer.Uploader uploader) {
        uploader.checkValidFor(stagingBuffer);
        int entries = Math.max(stagedAllocations.size(), skippedStagedAllocations.size());
        if (stagedAllocations.isEmpty()) {
            luciora$clearTables(entries);
            return luciora$addresses != null && luciora$addresses.finishDrain();
        }
        if (luciora$addresses != null)
            stagedAllocations.keySet().forEach(luciora$addresses::remove);
        try {
            for (var entry : stagedAllocations.entrySet())
                try (var staged = entry.getValue()) {
                    var key = entry.getKey();
                    if (skippedStagedAllocations.contains(key))
                        continue;
                    if (luciora$addresses != null) {
                        int base = luciora$addresses.allocate(key, staged.buffer().size());
                        if (base < 0)
                            continue;
                        if (key instanceof PayloadOwner owner && owner.luciora$payload() != null) {
                            var mesh = owner.luciora$payload().layers[luciora$layer];
                            if (mesh != null)
                                mesh.logicalBaseVertex = base;
                        }
                    }
                    runCallbackUnchecked(key, staged);
                }
        } finally {
            stagedAllocations.values().forEach(UberGpuBuffer.StagedAllocationEntry::close);
            luciora$clearTables(entries);
        }
        return luciora$addresses != null && luciora$addresses.finishDrain();
    }
}
