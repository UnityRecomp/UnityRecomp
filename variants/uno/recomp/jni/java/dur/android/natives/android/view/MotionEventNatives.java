package dur.android.natives.android.view;

import android.graphics.Matrix;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.MotionEvent.PointerCoords;
import android.view.MotionEvent.PointerProperties;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;

/** Stores the Android event data for input received by the Windows software dialog. */
public final class MotionEventNatives {
    private static final AtomicInteger NEXT_HANDLE = new AtomicInteger();
    private static final AtomicInteger NEXT_EVENT = new AtomicInteger();
    private static final ConcurrentHashMap<Long, Event> EVENTS = new ConcurrentHashMap<>();
    private static final int CURRENT = Integer.MIN_VALUE;

    private record Sample(long time, PointerCoords[] coords) {}
    private static final class Event {
        int id, device, source, display, action, flags, edge, meta, buttons, classification, actionButton;
        long downTime;
        float dx, dy, xPrecision, yPrecision;
        float cursorX = Float.NaN, cursorY = Float.NaN;
        PointerProperties[] properties;
        final ArrayList<Sample> samples = new ArrayList<>();
        Sample sample(int index) { return samples.get(index == CURRENT ? samples.size() - 1 : index); }
    }

    private MotionEventNatives() {}

    private static Event get(long handle) {
        Event event = EVENTS.get(handle);
        if (event == null) throw new IllegalStateException("MotionEvent is not initialized");
        return event;
    }

    private static long set(long handle, Event event) {
        if (handle == 0) handle = Integer.toUnsignedLong(NEXT_HANDLE.incrementAndGet());
        EVENTS.put(handle, event);
        return handle;
    }

    private static PointerCoords[] copy(PointerCoords[] source, int count, float dx, float dy) {
        if (count < 1 || source.length < count) throw new IllegalArgumentException("invalid pointer count");
        PointerCoords[] coords = new PointerCoords[count];
        for (int i = 0; i < count; i++) {
            coords[i] = new PointerCoords(source[i]);
            coords[i].x += dx;
            coords[i].y += dy;
        }
        return coords;
    }

    public static long nativeInitialize(long handle, int device, int source, int display, int action,
            int flags, int edge, int meta, int buttons, int classification, float dx, float dy,
            float xPrecision, float yPrecision, long downTime, long time, int count,
            PointerProperties[] properties, PointerCoords[] coords) {
        Event event = new Event();
        event.id = NEXT_EVENT.incrementAndGet();
        event.device = device;
        event.source = source;
        event.display = display;
        event.action = action;
        event.flags = flags;
        event.edge = edge;
        event.meta = meta;
        event.buttons = buttons;
        event.classification = classification;
        event.dx = dx;
        event.dy = dy;
        event.xPrecision = xPrecision;
        event.yPrecision = yPrecision;
        event.downTime = downTime;
        event.properties = Arrays.stream(properties, 0, count).map(PointerProperties::new)
                .toArray(PointerProperties[]::new);
        event.samples.add(new Sample(time, copy(coords, count, -dx, -dy)));
        return set(handle, event);
    }

    public static long nativeCopy(long dest, long source, boolean includeHistory) {
        Event original = get(source);
        var latest = original.sample(CURRENT);
        long handle = nativeInitialize(dest, original.device, original.source, original.display,
                original.action, original.flags, original.edge, original.meta, original.buttons,
                original.classification, original.dx, original.dy, original.xPrecision, original.yPrecision,
                original.downTime, latest.time, original.properties.length, original.properties, latest.coords);
        Event duplicate = get(handle);
        duplicate.id = original.id;
        duplicate.actionButton = original.actionButton;
        duplicate.cursorX = original.cursorX;
        duplicate.cursorY = original.cursorY;
        duplicate.samples.clear();
        int start = includeHistory ? 0 : original.samples.size() - 1;
        for (int i = start; i < original.samples.size(); i++) {
            Sample sample = original.samples.get(i);
            duplicate.samples.add(new Sample(sample.time, copy(sample.coords, sample.coords.length, 0, 0)));
        }
        return handle;
    }

