package dev.luciora.client.mixin.world;

import java.util.List;

import net.minecraft.client.renderer.block.dispatch.BlockStateModel;
import net.minecraft.client.renderer.block.dispatch.multipart.MultiPartModel;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

@Mixin(MultiPartModel.class)
public interface MultiPartModelAccessor {
    @Accessor("models")
    List<BlockStateModel> luciora$models();
}
