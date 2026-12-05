package dev.raynium.client.terrain;
import com.mojang.blaze3d.vertex.StagingBuffer;
public interface TerrainDrain {
    interface Dispatcher {
        void raynium$resetVertexAddresses();
    }

    void raynium$trackVertices(int layer);
    boolean raynium$drain(StagingBuffer.Uploader uploader);
}
