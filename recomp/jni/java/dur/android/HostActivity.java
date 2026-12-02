package dur.android;

import android.app.Activity;
import android.content.Context;

/**
 * The Activity a Unity game expects in UnityPlayer.currentActivity. Created on
 * the main Looper thread (so Activity.runOnUiThread posts to that thread, as on
 * a device). It has no window: Unity renders through the Windows player.
 */
public class HostActivity extends Activity {
    public HostActivity(Context base) {
        attachBaseContext(base);
    }

    @Override public Context getApplicationContext() { return getBaseContext(); }
    @Override public Object getSystemService(String name) { return getBaseContext().getSystemService(name); }
}
