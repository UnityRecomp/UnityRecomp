package dur.android;

import android.graphics.Point;
import android.graphics.Rect;
import android.view.Display;
import android.view.Surface;

/** Geometry of the host display and the software window's client area. */
final class HostWindowService extends dur.android.gen.DurWindowManagerBase {
    private void requireDisplay(int display) {
        if (display != Display.DEFAULT_DISPLAY)
            throw new IllegalArgumentException("Unknown host display " + display);
    }

    @Override public boolean hasNavigationBar(int display) {
        requireDisplay(display);
        return false;
    }

    @Override public void getInitialDisplaySize(int display, Point out) {
        requireDisplay(display);
        out.set(HostRuntime.displayWidth, HostRuntime.displayHeight);
    }

    @Override public void getBaseDisplaySize(int display, Point out) { getInitialDisplaySize(display, out); }

    @Override public int getInitialDisplayDensity(int display) {
        requireDisplay(display);
        return Math.round(HostRuntime.displayDpi * (160f / 96));
    }

    @Override public int getBaseDisplayDensity(int display) { return getInitialDisplayDensity(display); }
    @Override public int getDefaultDisplayRotation() { return Surface.ROTATION_0; }
    @Override public float getCurrentAnimatorScale() { return android.view.DurSoftwareDialog.systemAnimationScale(); }
    @Override public boolean useBLAST() { return false; } // Windows presents the software client bitmap.

    @Override public void getStableInsets(int display, Rect out) {
        requireDisplay(display);
        out.setEmpty();
    }
}
