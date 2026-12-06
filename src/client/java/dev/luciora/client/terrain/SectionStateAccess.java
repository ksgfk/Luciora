package dev.luciora.client.terrain;

public interface SectionStateAccess {
    record State(SectionPayload payload, int readyMask) {}
    State luciora$state();
    void luciora$retireState(long activeEpoch);
    long luciora$captureGen();
    int luciora$captureSlot();
    void luciora$setCaptureSlot(long generation, int slot);
}
