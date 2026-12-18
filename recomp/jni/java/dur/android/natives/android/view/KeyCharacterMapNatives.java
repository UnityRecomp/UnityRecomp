package dur.android.natives.android.view;

import android.os.Parcel;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import java.lang.reflect.Constructor;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicLong;

/**
 * KeyCharacterMap of the host (libinput's KeyCharacterMap on a device). The host has
 * one keyboard, Android's virtual keyboard (device -1, Virtual.kcm: a full keyboard),
 * which is how Windows keys reach the views; the empty map is the one a device with
 * no key character map file gets. Keys hold their behaviors in the order libinput
 * keeps them (the last one declared first, the base behavior last), and character,
 * fallback, match and event lookups follow libinput's rules over that list.
 */
public final class KeyCharacterMapNatives {
    private KeyCharacterMapNatives() {}

    private record Behavior(int meta, char character, int fallback) {}
    private record Key(char label, char number, List<Behavior> behaviors) {}
    private record Layout(int type, TreeMap<Integer, Key> keys) {}
    private record Native(Layout layout, int deviceId) {}

    private static final int SHIFT = KeyEvent.META_SHIFT_ON, CAPS = KeyEvent.META_CAPS_LOCK_ON,
            NUM = KeyEvent.META_NUM_LOCK_ON, ALT = KeyEvent.META_ALT_ON,
            CTRL = KeyEvent.META_CTRL_ON, META = KeyEvent.META_META_ON;

    private static final Layout EMPTY = new Layout(0, new TreeMap<>());
    private static final Layout VIRTUAL = virtualLayout();
    private static final AtomicLong NEXT = new AtomicLong();
    private static final Map<Long, Native> MAPS = new ConcurrentHashMap<>();

    /** The KeyCharacterMap of Android's virtual keyboard, the host's keyboard (InputDevice -1). */
    public static KeyCharacterMap virtualKeyboard() {
        return create(new Native(VIRTUAL, KeyCharacterMap.VIRTUAL_KEYBOARD));
    }

    private static KeyCharacterMap create(Native map) {
        long ptr = NEXT.incrementAndGet();
        MAPS.put(ptr, map);
        try {
            Constructor<KeyCharacterMap> c = KeyCharacterMap.class.getDeclaredConstructor(long.class);
            c.setAccessible(true);
            return c.newInstance(ptr);
        } catch (ReflectiveOperationException e) {
            MAPS.remove(ptr);
            throw new IllegalStateException("KeyCharacterMap(long) of the framework could not be created", e);
        }
    }

    private static Native map(long ptr) {
        Native map = MAPS.get(ptr);
        if (map == null)
            throw new IllegalStateException("KeyCharacterMap " + ptr + " was disposed");
        return map;
    }

    // ---- the framework's natives

    public static long nativeReadFromParcel(Parcel parcel) {
        int deviceId = parcel.readInt();
        Layout layout = parcel.readInt() == VIRTUAL.type ? VIRTUAL : EMPTY;
        long ptr = NEXT.incrementAndGet();
        MAPS.put(ptr, new Native(layout, deviceId));
        return ptr;
    }

    public static void nativeWriteToParcel(long ptr, Parcel parcel) {
        Native map = map(ptr);
        parcel.writeInt(map.deviceId);
        parcel.writeInt(map.layout.type);
    }

    public static void nativeDispose(long ptr) { MAPS.remove(ptr); }

    public static char nativeGetCharacter(long ptr, int keyCode, int metaState) {
        Behavior b = behavior(map(ptr).layout, keyCode, metaState);
        return b != null ? b.character : 0;
    }

    public static boolean nativeGetFallbackAction(long ptr, int keyCode, int metaState,
            KeyCharacterMap.FallbackAction outFallbackAction) {
        outFallbackAction.keyCode = 0;
        outFallbackAction.metaState = 0;
        Behavior b = behavior(map(ptr).layout, keyCode, metaState);
        if (b == null || b.fallback == 0)
            return false;
        outFallbackAction.keyCode = b.fallback;
        outFallbackAction.metaState = metaState & ~b.meta;
        return true;
    }

