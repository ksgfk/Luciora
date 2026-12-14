package dev.luciora.client.mixin.world;

import com.mojang.blaze3d.vertex.PoseStack;
import dev.luciora.client.world.PartMotion;
import net.minecraft.client.model.Model;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.entity.layers.EquipmentLayerRenderer;
import net.minecraft.client.resources.model.EquipmentClientInfo;
import net.minecraft.core.component.DataComponents;
import net.minecraft.resources.Identifier;
import net.minecraft.resources.ResourceKey;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.item.equipment.EquipmentAsset;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

@Mixin(EquipmentLayerRenderer.class)
abstract class EquipmentLayerRendererMixin {
    @Unique
    private static final String LUCIORA_RENDER_LAYERS = "renderLayers(Lnet/minecraft/client/resources/model/EquipmentClientInfo$LayerType;" +
        "Lnet/minecraft/resources/ResourceKey;Lnet/minecraft/client/model/Model;Ljava/lang/Object;Lnet/minecraft/world/item/ItemStack;" +
        "Lcom/mojang/blaze3d/vertex/PoseStack;Lnet/minecraft/client/renderer/SubmitNodeCollector;ILnet/minecraft/resources/Identifier;II)I";

    @Inject(method = LUCIORA_RENDER_LAYERS, at = @At("HEAD"))
    private void luciora$beginLayers(EquipmentClientInfo.LayerType type, ResourceKey<EquipmentAsset> asset, Model<?> model,
                                     Object state, ItemStack stack, PoseStack pose, SubmitNodeCollector collector, int light,
                                     Identifier playerTexture, int outline, int order, CallbackInfoReturnable<Integer> cir) {
        if (!PartMotion.active()) return;
        var trim = stack.get(DataComponents.TRIM);
        String palette = trim == null ? "" : trim.material().value().paletteId().getPath();
        PartMotion.equipment(asset.identifier().getPath(), palette);
    }

    @Inject(method = LUCIORA_RENDER_LAYERS, at = @At("RETURN"))
    private void luciora$endLayers(CallbackInfoReturnable<Integer> cir) {
        PartMotion.endEquipment();
    }
}
