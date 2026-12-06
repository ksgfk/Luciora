package dev.luciora.client.terrain;
import com.mojang.blaze3d.vertex.StagingBuffer;
public interface TerrainDrain {
    interface Dispatcher {
        void luciora$resetVertexAddresses();
    }

    void luciora$trackVertices(int layer);
    boolean luciora$drain(StagingBuffer.Uploader uploader);
}
