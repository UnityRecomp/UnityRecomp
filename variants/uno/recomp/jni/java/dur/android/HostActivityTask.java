package dur.android;

import android.app.ActivityClient;
import android.app.ActivityManager.TaskDescription;
import android.os.Binder;
import android.os.IBinder;
import android.view.DurSoftwareDialog;
import dur.android.gen.DurActivityClientBase;

/** The local task record for the launcher's Windows task. */
final class HostActivityTask extends DurActivityClientBase {
    private final IBinder token = new Binder();
    private TaskDescription description;

    static IBinder attach() {
        HostActivityTask task = new HostActivityTask();
        ActivityClient.setActivityClientController(task);
        return task.token;
    }

    @Override public void setTaskDescription(IBinder token, TaskDescription description) {
        if (token != this.token) throw new IllegalArgumentException("Unknown host activity token");
        this.description = new TaskDescription(description);
        if (this.description.getLabel() != null)
            DurSoftwareDialog.setTaskLabel(this.description.getLabel());
    }
}
