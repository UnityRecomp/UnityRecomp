package dur.android;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.os.Bundle;
import android.view.DurSoftwareDialog;
import java.net.URI;

/**
 * Activity.startActivityForResult on the host (redirected here by WindowBindings).
 *
 * As ActivityTaskManager resolves an Intent on a device: an Activity of this app (named
 * explicitly, or matched by its manifest <intent-filter>s with MATCH_DEFAULT_ONLY) is
 * started in this process by HostActivityLauncher, with its result returned to the caller;
 * an http(s) address with no handler in the app opens in the Windows browser. Anything else
 * has no handler on this host and fails with ActivityNotFoundException, as on a device
 * where nothing handles the Intent.
 */
public final class HostIntents {
    private HostIntents() {}

    /** who: the Fragment (mWho) of the caller that asked for the result, or null. */
    public static void launch(Activity caller, String who, Intent intent, int requestCode, Bundle options) {
        if (intent == null)
            throw new NullPointerException("intent");
        String own = ownActivity(caller, intent);
        if (own != null) {
            HostActivityLauncher.start(caller, who, intent, own, requestCode);
            return;
        }
        launchExternal(intent, requestCode);
    }

    /** The class of the app's Activity the Intent resolves to, or null. */
    private static String ownActivity(Activity caller, Intent intent) {
        if (caller == null)
            return null;
        android.content.ComponentName component = intent.getComponent();
        if (component != null && !caller.getPackageName().equals(component.getPackageName()))
            return null;
        // a web address without a target opens in the browser (Android 12+: only verified
        // app links go to an app, and no domain is verified on this host)
        String scheme = intent.getScheme();
        if (component == null && intent.getPackage() == null
                && ("http".equalsIgnoreCase(scheme) || "https".equalsIgnoreCase(scheme)))
            return null;
        java.util.List<ResolveInfo> found = caller.getPackageManager().queryIntentActivities(intent,
                component != null ? 0 : PackageManager.MATCH_DEFAULT_ONLY);
        return found.isEmpty() || found.get(0).activityInfo == null ? null : found.get(0).activityInfo.name;
    }

    private static void launchExternal(Intent intent, int requestCode) {
        if (requestCode >= 0 || !Intent.ACTION_VIEW.equals(intent.getAction())
                || intent.getComponent() != null || intent.getPackage() != null || intent.getData() == null)
            throw new ActivityNotFoundException("No Windows handler for this Android intent: " + describe(intent));
        URI url;
        try {
            url = URI.create(intent.getDataString());
        } catch (IllegalArgumentException e) {
            throw new ActivityNotFoundException("Invalid web address");
        }
        if (!("https".equalsIgnoreCase(url.getScheme()) || "http".equalsIgnoreCase(url.getScheme()))
                || url.getHost() == null || url.getUserInfo() != null || !DurSoftwareDialog.openExternalUri(url.toASCIIString()))
            throw new ActivityNotFoundException("Windows could not open the web address");
    }

    /** Action and target only: no data URI or extras (they may carry tokens). */
    private static String describe(Intent intent) {
        return "action=" + intent.getAction() + " component=" + intent.getComponent() + " package=" + intent.getPackage();
    }
}