    public static char nativeGetNumber(long ptr, int keyCode) {
        Key key = map(ptr).layout.keys.get(keyCode);
        return key != null ? key.number : 0;
    }

    public static char nativeGetMatch(long ptr, int keyCode, char[] chars, int metaState) {
        Key key = map(ptr).layout.keys.get(keyCode);
        char result = 0;
        if (key == null)
            return result;
        // the most general behavior giving one of the characters; an exact meta match wins
        for (Behavior b : key.behaviors) {
            if (b.character == 0)
                continue;
            for (char c : chars) {
                if (b.character == c) {
                    result = c;
                    if ((b.meta & metaState) == b.meta)
                        return result;
                    break;
                }
            }
        }
        return result;
    }

    public static char nativeGetDisplayLabel(long ptr, int keyCode) {
        Key key = map(ptr).layout.keys.get(keyCode);
        return key != null ? key.label : 0;
    }

    public static int nativeGetKeyboardType(long ptr) { return map(ptr).layout.type; }

    public static KeyEvent[] nativeGetEvents(long ptr, char[] chars) {
        Native map = map(ptr);
        long now = SystemClock.uptimeMillis();
        List<KeyEvent> events = new ArrayList<>();
        for (char ch : chars) {
            int keyCode = 0, meta = 0;
            boolean found = false;
            for (var entry : map.layout.keys.entrySet()) {
                Behavior general = null;
                for (Behavior b : entry.getValue().behaviors)
                    if (b.character == ch)
                        general = b;
                if (general != null) {
                    keyCode = entry.getKey();
                    meta = general.meta;
                    found = true;
                    break;
                }
            }
            if (!found)
                return null;
            int current = 0;
            if ((meta & SHIFT) != 0) {
                current = SHIFT | KeyEvent.META_SHIFT_LEFT_ON;
                events.add(key(map, now, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_SHIFT_LEFT, current));
            }
            if ((meta & CAPS) != 0) {
                events.add(key(map, now, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_CAPS_LOCK, current | CAPS));
                events.add(key(map, now, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_CAPS_LOCK, current | CAPS));
                current |= CAPS;
            }
            if ((meta & NUM) != 0) {
                events.add(key(map, now, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_NUM_LOCK, current | NUM));
                events.add(key(map, now, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_NUM_LOCK, current | NUM));
                current |= NUM;
            }
            events.add(key(map, now, KeyEvent.ACTION_DOWN, keyCode, current));
            events.add(key(map, now, KeyEvent.ACTION_UP, keyCode, current));
            if ((meta & NUM) != 0) {
                events.add(key(map, now, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_NUM_LOCK, current));
                current &= ~NUM;
                events.add(key(map, now, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_NUM_LOCK, current));
            }
            if ((meta & CAPS) != 0) {
                events.add(key(map, now, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_CAPS_LOCK, current));
                current &= ~CAPS;
                events.add(key(map, now, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_CAPS_LOCK, current));
            }
            if ((meta & SHIFT) != 0)
                events.add(key(map, now, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_SHIFT_LEFT, 0));
        }
        return events.toArray(new KeyEvent[0]);
    }

    public static KeyCharacterMap nativeObtainEmptyKeyCharacterMap(int deviceId) {
        return create(new Native(EMPTY, deviceId));
    }

    public static boolean nativeEquals(long ptr1, long ptr2) {
        return map(ptr1).layout == map(ptr2).layout;
    }

    // ---- libinput's lookup rules

    private static KeyEvent key(Native map, long time, int action, int keyCode, int meta) {
        return new KeyEvent(time, time, action, keyCode, 0, meta, map.deviceId, 0, 0, InputDevice.SOURCE_KEYBOARD);
    }

