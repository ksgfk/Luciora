package dev.raynium.bridge;

/** Registered passes execute in event order, with registration order breaking ties. */
public sealed interface WorldPass permits WorldDrawPass, WorldImagePass {
    int event();
}
