package dev.luciora.bootstrap;

import com.google.gson.JsonElement;
import com.google.gson.JsonObject;
import com.google.gson.JsonParser;
import dev.luciora.config.LucioraConfig;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.HashSet;
import java.util.Set;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

class LucioraMixinPluginTest {
    @TempDir Path dir;

    @Test
    void mixinJsonRegistersPluginAndDisablesRuntimeMixinsWhenVanillaIsActive() throws IOException {
        JsonObject mixins;
        try (var stream = LucioraMixinPluginTest.class.getResourceAsStream("/luciora.client.mixins.json")) {
            assertNotNull(stream);
            mixins = JsonParser.parseReader(new InputStreamReader(stream, StandardCharsets.UTF_8)).getAsJsonObject();
        }
        assertEquals(LucioraMixinPlugin.class.getName(), mixins.get("plugin").getAsString());
        String pkg = mixins.get("package").getAsString();
        Set<String> declared = new HashSet<>();
        for (JsonElement entry : mixins.getAsJsonArray("client")) {
            declared.add(pkg + "." + entry.getAsString());
        }
        Set<String> settingsOnly = Set.of(
                pkg + ".OptionsMixin",
                pkg + ".VideoSettingsScreenMixin"
        );
        assertTrue(declared.containsAll(settingsOnly));
        assertEquals(7, declared.size());
        assertEquals("dev.luciora.mixin", pkg);

        var d3d12 = LucioraConfig.load(dir.resolve("d3d12"), "D3D12", true);
        var vulkan = LucioraConfig.load(dir.resolve("vulkan"), "VULKAN", true);
        var vanilla = LucioraConfig.load(dir.resolve("vanilla"), "VANILLA", true);

        for (String mixin : declared) {
            assertTrue(LucioraMixinPlugin.isMixinEnabled(d3d12, mixin), mixin);
            assertTrue(LucioraMixinPlugin.isMixinEnabled(vulkan, mixin), mixin);
            assertEquals(settingsOnly.contains(mixin), LucioraMixinPlugin.isMixinEnabled(vanilla, mixin), mixin);
        }
        assertFalse(LucioraMixinPlugin.isMixinEnabled(vanilla, pkg + ".FutureRenderMixin"));
    }
}
