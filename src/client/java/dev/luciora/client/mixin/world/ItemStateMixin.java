package dev.luciora.client.mixin.world;

import com.llamalad7.mixinextras.injector.wrapmethod.WrapMethod;
import com.llamalad7.mixinextras.injector.wrapoperation.Operation;
import com.mojang.blaze3d.vertex.PoseStack;
import dev.luciora.client.material.MaterialTable;
import dev.luciora.client.world.ModelCapture;
import net.minecraft.client.renderer.SubmitNodeCollector;
import net.minecraft.client.renderer.item.ItemStackRenderState;
import net.minecraft.world.item.Item;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;

@Mixin(ItemStackRenderState.class)
abstract class ItemStateMixin implements ModelCapture.ItemState {
    @Unique private Item luciora$item;

    @Override
    public void luciora$item(Item item) {
        luciora$item = item;
    }

    @WrapMethod(method = "submit")
    private void luciora$submit(PoseStack pose, SubmitNodeCollector collector, int light, int overlay, int outline,
                                Operation<Void> original) {
        ModelCapture.pushMaterial(luciora$item == null ? 0 : MaterialTable.current().forItem(luciora$item));
        try {
            original.call(pose, collector, light, overlay, outline);
        } finally {
            ModelCapture.popMaterial();
        }
    }
}
