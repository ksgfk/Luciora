package dev.luciora.client.reflex;

public enum ReflexMode {
    OFF, ON, ON_BOOST;

    public ReflexMode next() {
        return switch (this) {
            case OFF -> ON;
            case ON -> ON_BOOST;
            case ON_BOOST -> OFF;
        };
    }
}
