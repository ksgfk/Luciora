package dev.luciora.client.terrain;

import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import net.minecraft.core.SectionPos;

/**
 * Immutable publication ticket captured at compile task creation.
 * A slot reset, coordinate reuse, view-area rebuild, or newer compile invalidates earlier tickets.
 */
public record SectionTicket(Object owner, long sectionNode, long slotGeneration, long compileGeneration,
                            int originX, int originY, int originZ) {
    public static SectionTicket of(Object owner, long sectionNode, long slotGeneration, long compileGeneration) {
        return new SectionTicket(
            owner,
            sectionNode,
            slotGeneration,
            compileGeneration,
            SectionPos.sectionToBlockCoord(SectionPos.x(sectionNode)),
            SectionPos.sectionToBlockCoord(SectionPos.y(sectionNode)),
            SectionPos.sectionToBlockCoord(SectionPos.z(sectionNode)));
    }

    public interface Carrier {
        SectionTicket luciora$ticket();

        void luciora$setTicket(SectionTicket ticket);
    }

    public interface Slot {
        SectionRenderDispatcher luciora$dispatcher();

        long luciora$slotGeneration();

        long luciora$compileGeneration();

        SectionTicket luciora$beginCompile();

        boolean luciora$isCurrentCompile(SectionTicket ticket);

        boolean luciora$acceptUpload(CompiledSectionMesh mesh, boolean resort);

        void luciora$trackInflight(CompiledSectionMesh mesh);

        void luciora$rejectMesh(CompiledSectionMesh mesh);

        SectionMesh luciora$publishEmpty(SectionMesh next, SectionTicket ticket, long startTimeNs);
    }
}
