package dur.android;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.res.AssetManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.util.DisplayMetrics;

/**
 * Context.createConfigurationContext() of the host (ContextImpl's on a device): the
 * same app, files and services as the context it is made from, with Resources of
 * that context's Configuration updated by the override (locale, night mode, font
 * scale, density...), and a Theme of its own built from those Resources.
 */
final class HostConfigurationContext extends ContextWrapper {
    private final Configuration override;
    private final Resources resources;
    private Resources.Theme theme;
    private int themeResource;

    HostConfigurationContext(HostContext app, Configuration base, Configuration override) {
        super(app);
        this.override = new Configuration(override);
        Resources parent = app.getResources();
        Configuration config = new Configuration(base);
        config.updateFrom(override);
        DisplayMetrics metrics = new DisplayMetrics();
        metrics.setTo(parent.getDisplayMetrics());
        // Resources take the density of the Configuration (ResourcesImpl.updateConfiguration)
        resources = new Resources(parent.getAssets(), metrics, config);
    }

    private HostContext app() { return (HostContext) getBaseContext(); }

    @Override public Context createConfigurationContext(Configuration overrideConfiguration) {
        if (overrideConfiguration == null)
            throw new IllegalArgumentException("overrideConfiguration must not be null");
        Configuration merged = new Configuration(override);
        merged.updateFrom(overrideConfiguration);
        return app().configurationContext(merged);
    }

    @Override public Resources getResources() { return resources; }
    @Override public AssetManager getAssets() { return resources.getAssets(); }

    @Override public synchronized void setTheme(int resid) {
        if (themeResource != resid) {
            themeResource = resid;
            theme = null;
        }
    }

    @Override public synchronized Resources.Theme getTheme() {
        if (theme == null) {
            theme = resources.newTheme();
            theme.applyStyle(app().themeStyle(themeResource), true);
        }
        return theme;
    }

    @Override public int getThemeResId() { return themeResource; }
}
