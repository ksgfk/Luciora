package dev.luciora.diagnostics;

import jdk.jfr.Category;
import jdk.jfr.Event;
import jdk.jfr.Label;
import jdk.jfr.Name;
import jdk.jfr.StackTrace;
import jdk.jfr.Timespan;

/** Owner-thread submission intervals. Native enqueue is included in enqueue. */
@Name("dev.luciora.BatchSubmit")
@Label("Batch submission")
@Category("Luciora")
@StackTrace(false)
public final class BatchSubmitEvent extends Event {
    public long sequence;
    @Timespan(Timespan.NANOSECONDS)
    public long enqueue;
    @Timespan(Timespan.NANOSECONDS)
    public long nativeEnqueue;
    @Timespan(Timespan.NANOSECONDS)
    public long reclaim;
    @Timespan(Timespan.NANOSECONDS)
    public long nextTape;
    @Timespan(Timespan.NANOSECONDS)
    public long publish;
}
