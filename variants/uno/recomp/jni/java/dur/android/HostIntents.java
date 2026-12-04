package dur.android;

import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.view.DurSoftwareDialog;
import java.net.URI;

public final class HostIntents {
    private HostIntents() {}

    public static void launch(Intent intent, int requestCode) {
        if (intent == null || requestCode >= 0 || !Intent.ACTION_VIEW.equals(intent.getAction())
                || intent.getComponent() != null || intent.getPackage() != null || intent.getData() == null)
            throw new ActivityNotFoundException("No Windows handler for this Android intent");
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
}
