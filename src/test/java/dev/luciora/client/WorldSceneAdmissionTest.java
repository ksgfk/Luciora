package dev.luciora.client;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertInstanceOf;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.bridge.Capabilities;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.bridge.SceneFrameWriter.TerrainUploadPhase;
import dev.luciora.client.mixin.TerrainPlugin;
import dev.luciora.client.terrain.TerrainGate;
import dev.luciora.client.terrain.TerrainResidency;
import dev.luciora.client.terrain.TerrainSource;
import dev.luciora.client.terrain.VanillaTerrainAdapter;
import dev.luciora.client.world.DrawCapture;
import dev.luciora.diagnostics.ExtractionProfile;
import java.lang.reflect.Field;
import java.util.Set;
import net.minecraft.client.renderer.state.level.CameraRenderState;
import org.joml.Matrix4f;
import org.junit.jupiter.api.Test;

final class WorldSceneAdmissionTest {
    private static final ExtractionProfile TITAN_PROFILE = new ExtractionProfile(
        "titan",
        ExtractionProfile.CANVAS_LINEAR_REACTIVE,
        ExtractionProfile.TRANSPARENCY_PHYSICAL,
        ExtractionProfile.TERRAIN_LAYOUT_TITAN_CLUSTER_SOA,
        ExtractionProfile.EXTRACT_ALL,
        Capabilities.EXACT_PRIMITIVE_MATERIAL | Capabilities.PURE_VOXEL_AO,
        96);

    @Test
    void failedAsmAdmissionCompletesConsecutiveFramesWithoutErrorsOrResidencyResets() throws Exception {
        Field vetoField = TerrainGate.class.getDeclaredField("veto");
        Field externalField = TerrainGate.class.getDeclaredField("external");
        Field evidenceField = TerrainGate.class.getDeclaredField("EVIDENCE");
        vetoField.setAccessible(true);
        externalField.setAccessible(true);
        evidenceField.setAccessible(true);

        boolean prevVeto = vetoField.getBoolean(null);
        boolean prevExternal = externalField.getBoolean(null);
        @SuppressWarnings("unchecked")
        Set<String> evidence = (Set<String>) evidenceField.get(null);
        Set<String> prevEvidence = Set.copyOf(evidence);
        ExtractionProfile prevProfile = ExtractionProfile.current();

        try {
            vetoField.setBoolean(null, false);
            externalField.setBoolean(null, false);
            evidence.clear();
            ExtractionProfile.freeze(TITAN_PROFILE);

            var plugin = new TerrainPlugin();
            assertFalse(plugin.shouldApplyMixin("net.minecraft.client.renderer.chunk.SectionRenderDispatcher", "dev.luciora.client.mixin.terrain.DispatcherMixin"));
            assertFalse(plugin.shouldApplyMixin("net.minecraft.client.renderer.chunk.SectionCompiler", "dev.luciora.client.mixin.terrain.SectionCompilerMixin"));
            assertFalse(plugin.shouldApplyMixin("com.mojang.blaze3d.vertex.SectionBufferBuilder", "dev.luciora.client.mixin.terrain.SectionBufferBuilderMixin"));
            assertFalse(plugin.shouldApplyMixin("net.minecraft.client.renderer.block.BlockModelLighter", "dev.luciora.client.mixin.terrain.BlockModelLighterMixin"));
            assertFalse(plugin.shouldApplyMixin("net.minecraft.client.renderer.chunk.CompiledSectionMesh", "dev.luciora.client.mixin.terrain.CompiledSectionMeshMixin"));
            assertTrue(plugin.shouldApplyMixin("net.minecraft.client.renderer.texture.TextureAtlas", "dev.luciora.client.mixin.terrain.TextureAtlasMixin"));
            assertTrue(plugin.shouldApplyMixin("net.minecraft.client.renderer.texture.SpriteLoader", "dev.luciora.client.mixin.terrain.SpriteLoaderMixin"));
            assertTrue(plugin.shouldApplyMixin("net.minecraft.client.renderer.LevelRenderer", "dev.luciora.client.mixin.world.LevelRendererMixin"));

            TerrainGate.external("ASM group disabled simulated failure");
            TerrainSource source = TerrainSource.current();
            assertInstanceOf(TerrainSource.UnavailableTerrainSource.class, source);
            assertFalse(source.available());
            assertEquals(TerrainUploadPhase.PRE_WORLD, source.uploadPhase());
            assertEquals(0, source.capacity(null));

            long errorsBefore = SceneResources.GUARD.errors();
            long epochBefore = TerrainResidency.WORLD.epoch();
            var withCompanions = new SceneFrameWriter.Atlases(1L, 6L, 7L, 1024, 512, 5);
            var withoutCompanions = new SceneFrameWriter.Atlases(1L, 0L, 0L, 1024, 512, 5);
            var atlasesByFrame = new SceneFrameWriter.Atlases[]{withCompanions, withoutCompanions};
            int[] expectedFlags = {
                Capabilities.DRAW_PASSTHROUGH | Capabilities.COMPANION_NORMAL | Capabilities.COMPANION_SPECULAR,
                Capabilities.DRAW_PASSTHROUGH
            };

            for (int frameIndex = 0; frameIndex < atlasesByFrame.length; frameIndex++) {
                var camera = new CameraRenderState();
                assertTrue(WorldScene.begin(camera, 70.0F));
                TerrainSource frameSource = TerrainSource.current();
                assertFalse(frameSource.available());
                WorldScene.beginTerrainExtraction(frameSource, null, atlasesByFrame[frameIndex], 2L);
                frameSource.extract(null, WorldScene.WRITER);
                SceneResources.GUARD.extracted();
                WorldScene.applyTerrainCapabilities(frameSource.available(), TITAN_PROFILE, true, true, true, 3, true);

                int flags = WorldScene.WRITER.terrainFlags();
                assertEquals(expectedFlags[frameIndex], flags);
                assertEquals(0, flags & Capabilities.EXACT_PRIMITIVE_MATERIAL);
                assertEquals(0, flags & Capabilities.PURE_VOXEL_AO);
                assertEquals(0, flags & Capabilities.VERTEX_POSITION_KNOWN);
                assertEquals(0, flags & Capabilities.SHADER_REPLACEABLE);
                assertEquals(0, flags & Capabilities.RESIDENT_360_SCENE);
                assertEquals(flags, WorldScene.drawCapabilities(false, true));
                assertEquals(Capabilities.L1_PER_DRAW, WorldScene.WRITER.takeoverLevel());
                assertTrue(WorldScene.status().contains("terrain=UnavailableTerrainSource"));
                assertTrue(WorldScene.status().contains(" L1 "));

                WorldScene.enterWorld(camera);
                DrawCapture.pop();
                SceneResources.GUARD.worldEnded();
                WorldScene.hand(new Matrix4f(), null);
                WorldScene.finish();

                assertEquals(errorsBefore, SceneResources.GUARD.errors(), "frame " + frameIndex);
                assertEquals(epochBefore, TerrainResidency.WORLD.epoch(), "frame " + frameIndex);
                assertEquals(0, WorldScene.WRITER.sections(), "frame " + frameIndex);
            }
        } finally {
            WorldScene.reset();
            ExtractionProfile.freeze(prevProfile);
            vetoField.setBoolean(null, prevVeto);
            externalField.setBoolean(null, prevExternal);
            evidence.clear();
            evidence.addAll(prevEvidence);
        }
    }

