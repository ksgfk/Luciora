package dev.luciora.render;

import dev.luciora.config.LucioraConfig;
import java.nio.file.Path;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

class LucioraRenderSessionTest {
    @Test
    void onlyAnActiveBackendCanCreateASession(@TempDir Path dir) {
        var vanilla = LucioraConfig.load(dir, "VANILLA");
        assertThrows(IllegalStateException.class, () -> new LucioraRenderSession(vanilla, dir));
        var active = new LucioraRenderSession(LucioraConfig.load(dir, "VULKAN"), dir);
        assertEquals(1, active.backends().length);
        assertEquals("Vulkan", active.backends()[0].getName());
        assertThrows(IllegalStateException.class, active::frames);
        assertThrows(IllegalStateException.class, active::atlas);
    }
}
