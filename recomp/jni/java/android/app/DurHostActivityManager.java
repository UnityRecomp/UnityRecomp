package android.app;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import java.lang.management.ManagementFactory;

/**
 * ActivityManager on the host (UnityRecomp): memory figures are the
 * Windows machine's real ones, read through the JVM. Lives in android.app
 * because ActivityManager's constructor is package-private.
 */
public final class DurHostActivityManager extends ActivityManager {
    private DurHostActivityManager(Context context, Handler handler) {
        super(context, handler);
    }

    public static ActivityManager create(Context context) {
        Looper main = Looper.getMainLooper();
        return new DurHostActivityManager(context, main != null ? new Handler(main) : null);
    }

    @Override
    public void getMemoryInfo(MemoryInfo out) {
        com.sun.management.OperatingSystemMXBean os =
                (com.sun.management.OperatingSystemMXBean) ManagementFactory.getOperatingSystemMXBean();
        out.totalMem = os.getTotalMemorySize();
        out.availMem = os.getFreeMemorySize();
        out.threshold = out.totalMem / 16;
        out.lowMemory = out.availMem < out.threshold;
    }

    @Override
    public boolean isLowRamDevice() {
        MemoryInfo m = new MemoryInfo();
        getMemoryInfo(m);
        return m.totalMem < (1L << 30);
    }
}
