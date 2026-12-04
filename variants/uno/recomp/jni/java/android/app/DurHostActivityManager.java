package android.app;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import java.lang.management.ManagementFactory;
import java.util.List;

/**
 * ActivityManager on the host (UnityRecomp): memory figures are the
 * Windows machine's real ones, read through the JVM. Lives in android.app
 * because ActivityManager's constructor is package-private.
 */
public final class DurHostActivityManager extends ActivityManager {
    private final String packageName;

    private DurHostActivityManager(Context context, Handler handler) {
        super(context, handler);
        packageName = context.getPackageName();
    }

    public static ActivityManager create(Context context) {
        Looper main = Looper.getMainLooper();
        return new DurHostActivityManager(context, main != null ? new Handler(main) : null);
    }

    @Override
    public List<RunningAppProcessInfo> getRunningAppProcesses() {
        var own = new RunningAppProcessInfo(packageName, Process.myPid(), new String[] {packageName});
        own.uid = Process.myUid();
        return List.of(own);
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
