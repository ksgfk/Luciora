package dev.luciora.client.terrain;

public interface PayloadOwner {
    SectionPayload luciora$payload();
    void luciora$payload(SectionPayload payload);
    default int luciora$readyMask() {
        return 0;
    }
}