    public static void nativeDispose(long p) { EVENTS.remove(p); }
    public static int nativeGetId(long p) { return get(p).id; }
    public static int nativeGetDeviceId(long p) { return get(p).device; }
    public static int nativeGetSource(long p) { return get(p).source; }
    public static void nativeSetSource(long p, int source) { get(p).source = source; }
    public static int nativeGetDisplayId(long p) { return get(p).display; }
    public static void nativeSetDisplayId(long p, int display) { get(p).display = display; }
    public static int nativeGetAction(long p) { return get(p).action; }
    public static void nativeSetAction(long p, int action) { get(p).action = action; }
    public static int nativeGetFlags(long p) { return get(p).flags; }
    public static void nativeSetFlags(long p, int flags) { get(p).flags = flags; }
    public static int nativeGetEdgeFlags(long p) { return get(p).edge; }
    public static void nativeSetEdgeFlags(long p, int flags) { get(p).edge = flags; }
    public static int nativeGetMetaState(long p) { return get(p).meta; }
    public static int nativeGetButtonState(long p) { return get(p).buttons; }
    public static void nativeSetButtonState(long p, int state) { get(p).buttons = state; }
    public static int nativeGetClassification(long p) { return get(p).classification; }
    public static int nativeGetActionButton(long p) { return get(p).actionButton; }
    public static void nativeSetActionButton(long p, int button) { get(p).actionButton = button; }
    public static float nativeGetXOffset(long p) { return get(p).dx; }
    public static float nativeGetYOffset(long p) { return get(p).dy; }
    public static float nativeGetXPrecision(long p) { return get(p).xPrecision; }
    public static float nativeGetYPrecision(long p) { return get(p).yPrecision; }
    public static float nativeGetXCursorPosition(long p) { return get(p).cursorX; }
    public static float nativeGetYCursorPosition(long p) { return get(p).cursorY; }
    public static void nativeSetCursorPosition(long p, float x, float y) {
        Event event = get(p);
        event.cursorX = x;
        event.cursorY = y;
    }
    public static long nativeGetDownTimeNanos(long p) { return get(p).downTime; }
    public static void nativeSetDownTimeNanos(long p, long time) { get(p).downTime = time; }
    public static long nativeGetEventTimeNanos(long p, int history) { return get(p).sample(history).time; }
    public static int nativeGetHistorySize(long p) { return get(p).samples.size() - 1; }
    public static int nativeGetPointerCount(long p) { return get(p).properties.length; }
    public static int nativeGetPointerId(long p, int index) { return get(p).properties[index].id; }
    public static int nativeGetToolType(long p, int index) { return get(p).properties[index].toolType; }
    public static void nativeGetPointerProperties(long p, int index, PointerProperties out) {
        out.copyFrom(get(p).properties[index]);
    }
    public static int nativeFindPointerIndex(long p, int id) {
        var properties = get(p).properties;
        for (int i = 0; i < properties.length; i++) if (properties[i].id == id) return i;
        return -1;
    }
    public static boolean nativeIsTouchEvent(long p) {
        Event event = get(p);
        if ((event.source & InputDevice.SOURCE_CLASS_POINTER) == 0) return false;
        return switch (event.action & MotionEvent.ACTION_MASK) {
            case MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP, MotionEvent.ACTION_MOVE,
                    MotionEvent.ACTION_CANCEL, MotionEvent.ACTION_OUTSIDE,
                    MotionEvent.ACTION_POINTER_DOWN, MotionEvent.ACTION_POINTER_UP -> true;
            default -> false;
        };
    }
    public static void nativeOffsetLocation(long p, float x, float y) {
        Event event = get(p);
        event.dx += x;
        event.dy += y;
    }
    public static float nativeGetRawAxisValue(long p, int axis, int index, int history) {
        return get(p).sample(history).coords[index].getAxisValue(axis);
    }
    public static float nativeGetAxisValue(long p, int axis, int index, int history) {
        Event event = get(p);
        float value = event.sample(history).coords[index].getAxisValue(axis);
        return switch (axis) {
            case MotionEvent.AXIS_X -> value + event.dx;
            case MotionEvent.AXIS_Y -> value + event.dy;
            default -> value;
        };
    }
    public static void nativeGetPointerCoords(long p, int index, int history, PointerCoords out) {
        Event event = get(p);
        out.copyFrom(event.sample(history).coords[index]);
        out.x += event.dx;
        out.y += event.dy;
    }
    public static void nativeAddBatch(long p, long time, PointerCoords[] coords, int meta) {
        Event event = get(p);
        event.samples.add(new Sample(time, copy(coords, event.properties.length, -event.dx, -event.dy)));
        event.meta |= meta;
    }
}
