package dev.luciora.bridge;

import dev.luciora.bridge.LatencyDriver.BeginResult;
import dev.luciora.bridge.LatencyDriver.Pacing;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;

import static dev.luciora.bridge.NativeRuntime.bind;
import static dev.luciora.bridge.NativeRuntime.check;
import static dev.luciora.bridge.NativeRuntime.destructor;
import static dev.luciora.bridge.NativeRuntime.downcallFailure;
import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

/** The native slot belongs to this runtime until submitted or cancelled. */
public final class FrameBridge {
    private final NativeRuntime owner;
    private final MethodHandle begin, submit, cancel;
    private final MemorySegment pacing, slot, id, paced, present, result;
    private MemorySegment current = MemorySegment.NULL;

    FrameBridge(NativeRuntime owner, SymbolLookup lib, Arena arena) {
        this.owner = owner;
        begin = bind(lib, "frame_begin", ADDRESS, ADDRESS, ADDRESS, ADDRESS, ADDRESS);
        submit = bind(lib, "frame_submit", ADDRESS, ADDRESS, ADDRESS);
        cancel = destructor(lib, "frame_cancel");
        pacing = arena.allocate(SurfaceLayouts.PACING_DESC);
        slot = arena.allocate(ADDRESS);
        id = arena.allocate(JAVA_LONG);
        paced = arena.allocate(JAVA_INT);
        present = arena.allocate(FrameLayouts.PRESENT_DESC);
        result = arena.allocate(FrameLayouts.PRESENT_RESULT);
    }

    BeginResult begin(MemorySegment surface, Pacing config) {
        owner.checkThread();
        if (current.address() != 0 || config == null || config.reflexMode() == null || config.waitTimeoutMs() < 0 || config.minimumIntervalUs() < 0) {
            return new BeginResult(LatencyDriver.INVALID_ARGUMENT, 0, false);
        }
        SurfaceLayouts.writePacing(pacing, config);
        try {
            int status = (int) begin.invokeExact(surface, pacing, slot, id, paced);
            current = slot.get(ADDRESS, 0);
            return new BeginResult(status, id.get(JAVA_LONG, 0), paced.get(JAVA_INT, 0) != 0);
        } catch (Throwable failure) { throw downcallFailure(failure); }
    }

    public void beginRedraw(long surface, boolean vsync) {
        check("frame_begin", owner.surface().beginFrame(surface, Pacing.unpaced(vsync)).status());
    }

    MemorySegment current() {
        owner.checkThread();
        if (current.address() == 0) throw new IllegalStateException("No open frame");
        return current;
    }

    public void cancel() {
        owner.checkThread();
        if (current.address() == 0) return;
        try {
            cancel.invokeExact(current);
            current = MemorySegment.NULL;
        } catch (Throwable failure) { throw downcallFailure(failure); }
    }

    public FrameLayouts.PresentResult submit(int width, int height, float r, float g, float b, float a, boolean recreate) {
        var frame = current();
        FrameLayouts.writePresent(present, width, height, r, g, b, a, recreate);
        try {
            int status = (int) submit.invokeExact(frame, present, result);
            current = MemorySegment.NULL;
            check("frame_submit", status);
            return FrameLayouts.decode(result);
        } catch (Throwable failure) { throw downcallFailure(failure); }
    }
}
