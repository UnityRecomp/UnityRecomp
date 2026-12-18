package dur.android;

import android.app.Activity;
import android.app.ActivityClient;
import android.app.ActivityManager.TaskDescription;
import android.content.ComponentName;
import android.content.Intent;
import android.os.Binder;
import android.os.IBinder;
import android.view.DurSoftwareDialog;
import dur.android.gen.DurActivityClientBase;
import java.util.concurrent.ConcurrentHashMap;

/**
 * The local task of this app's Windows window: what ActivityTaskManager keeps for each
 * Activity record on a device. Each Activity gets its own token; an Activity started for a
 * result (HostActivityLauncher) remembers its caller and request code, and finishing it
 * (Activity.finish -> ActivityClient.finishActivity) closes it and delivers the result to the
 * caller's onActivityResult on the main Looper, as the system does.
 */
final class HostActivityTask extends DurActivityClientBase {
    private static final HostActivityTask TASK = new HostActivityTask();
    private static volatile boolean installed;

    static final class Record {
        final IBinder token = new Binder();
        volatile Activity activity;
        final Activity caller;
        final String who;        // the caller's Fragment (mWho) that asked, or null
        final int requestCode;
        volatile boolean finished;
        boolean started;
        boolean resumed;

        Record(Activity caller, String who, int requestCode) {
            this.caller = caller;
            this.who = who;
            this.requestCode = requestCode;
        }
    }

    private final ConcurrentHashMap<IBinder, Record> records = new ConcurrentHashMap<>();
    private TaskDescription description;

    private static void install() {
        if (!installed) {
            synchronized (HostActivityTask.class) {
                if (!installed) {
                    ActivityClient.setActivityClientController(TASK);
                    installed = true;
                }
            }
        }
    }

    /** Token of the launcher Activity (no caller). */
    static IBinder attach() {
        install();
        Record r = new Record(null, null, -1);
        TASK.records.put(r.token, r);
        return r.token;
    }

    /** Record of an Activity this app starts itself (caller null and requestCode < 0: not for a result). */
    static Record register(Activity caller, String who, int requestCode) {
        install();
        Record r = new Record(caller, who, requestCode);
        TASK.records.put(r.token, r);
        return r;
    }

    static void forget(Record record) {
        TASK.records.remove(record.token, record);
    }

    private Record record(IBinder token) {
        Record r = token == null ? null : records.get(token);
        if (r == null)
            throw new IllegalArgumentException("Unknown host activity token");
        return r;
    }

    @Override public void setTaskDescription(IBinder token, TaskDescription description) {
        record(token);
        this.description = new TaskDescription(description);
        if (this.description.getLabel() != null)
            DurSoftwareDialog.setTaskLabel(this.description.getLabel());
    }

    @Override public boolean finishActivity(IBinder token, int resultCode, Intent resultData, int finishTask) {
        Record r = record(token);
        synchronized (r) {
            if (r.finished)
                return true;
            if (r.activity == null)  // the launcher Activity has no auxiliary Activity instance
                throw Unimplemented.report("finishActivity of the launcher Activity (the Windows window stays open)");
            r.finished = true;
        }
        HostActivityLauncher.finish(r, resultCode, resultData);
        return true;
    }

    @Override public String getCallingPackage(IBinder token) {
        Record r = record(token);
        return r.caller != null && r.requestCode >= 0 ? r.caller.getPackageName() : null;
    }

    @Override public ComponentName getCallingActivity(IBinder token) {
        Record r = record(token);
        return r.caller != null && r.requestCode >= 0 ? r.caller.getComponentName() : null;
    }

    @Override public boolean isTopOfTask(IBinder token) {
        record(token);
        return HostActivityLauncher.isTop(token);
    }

    @Override public int getTaskForActivity(IBinder token, boolean onlyRoot) {
        record(token);
        return 1;  // a single task: the game's window
    }

    /**
     * The window animation for the next Activity switch. The host has no Android windows to
     * animate (the Activities share the game's Windows window), so there is nothing to apply.
     */
    @Override public void overridePendingTransition(IBinder token, String packageName, int enterAnim, int exitAnim,
                                                    int backgroundColor) {
        record(token);
    }

    // lifecycle reports an Activity sends to the system: this task is the system here
    @Override public void activityResumed(IBinder token, boolean handleSplashScreenExit) { record(token); }
    @Override public void activityPaused(IBinder token) { record(token); }
    @Override public void activityStopped(IBinder token, android.os.Bundle state, android.os.PersistableBundle persistent,
                                          CharSequence description) { record(token); }
    @Override public void activityDestroyed(IBinder token) { records.remove(token); }
    @Override public void activityIdle(IBinder token, android.content.res.Configuration config, boolean stopProfiling) { record(token); }
}
