package dev.luciora.gui;

import dev.luciora.config.BackendOption;
import dev.luciora.gui.LucioraVideoOptions.GraphicsApiChoice;
import net.minecraft.client.PreferredGraphicsApi;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNull;

class GraphicsApiChoiceTest {
    @Test
    void graphicsApiChoicesMapBetweenVanillaAndLucioraBackends() {
        assertEquals(GraphicsApiChoice.VANILLA_DEFAULT, GraphicsApiChoice.from(BackendOption.VANILLA, PreferredGraphicsApi.DEFAULT));
        assertEquals(GraphicsApiChoice.VANILLA_OPENGL, GraphicsApiChoice.from(BackendOption.VANILLA, PreferredGraphicsApi.OPENGL));
        assertEquals(GraphicsApiChoice.VANILLA_VULKAN, GraphicsApiChoice.from(BackendOption.VANILLA, PreferredGraphicsApi.VULKAN));
        assertEquals(GraphicsApiChoice.LUCIORA_VULKAN, GraphicsApiChoice.from(BackendOption.VULKAN, PreferredGraphicsApi.OPENGL));
        assertEquals(GraphicsApiChoice.LUCIORA_D3D12, GraphicsApiChoice.from(BackendOption.D3D12, PreferredGraphicsApi.VULKAN));

        assertEquals(PreferredGraphicsApi.OPENGL, GraphicsApiChoice.VANILLA_OPENGL.vanilla());
        assertEquals(BackendOption.VANILLA, GraphicsApiChoice.VANILLA_OPENGL.luciora());
        assertNull(GraphicsApiChoice.LUCIORA_VULKAN.vanilla());
        assertEquals(BackendOption.VULKAN, GraphicsApiChoice.LUCIORA_VULKAN.luciora());
        assertEquals("Luciora Vulkan", GraphicsApiChoice.LUCIORA_VULKAN.caption().getString());
        assertEquals("Luciora D3D12", GraphicsApiChoice.LUCIORA_D3D12.caption().getString());
    }
}
