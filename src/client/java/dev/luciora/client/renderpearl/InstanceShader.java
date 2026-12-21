package dev.luciora.client.renderpearl;

import com.mojang.blaze3d.pipeline.RenderPipeline;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import com.mojang.renderpearl.api.pipeline.ShaderType;
import dev.luciora.client.WorldScene;
import java.util.regex.Pattern;

/** Keep the original shader body, projection and fragment interface for eligible vanilla inputs. */
final class InstanceShader {
    private static final Pattern INPUT = Pattern.compile(
            "layout\\s*\\(\\s*location\\s*=\\s*\\d+\\s*\\)\\s*in\\s+([iu]?vec[234])\\s+(Position|Color|UV0|UV1|UV2|Normal)\\s*;");
    private static final Pattern ENTRY = Pattern.compile("void\\s+main\\s*\\(\\s*\\)\\s*\\{");
    private static final String RIGID = """
            layout(location=0) in vec3 LocalPos;
            layout(location=1) in vec2 LocalUV;
            layout(location=2) in vec3 LocalNormal;
            layout(location=3) in vec4 InstColor;
            layout(location=4) in ivec2 InstUV1;
            layout(location=5) in ivec2 InstUV2;
            layout(location=6) in vec4 Col0;
            layout(location=7) in vec4 Col1;
            layout(location=8) in vec4 Col2;
            layout(location=9) in vec4 Col3;
            layout(location=10) in vec4 InstUvRect;
            void main() {
                mat4 pose = mat4(Col0, Col1, Col2, Col3);
                Position = (pose * vec4(LocalPos, 1)).xyz;
                Normal = normalize(transpose(inverse(mat3(pose))) * LocalNormal);
                Color = InstColor.bgra;
                UV0 = mix(InstUvRect.xz, InstUvRect.yw, LocalUV);
                UV1 = InstUV1;
                UV2 = InstUV2;
            """;
    private static final String PARTICLES = """
            layout(location=0) in vec2 CornerPos;
            layout(location=1) in vec2 CornerUvMask;
            layout(location=2) in vec4 InstPosScale;
            layout(location=3) in vec4 InstRot;
            layout(location=4) in vec4 InstUvRect;
            layout(location=5) in vec4 InstColor;
            layout(location=6) in ivec2 InstUV2;
            void main() {
                vec3 corner = vec3(CornerPos, 0);
                vec3 v = 2.0 * cross(InstRot.xyz, corner);
                Position = InstPosScale.xyz + (corner + InstRot.w * v + cross(InstRot.xyz, v)) * InstPosScale.w;
                UV0 = mix(InstUvRect.xz, InstUvRect.yw, CornerUvMask);
                Color = InstColor.bgra;
                UV2 = InstUV2;
            """;

    private InstanceShader() {
    }

    static String mode(RenderPipeline pipeline) {
        if (!WorldScene.MANAGED || pipeline.getPrimitiveTopology() != PrimitiveTopology.QUADS
                || !pipeline.getLocation().getNamespace().equals("minecraft")) {
            return null;
        }
        return switch (pipeline.getShaders().get(ShaderType.VERTEX).toString()) {
            case "minecraft:core/entity" -> "entity";
            case "minecraft:core/particle" -> "particle";
            default -> null;
        };
    }

    static String adapt(String source, String mode) {
        var inputs = INPUT.matcher(source);
        if (inputs.results().count() != ("entity".equals(mode) ? 6 : 4) || !ENTRY.matcher(source).find()) {
            return null;
        }
        return ENTRY.matcher(inputs.replaceAll("$1 $2;")).replaceFirst("entity".equals(mode) ? RIGID : PARTICLES);
    }
}
