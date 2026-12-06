package dev.luciora.client.renderpearl;

import dev.luciora.bridge.SrpShaderInterface;
import java.util.HashMap;
import java.util.Map;

/** Maps the active bindings of a baked target to Minecraft vertex and uniform names. */
record ShaderVariantRoutes(Map<String, LucioraPrograms.Input> inputs, Map<String, LucioraPrograms.Resource> resources, int pushBytes) {
    record Uniform(String name, String type, String format) {}

    static String shape(String type) {
        return type.startsWith("isampler") || type.startsWith("usampler") ? type.substring(1) : type;
    }

    static ShaderVariantRoutes resolve(SrpShaderInterface iface, Map<Integer, String> attributes, Map<String, Uniform> names) {
        return resolve(iface, attributes, names, false);
    }

    private static ShaderVariantRoutes resolve(SrpShaderInterface iface, Map<Integer, String> attributes, Map<String, Uniform> names, boolean world) {
        if (iface.stages() != 3 || iface.constants().size() > 1)
            throw new IllegalArgumentException("Incompatible Minecraft raster interface");
        var inputs = new HashMap<String, LucioraPrograms.Input>();
        for (var v : iface.vertices()) {
            String name = attributes.get(v.index());
            if (name == null || !"TEXCOORD".equalsIgnoreCase(v.semantic()) || v.width() < 1 || v.width() > 4)
                throw new IllegalArgumentException("Unknown Minecraft vertex input " + v);
            String type = switch (v.component()) {
                case 0 -> v.width() == 1 ? "float" : "vec" + v.width();
                case 1 -> v.width() == 1 ? "int" : "ivec" + v.width();
                case 2 -> v.width() == 1 ? "uint" : "uvec" + v.width();
                default -> throw new IllegalArgumentException("Unknown vertex component " + v);
            };
            if (inputs.put(name, new LucioraPrograms.Input(v.index(), type)) != null)
                throw new IllegalArgumentException("Duplicate Minecraft vertex input " + name);
        }
        var samplers = new HashMap<String, SrpShaderInterface.Binding>();
        for (var b : iface.bindings())
            if (b.kind() == 9)
                samplers.put(b.name(), b);
        var resources = new HashMap<String, LucioraPrograms.Resource>();
        for (var b : iface.bindings()) {
            if (b.kind() == 9)
                continue;
            if (world && b.name().equals("PerView") && b.kind() == 0 && b.group() == 0 && b.count() == 1)
                continue;
            if (iface.d3d12DrawBases() && b.name().equals("LcDrawBases") && b.group() == 3 && b.kind() == 0)
                continue;
            if (b.group() == 3 && (b.kind() == 0 && b.name().equals("LcDrawParams") ||
                                   b.kind() == 3 && (b.name().equals("LcPointIndices") || b.name().startsWith("LcPointVertex"))))
                continue;
            var u = names.get(b.name());
            if (u == null || b.count() != 1)
                throw new IllegalArgumentException("Unknown Minecraft binding " + b);
            int kind = switch (shape(u.type())) {
                case "ubo" -> 0;
                case "samplerBuffer" -> 5;
                case "sampler2D", "samplerCube", "sampler2DArray", "samplerCubeArray" -> 7;
                default -> throw new IllegalArgumentException("Unsupported Minecraft uniform " + u);
            };
            if (kind != b.kind())
                throw new IllegalArgumentException("Resource kind mismatch for " + u.name());
            var sampler = samplers.remove(b.name() + "State");
            if (sampler != null && (kind != 7 || sampler.group() != b.group() || sampler.count() != 1))
                throw new IllegalArgumentException("Incompatible sampler for " + b.name());
            var route = new LucioraPrograms.Resource(b.group(), b.slot(), u.type(), sampler == null ? -1 : sampler.slot(), u.format());
            if (resources.put(u.name(), route) != null)
                throw new IllegalArgumentException("Duplicate Minecraft uniform " + u.name());
        }
        if (!samplers.isEmpty())
            throw new IllegalArgumentException("Unpaired Minecraft samplers " + samplers.keySet());
        return new ShaderVariantRoutes(Map.copyOf(inputs), Map.copyOf(resources), iface.constants().isEmpty() ? 0 : iface.constants().getFirst().bytes());
    }

    static ShaderVariantRoutes fromCatalog(SrpShaderInterface iface, Map<String, LucioraPrograms.Input> inputs, Map<String, LucioraPrograms.Resource> resources) {
        return fromCatalog(iface, inputs, resources, false);
    }

    static ShaderVariantRoutes fromCatalog(SrpShaderInterface iface, Map<String, LucioraPrograms.Input> inputs, Map<String, LucioraPrograms.Resource> resources, boolean world) {
        var attributes = new HashMap<Integer, String>();
        inputs.forEach((name, input) -> attributes.put(input.location(), name));
        var names = new HashMap<String, Uniform>();
        resources.forEach((name, r) -> names.put(name, new Uniform(name, r.type(), r.texelFormat())));
        return resolve(iface, attributes, names, world);
    }
}
