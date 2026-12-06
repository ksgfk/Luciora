package dev.luciora.client.mixin.terrain;
import dev.luciora.client.terrain.PayloadOwner;
import dev.luciora.client.terrain.SectionPayload;
import net.minecraft.client.renderer.chunk.SectionCompiler;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;

@Mixin(SectionCompiler.Results.class)
abstract class SectionResultsMixin implements PayloadOwner {
    @Unique
    private SectionPayload luciora$payload;
    @Override
    public SectionPayload luciora$payload() {
        return luciora$payload;
    }
    @Override
    public void luciora$payload(SectionPayload payload) {
        luciora$payload = payload;
    }
}
