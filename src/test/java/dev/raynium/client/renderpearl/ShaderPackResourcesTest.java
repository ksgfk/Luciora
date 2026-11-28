package dev.raynium.client.renderpearl;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotEquals;

import java.util.TreeMap;
import net.minecraft.resources.Identifier;
import org.junit.jupiter.api.Test;

class ShaderPackResourcesTest {
    @Test
    void compilerAndPackerIdentityIndependentlyInvalidateSameSource() {
        var descriptor = Identifier.parse("test:example.shader.json");
        var sources = new TreeMap<Identifier, String>();
        sources.put(Identifier.parse("test:example.hlsl"), "shader");
        String first = ShaderPackResources.cacheKey("packer1", "dx1", "bridge", descriptor, "{}", sources);
        assertEquals(first, ShaderPackResources.cacheKey("packer1", "dx1", "bridge", descriptor, "{}", sources));
        assertNotEquals(first, ShaderPackResources.cacheKey("packer2", "dx1", "bridge", descriptor, "{}", sources));
        assertNotEquals(first, ShaderPackResources.cacheKey("packer1", "dx2", "bridge", descriptor, "{}", sources));
        assertNotEquals(first, ShaderPackResources.cacheKey("packer1", "dx1", "bridge2", descriptor, "{}", sources));
    }
}
