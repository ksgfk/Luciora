package dev.luciora.bridge;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;

import static java.lang.foreign.ValueLayout.ADDRESS;

public final class UiBridge {
    private final FrameBridge frames;
    private final MethodHandle submit;
    private final MemorySegment desc;

    UiBridge(FrameBridge frames, SymbolLookup lib, Arena arena) {
        this.frames = frames;
        submit = NativeRuntime.bind(lib, "frame_submit_ui", ADDRESS, ADDRESS);
        desc = arena.allocate(UiLayouts.UI_FRAME_DESC);
    }

    public void submit(UiLayouts.UiFrame ui) {
        var current = frames.current();
        UiLayouts.writeFrame(desc, ui);
        try {
            NativeRuntime.check("frame_submit_ui", (int) submit.invokeExact(current, desc));
        } catch (Throwable failure) { throw NativeRuntime.downcallFailure(failure); }
    }
}