    private static Behavior behavior(Layout layout, int keyCode, int metaState) {
        Key key = layout.keys.get(keyCode);
        if (key == null)
            return null;
        for (Behavior b : key.behaviors)
            if (matches(metaState, b.meta))
                return b;
        return null;
    }

    /** KeyCharacterMap::matchesMetaState: CTRL, ALT and META must match exactly. */
    private static boolean matches(int event, int behavior) {
        if ((event & behavior) != behavior)
            return false;
        int exact = CTRL | KeyEvent.META_CTRL_LEFT_ON | KeyEvent.META_CTRL_RIGHT_ON
                | ALT | KeyEvent.META_ALT_LEFT_ON | KeyEvent.META_ALT_RIGHT_ON
                | META | KeyEvent.META_META_LEFT_ON | KeyEvent.META_META_RIGHT_ON;
        int unmatched = event & ~behavior & exact;
        unmatched = pair(unmatched, behavior, CTRL, KeyEvent.META_CTRL_LEFT_ON | KeyEvent.META_CTRL_RIGHT_ON);
        unmatched = pair(unmatched, behavior, ALT, KeyEvent.META_ALT_LEFT_ON | KeyEvent.META_ALT_RIGHT_ON);
        unmatched = pair(unmatched, behavior, META, KeyEvent.META_META_LEFT_ON | KeyEvent.META_META_RIGHT_ON);
        return unmatched == 0;
    }

    private static int pair(int unmatched, int behavior, int either, int sides) {
        if ((behavior & either) != 0)
            return unmatched & ~sides;
        if ((behavior & sides) != 0)
            return unmatched & ~either;
        return unmatched;
    }

    // ---- Virtual.kcm (frameworks/native/data/keyboards), type FULL

    private static final class Builder {
        final TreeMap<Integer, Key> keys = new TreeMap<>();
        /** Behaviors as declared in the .kcm; libinput keeps them last-declared first. */
        void key(int code, char label, char number, Behavior... declared) {
            List<Behavior> list = new ArrayList<>(List.of(declared));
            java.util.Collections.reverse(list);
            keys.put(code, new Key(label, number, List.copyOf(list)));
        }
    }

    private static Behavior on(int meta, char c) { return new Behavior(meta, c, 0); }
    private static Behavior fallback(int meta, int keyCode) { return new Behavior(meta, (char) 0, keyCode); }

