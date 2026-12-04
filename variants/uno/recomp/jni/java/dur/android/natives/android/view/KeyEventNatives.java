package dur.android.natives.android.view;

import java.util.concurrent.atomic.AtomicInteger;

public final class KeyEventNatives {
    private static final AtomicInteger NEXT = new AtomicInteger();

    private KeyEventNatives() {}

    public static int nativeNextId() {
        return 0xc0000000 | (NEXT.incrementAndGet() & 0x3fffffff);
    }
}
