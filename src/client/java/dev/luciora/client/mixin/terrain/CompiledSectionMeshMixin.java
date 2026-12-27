package dev.luciora.client.mixin.terrain;

import dev.luciora.client.terrain.SectionGeometry;
import dev.luciora.client.terrain.SectionTicket;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import net.minecraft.client.renderer.chunk.TranslucencyPointOfView;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

@Mixin(CompiledSectionMesh.class)
abstract class CompiledSectionMeshMixin implements SectionGeometry.Carrier, SectionTicket.Carrier {
    @Unique
    private SectionGeometry luciora$geometry;

    @Unique
    private SectionTicket luciora$ticket;

    @Inject(method = "<init>", at = @At("RETURN"))
    private void luciora$attach(TranslucencyPointOfView pov, SectionCompiler.Results results, long start, CallbackInfo ci) {
        luciora$geometry = ((SectionGeometry.Carrier) (Object) results).luciora$geometry();
    }

    @Inject(method = "close", at = @At("HEAD"))
    private void luciora$close(CallbackInfo ci) {
        if (luciora$geometry != null) {
            luciora$geometry.close();
        }
    }

    @Override
    public SectionGeometry luciora$geometry() {
        return luciora$geometry;
    }

    @Override
    public SectionTicket luciora$ticket() {
        return luciora$ticket;
    }

    @Override
    public void luciora$setTicket(SectionTicket ticket) {
        luciora$ticket = ticket;
    }
}