    @Test
    void admittedVanillaTerrainAdvertisesProducedCapabilitiesAndPostWorldPhase() throws Exception {
        Field vetoField = TerrainGate.class.getDeclaredField("veto");
        Field externalField = TerrainGate.class.getDeclaredField("external");
        Field evidenceField = TerrainGate.class.getDeclaredField("EVIDENCE");
        vetoField.setAccessible(true);
        externalField.setAccessible(true);
        evidenceField.setAccessible(true);

        boolean prevVeto = vetoField.getBoolean(null);
        boolean prevExternal = externalField.getBoolean(null);
        @SuppressWarnings("unchecked")
        Set<String> evidence = (Set<String>) evidenceField.get(null);
        Set<String> prevEvidence = Set.copyOf(evidence);
        ExtractionProfile prevProfile = ExtractionProfile.current();

        try {
            vetoField.setBoolean(null, false);
            externalField.setBoolean(null, false);
            evidence.clear();
            ExtractionProfile.freeze(TITAN_PROFILE);

            TerrainSource source = TerrainSource.current();
            assertInstanceOf(VanillaTerrainAdapter.class, source);
            assertTrue(source.available());
            assertEquals(TerrainUploadPhase.POST_WORLD, source.uploadPhase());

            var atlases = new SceneFrameWriter.Atlases(1L, 6L, 7L, 1024, 512, 5);
            WorldScene.WRITER.begin(1L, 1L, 0, atlases, 2L);

            WorldScene.applyTerrainCapabilities(true, TITAN_PROFILE, true, true, true, 3, true);
            assertEquals(
                Capabilities.EXACT_PRIMITIVE_MATERIAL
                    | Capabilities.PURE_VOXEL_AO
                    | Capabilities.VERTEX_POSITION_KNOWN
                    | Capabilities.SHADER_REPLACEABLE
                    | Capabilities.RESIDENT_360_SCENE
                    | Capabilities.COMPANION_NORMAL
                    | Capabilities.COMPANION_SPECULAR,
                WorldScene.WRITER.terrainFlags());
            assertEquals(Capabilities.L3_EXCLUSIVE_RESIDENT, WorldScene.WRITER.takeoverLevel());

            WorldScene.applyTerrainCapabilities(true, TITAN_PROFILE, true, true, true, 3, false);
            assertEquals(
                Capabilities.EXACT_PRIMITIVE_MATERIAL
                    | Capabilities.PURE_VOXEL_AO
                    | Capabilities.VERTEX_POSITION_KNOWN
                    | Capabilities.SHADER_REPLACEABLE
                    | Capabilities.COMPANION_NORMAL
                    | Capabilities.COMPANION_SPECULAR,
                WorldScene.WRITER.terrainFlags());
            assertEquals(Capabilities.L2_PREP_ELISION, WorldScene.WRITER.takeoverLevel());

            WorldScene.applyTerrainCapabilities(true, TITAN_PROFILE, true, true, false, 0, false);
            assertEquals(
                Capabilities.EXACT_PRIMITIVE_MATERIAL
                    | Capabilities.PURE_VOXEL_AO
                    | Capabilities.VERTEX_POSITION_KNOWN
                    | Capabilities.COMPANION_NORMAL
                    | Capabilities.COMPANION_SPECULAR,
                WorldScene.WRITER.terrainFlags());
            assertEquals(Capabilities.L1_PER_DRAW, WorldScene.WRITER.takeoverLevel());
        } finally {
            WorldScene.reset();
            ExtractionProfile.freeze(prevProfile);
            vetoField.setBoolean(null, prevVeto);
            externalField.setBoolean(null, prevExternal);
            evidence.clear();
            evidence.addAll(prevEvidence);
        }
    }
}
