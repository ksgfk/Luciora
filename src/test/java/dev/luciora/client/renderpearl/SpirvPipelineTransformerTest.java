package dev.luciora.client.renderpearl;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.client.renderpearl.spirv.SpirvModule;
import dev.luciora.client.renderpearl.spirv.SpirvPipelineTransformer;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.List;
import java.util.Map;
import org.junit.jupiter.api.Assertions;
import org.junit.jupiter.api.Test;

class SpirvPipelineTransformerTest {
    private static final String FRAGMENT = "#version 450\nlayout(location=0) out vec4 color; void main(){color=vec4(1);}";
    private static SpirvPipelineTransformer.Program transform(String vs, String fs, boolean points) {
        var program = SpirvPipelineTransformer.transform(
            GlslTranslator.compile(vs, "test.vert", true), GlslTranslator.compile(fs, "test.frag", false), Map.of(),
            List.of(new SpirvPipelineTransformer.Attribute("pos", 0, 12, false, 0, "FLOAT", 32, 3)), points, false);
        for (boolean vertex : List.of(false, true)) {
            var stage = vertex ? program.vertex() : program.fragment();
            for (byte[] bytes : List.of(stage.vulkan(), stage.d3d())) {
                var roundtrip = new SpirvModule(ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).asIntBuffer()).bytes();
                Assertions.assertArrayEquals(bytes, roundtrip);
            }
            GlslTranslator.hlsl(stage, vertex);
        }
        return program;
    }
    @Test
    void lowersDecoratedMatrixAndNestedArrayAddressesWithoutMemberMacros() {
        var program = transform("""
            #version 450
            struct Bone {mat2x3 basis;vec4 color;};
            layout(std140,row_major,binding=0) uniform Globals {Bone bones[16];mat3 normal;float time;} data;
            layout(push_constant,std430) uniform Push {mat2 transform[2];} push;
            layout(location=0) in vec3 pos;
            float scale(float time) {return time + data.time;}
            void main() {
                Bone b=data.bones[gl_VertexIndex%16];
                gl_Position=vec4(data.normal*b.basis*(push.transform[gl_VertexIndex%2]*pos.xy),scale(b.color.x));
            }
            """, FRAGMENT, false);
        String hlsl = GlslTranslator.hlsl(program.vertex(), true);
        assertTrue(hlsl.contains("uint4"));
        assertFalse(hlsl.contains("#define time"));
        assertEquals(32, program.pushBytes());
    }
    @Test
    void prunesArrayAndFlatOutputsAndPrivatizesPointSize() {
        var program = transform("""
            #version 450
            layout(location=0) flat out int unusedID;
            layout(location=1) noperspective out vec4 orphan[2];
            layout(location=3) centroid out vec2 uv;
            void setSize(float x){if(x>0)gl_PointSize=x;}
            void main(){setSize(gl_VertexIndex); unusedID=3; orphan[0]=vec4(1);orphan[1]=vec4(2);uv=vec2(1);gl_Position=vec4(uv,0,1);}
            """, """
            #version 450
            layout(location=3) centroid in vec2 uv;
            layout(location=0) out vec4 color;
            void main(){color=vec4(uv,0,1);}
            """, false);
        String vs = GlslTranslator.hlsl(program.vertex(), true);
        assertFalse(vs.contains("TEXCOORD1"));
        assertTrue(vs.contains("TEXCOORD3"));
    }
    @Test
    void pairsPointCoordAndPullsPointVerticesWithoutGlobals() {
        var program = transform("""
            #version 450
            layout(location=0) in vec3 pos;
            void main(){gl_Position=vec4(pos,1);gl_PointSize=float(2+gl_InstanceIndex);}
            """, """
            #version 450
            layout(location=0) out vec4 color;void main(){color=vec4(gl_PointCoord,0,1);}
            """, true);
        assertTrue(program.bindings().isEmpty());
        String vs = GlslTranslator.hlsl(program.vertex(), true);
        assertTrue(vs.contains("LcPointIndices"));
        assertTrue(vs.contains("LcPointVertex0"));
        assertTrue(vs.contains("LcDrawParams"));
    }
    @Test
    void keepsOnlyTheConsumedMemberOfAnInterfaceBlock() {
        var program = transform("""
            #version 450
            layout(location=0) out Link { vec4 dead[2]; flat int live; } outputData;
            void main() {
                outputData.dead[gl_VertexIndex & 1] = vec4(1);
                outputData.live = gl_VertexIndex + 3; gl_Position = vec4(0,0,0,1);
            }
            """, """
            #version 450
            layout(location=2) flat in int live;
            layout(location=0) out vec4 color;
            void main() { color = vec4(live); }
            """, false);
        String source = GlslTranslator.hlsl(program.vertex(), true);
        assertTrue(source.contains("TEXCOORD2"));
        assertFalse(source.contains("TEXCOORD0"));
    }

    @Test
    void rejectsTruncatedInstructions() {
        var buffer = ByteBuffer.allocate(24).order(ByteOrder.LITTLE_ENDIAN).asIntBuffer();
        buffer.put(new int[] {0x07230203, 0x10500, 0, 2, 0, 2 << 16}).flip();
        assertThrows(IllegalArgumentException.class, () -> new SpirvModule(buffer));
    }
}
