package dur.android.natives.android.view;

import android.hardware.input.InputManagerGlobal;
import android.view.MotionEvent;
import java.util.ArrayDeque;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicLong;

/** Velocity for the pointer samples actually received by the Windows host. */
public final class VelocityTrackerNatives {
    private static final int MAX_SAMPLES = 20;
    private static final long HORIZON_MS = 100;
    private static final long STOP_MS = 40;
    private static final AtomicLong NEXT = new AtomicLong();
    private static final Map<Long, Tracker> TRACKERS = new ConcurrentHashMap<>();

    private record Sample(long time, float x, float y) {}
    private record Velocity(float x, float y) {}
    private static final class Tracker {
        final Map<Integer, ArrayDeque<Sample>> history = new HashMap<>();
        final Map<Integer, Velocity> velocity = new HashMap<>();
        int active = -1;
    }

    private VelocityTrackerNatives() {}

    public static String strategy(InputManagerGlobal manager) {
        return manager == null ? null : manager.getVelocityTrackerStrategy();
    }

    public static long nativeInitialize(int strategy) {
        long id = NEXT.incrementAndGet();
        TRACKERS.put(id, new Tracker());
        return id;
    }

    public static void nativeDispose(long id) { TRACKERS.remove(id); }

    public static void nativeClear(long id) {
        var tracker = TRACKERS.get(id);
        tracker.history.clear();
        tracker.velocity.clear();
        tracker.active = -1;
    }

    public static void nativeAddMovement(long id, MotionEvent event) {
        var tracker = TRACKERS.get(id);
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_CANCEL) nativeClear(id);
        if (action == MotionEvent.ACTION_CANCEL || event.getPointerCount() == 0) return;
        tracker.active = event.getPointerId(0);
        long now = event.getEventTime();
        for (int i = 0; i < event.getPointerCount(); i++) {
            var samples = tracker.history.computeIfAbsent(event.getPointerId(i), ignored -> new ArrayDeque<>());
            if (!samples.isEmpty() && now - samples.getLast().time > STOP_MS + HORIZON_MS) samples.clear();
            for (int h = 0; h < event.getHistorySize(); h++)
                addSample(samples, event.getHistoricalEventTime(h), event.getHistoricalX(i, h),
                        event.getHistoricalY(i, h));
            if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
                if (!samples.isEmpty() && now - samples.getLast().time > STOP_MS) samples.clear();
            } else {
                addSample(samples, now, event.getX(i), event.getY(i));
            }
        }
    }

    private static void addSample(ArrayDeque<Sample> samples, long time, float x, float y) {
        if (!samples.isEmpty() && time < samples.getLast().time) return;
        if (!samples.isEmpty() && time == samples.getLast().time) samples.removeLast();
        samples.addLast(new Sample(time, x, y));
        while (samples.size() > MAX_SAMPLES || time - samples.getFirst().time > HORIZON_MS)
            samples.removeFirst();
    }

    public static void nativeComputeCurrentVelocity(long id, int units, float max) {
        var tracker = TRACKERS.get(id);
        tracker.velocity.clear();
        for (var pointer : tracker.history.entrySet()) {
            var samples = pointer.getValue();
            if (samples.size() < 2) continue;
            long start = samples.getFirst().time;
            double t = 0, tt = 0, x = 0, y = 0, tx = 0, ty = 0;
            for (Sample sample : samples) {
                long elapsed = sample.time - start;
                t += elapsed;
                tt += (double) elapsed * elapsed;
                x += sample.x;
                y += sample.y;
                tx += elapsed * (double) sample.x;
                ty += elapsed * (double) sample.y;
            }
            int n = samples.size();
            double divisor = n * tt - t * t;
            if (divisor > 0)
                tracker.velocity.put(pointer.getKey(), new Velocity(
                        clamp(units * (n * tx - t * x) / divisor, max),
                        clamp(units * (n * ty - t * y) / divisor, max)));
        }
    }

    private static float clamp(double value, float max) {
        return (float) Math.max(-max, Math.min(max, value));
    }

    public static float nativeGetVelocity(long id, int axis, int pointer) {
        var tracker = TRACKERS.get(id);
        var velocity = tracker.velocity.get(pointer == -1 ? tracker.active : pointer);
        if (velocity == null) return 0;
        return switch (axis) {
            case MotionEvent.AXIS_X -> velocity.x;
            case MotionEvent.AXIS_Y -> velocity.y;
            default -> 0;
        };
    }

    public static boolean nativeIsAxisSupported(int axis) {
        return axis == MotionEvent.AXIS_X || axis == MotionEvent.AXIS_Y;
    }
}