    private static Layout virtualLayout() {
        Builder k = new Builder();
        for (int i = 0; i < 26; i++) {
            char lower = (char) ('a' + i), upper = (char) ('A' + i);
            k.key(KeyEvent.KEYCODE_A + i, upper, (char) 0,
                    on(0, lower), on(SHIFT, upper), on(CAPS, upper), on(SHIFT | CAPS, lower));
        }
        String shifted = ")!@#$%^&*(";
        for (int i = 0; i < 10; i++) {
            char digit = (char) ('0' + i);
            k.key(KeyEvent.KEYCODE_0 + i, digit, digit, on(0, digit), on(SHIFT, shifted.charAt(i)));
        }
        symbol(k, KeyEvent.KEYCODE_GRAVE, '`', '~');
        symbol(k, KeyEvent.KEYCODE_MINUS, '-', '_');
        symbol(k, KeyEvent.KEYCODE_EQUALS, '=', '+');
        symbol(k, KeyEvent.KEYCODE_LEFT_BRACKET, '[', '{');
        symbol(k, KeyEvent.KEYCODE_RIGHT_BRACKET, ']', '}');
        symbol(k, KeyEvent.KEYCODE_BACKSLASH, '\\', '|');
        symbol(k, KeyEvent.KEYCODE_SEMICOLON, ';', ':');
        symbol(k, KeyEvent.KEYCODE_APOSTROPHE, '\'', '"');
        symbol(k, KeyEvent.KEYCODE_COMMA, ',', '<');
        symbol(k, KeyEvent.KEYCODE_PERIOD, '.', '>');
        symbol(k, KeyEvent.KEYCODE_SLASH, '/', '?');
        k.key(KeyEvent.KEYCODE_AT, '@', (char) 0, on(0, '@'));
        k.key(KeyEvent.KEYCODE_POUND, '#', '#', on(0, '#'));
        k.key(KeyEvent.KEYCODE_STAR, '*', '*', on(0, '*'));
        k.key(KeyEvent.KEYCODE_PLUS, '+', '+', on(0, '+'));
        k.key(KeyEvent.KEYCODE_SPACE, ' ', (char) 0, on(0, ' '),
                fallback(ALT, KeyEvent.KEYCODE_SEARCH), fallback(META, KeyEvent.KEYCODE_SEARCH),
                fallback(CTRL, KeyEvent.KEYCODE_LANGUAGE_SWITCH));
        k.key(KeyEvent.KEYCODE_ENTER, (char) 0, (char) 0, on(0, '\n'));
        k.key(KeyEvent.KEYCODE_TAB, (char) 0, (char) 0, on(0, '\t'));
        k.key(KeyEvent.KEYCODE_ESCAPE, (char) 0, (char) 0, fallback(0, KeyEvent.KEYCODE_BACK),
                fallback(ALT, KeyEvent.KEYCODE_HOME), fallback(META, KeyEvent.KEYCODE_HOME),
                fallback(CTRL, KeyEvent.KEYCODE_MENU));
        int[] padFallback = { KeyEvent.KEYCODE_INSERT, KeyEvent.KEYCODE_MOVE_END, KeyEvent.KEYCODE_DPAD_DOWN,
                KeyEvent.KEYCODE_PAGE_DOWN, KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_DPAD_CENTER,
                KeyEvent.KEYCODE_DPAD_RIGHT, KeyEvent.KEYCODE_MOVE_HOME, KeyEvent.KEYCODE_DPAD_UP,
                KeyEvent.KEYCODE_PAGE_UP };
        for (int i = 0; i < 10; i++) {
            char digit = (char) ('0' + i);
            k.key(KeyEvent.KEYCODE_NUMPAD_0 + i, digit, digit, fallback(0, padFallback[i]), on(NUM, digit));
        }
        k.key(KeyEvent.KEYCODE_NUMPAD_DOT, '.', '.', fallback(0, KeyEvent.KEYCODE_FORWARD_DEL), on(NUM, '.'));
        k.key(KeyEvent.KEYCODE_NUMPAD_DIVIDE, '/', (char) 0, on(0, '/'));
        k.key(KeyEvent.KEYCODE_NUMPAD_MULTIPLY, '*', (char) 0, on(0, '*'));
        k.key(KeyEvent.KEYCODE_NUMPAD_SUBTRACT, '-', (char) 0, on(0, '-'));
        k.key(KeyEvent.KEYCODE_NUMPAD_ADD, '+', (char) 0, on(0, '+'));
        k.key(KeyEvent.KEYCODE_NUMPAD_COMMA, ',', (char) 0, on(0, ','));
        k.key(KeyEvent.KEYCODE_NUMPAD_EQUALS, '=', (char) 0, on(0, '='));
        k.key(KeyEvent.KEYCODE_NUMPAD_LEFT_PAREN, '(', (char) 0, on(0, '('));
        k.key(KeyEvent.KEYCODE_NUMPAD_RIGHT_PAREN, ')', (char) 0, on(0, ')'));
        k.key(KeyEvent.KEYCODE_NUMPAD_ENTER, (char) 0, (char) 0, on(0, '\n'));
        return new Layout(KeyCharacterMap.FULL, k.keys);
    }

    private static void symbol(Builder k, int code, char base, char shift) {
        k.key(code, base, (char) 0, on(0, base), on(SHIFT, shift));
    }
}
