package dev.luciora.client.material;

import com.mojang.blaze3d.systems.RenderSystem;
import dev.luciora.client.SceneResources;
import dev.luciora.client.material.MaterialRules.Kind;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.diagnostics.ExtractionProfile;
import dev.luciora.diagnostics.LucioraDiagnostics;
import dev.luciora.diagnostics.SceneTelemetry;
import dev.luciora.diagnostics.SurfaceMaterial;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

import net.minecraft.client.Minecraft;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.resources.Identifier;
import net.minecraft.resources.ResourceKey;
import net.minecraft.world.entity.EntityType;
import net.minecraft.world.item.BlockItem;
import net.minecraft.world.item.Item;
import net.minecraft.world.item.equipment.EquipmentAsset;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.material.FluidState;

/**
 * Each reload publishes one complete snapshot. Never mutate a worker's lookup arrays in place.
 */
public final class MaterialTable implements SceneTelemetry.Materials {
    private static volatile MaterialTable current = new MaterialTable();
    private final List<SurfaceMaterial> entries;
    private final short[] blockStateToMaterial;
    private final short[] fluids;
    private final short[] items;
    private final short[] entities;
    private final Map<Identifier, Short> equipment;

    static final class Pool {
        private final Map<SurfaceMaterial, Short> ids = new HashMap<>();
        private final List<SurfaceMaterial> entries = new ArrayList<>();

        Pool() {
            intern(SurfaceMaterial.DEFAULT);
        }

        short intern(SurfaceMaterial material) {
            return ids.computeIfAbsent(material, key -> {
                if (entries.size() >= 65535) {
                    throw new IllegalArgumentException("Too many distinct Luciora materials");
                }
                entries.add(key);
                return (short) (entries.size() - 1);
            });
        }
    }

    private MaterialTable() {
        entries = List.of(SurfaceMaterial.DEFAULT);
        blockStateToMaterial = fluids = items = entities = new short[0];
        equipment = Map.of();
    }

    MaterialTable(MaterialRules rules) {
        Pool pool = new Pool();
        blockStateToMaterial = new short[Block.BLOCK_STATE_REGISTRY.size()];
        for (BlockState state : Block.BLOCK_STATE_REGISTRY) {
            var key = BuiltInRegistries.BLOCK.getKey(state.getBlock());
            blockStateToMaterial[Block.getId(state)] = pool.intern(rules.resolve(Kind.BLOCKS, key, MaterialDefaults.block(state)));
        }
        fluids = new short[BuiltInRegistries.FLUID.size()];
        for (var fluid : BuiltInRegistries.FLUID) {
            var base = MaterialDefaults.fluid(fluid.defaultFluidState());
            fluids[BuiltInRegistries.FLUID.getId(fluid)] = pool.intern(rules.resolve(Kind.FLUIDS, BuiltInRegistries.FLUID.getKey(fluid), base));
        }
        items = new short[BuiltInRegistries.ITEM.size()];
        for (Item item : BuiltInRegistries.ITEM) {
            var base = item instanceof BlockItem block ? pool.entries.get(forBlock(block.getBlock().defaultBlockState())) : SurfaceMaterial.DEFAULT;
            items[Item.getId(item)] = pool.intern(rules.resolve(Kind.ITEMS, BuiltInRegistries.ITEM.getKey(item), base));
        }
        entities = new short[BuiltInRegistries.ENTITY_TYPE.size()];
        for (var type : BuiltInRegistries.ENTITY_TYPE) {
            var key = BuiltInRegistries.ENTITY_TYPE.getKey(type);
            entities[BuiltInRegistries.ENTITY_TYPE.getId(type)] = pool.intern(rules.resolve(Kind.ENTITIES, key, SurfaceMaterial.DEFAULT));
        }
        equipment = new HashMap<>();
        for (var asset : rules.equipment()) {
            equipment.put(asset, pool.intern(rules.resolve(Kind.EQUIPMENT, asset, SurfaceMaterial.DEFAULT)));
        }
        entries = List.copyOf(pool.entries);
    }

    public static void reload(Minecraft client) {
        var profile = ExtractionProfile.current();
        if (!profile.materials() && !profile.materialLut()) {
            MaterialTable fallback = new MaterialTable();
            SceneResources.setMaterialTable(fallback.entries);
            current = fallback;
            SceneTelemetry.publishMaterials(fallback);
            LucioraDiagnostics.info("Skipped material table build (disabled by " + profile.pipelineId() + ")");
            return;
        }
        MaterialTable table = new MaterialTable(MaterialRules.load(client.getResourceManager(), client.gameDirectory.toPath()));
        PbrAtlases.reload(client, table);
        if (RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device) {
            device.replaceMaterials(table.entries);
        }
        SceneResources.setMaterialTable(table.entries);
        current = table;
        SceneTelemetry.publishMaterials(table);
        LucioraDiagnostics.info("Compiled " + table.entries.size() + " materials for " + table.blockStateToMaterial.length + " block states");
    }

    /**
     * Only explicit reloads need to invalidate resident face headers. Vanilla handles world and pack changes.
     */
    public static boolean reloadAndRefresh(Minecraft client) {
        MaterialTable previous = current;
        reload(client);
        if (client.level == null || !current.terrainChanged(previous)) {
            return false;
        }
        client.levelExtractor.allChanged();
        return true;
    }

    boolean terrainChanged(MaterialTable previous) {
        return changed(blockStateToMaterial, previous.blockStateToMaterial, previous) || changed(fluids, previous.fluids, previous);
    }

    private boolean changed(short[] ids, short[] oldIds, MaterialTable previous) {
        if (ids.length != oldIds.length) {
            return true;
        }
        // The same ordinal can denote a different surface after re-interning.
        for (int i = 0; i < ids.length; i++) {
            if (!entries.get(Short.toUnsignedInt(ids[i])).equals(previous.entries.get(Short.toUnsignedInt(oldIds[i])))) {
                return true;
            }
        }
        return false;
    }

    public static MaterialTable current() {
        return current;
    }

    @Override
    public List<SurfaceMaterial> entries() {
        return entries;
    }

    private static int lookup(short[] array, int index) {
        return index >= 0 && index < array.length ? Short.toUnsignedInt(array[index]) : 0;
    }

    @Override
    public int block(int stateId) {
        return lookup(blockStateToMaterial, stateId);
    }

    @Override
    public int fluid(int fluidId) {
        return lookup(fluids, fluidId);
    }

    @Override
    public int item(int itemId) {
        return lookup(items, itemId);
    }

    @Override
    public int equipment(String asset) {
        return Short.toUnsignedInt(equipment.getOrDefault(Identifier.parse(asset), (short) 0));
    }

    public int forBlock(BlockState state) {
        return block(Block.getId(state));
    }

    public int forFluid(FluidState state) {
        return fluid(BuiltInRegistries.FLUID.getId(state.getType()));
    }

    public int forItem(Item item) {
        return item(Item.getId(item));
    }

    public int forEntity(EntityType<?> type) {
        return lookup(entities, BuiltInRegistries.ENTITY_TYPE.getId(type));
    }

    public int forEquipment(ResourceKey<EquipmentAsset> asset) {
        return Short.toUnsignedInt(equipment.getOrDefault(asset.identifier(), (short) 0));
    }
}
