package dur.android;

import android.view.Display;
import android.view.DisplayInfo;
import java.awt.GraphicsEnvironment;
import java.awt.DisplayMode;

/** Only a desktop display actually exposed by the local OS. No fabricated refresh or physical DPI. */
final class HostDisplaySnapshot {
    record Geometry(int width, int height, int dpi, int refresh) {
        Geometry {
            if (width <= 0 || height <= 0 || dpi <= 0 || refresh <= 0)
                throw new IllegalArgumentException("Incomplete display observation");
        }
    }
    static Geometry observe() {
        try {
            if (GraphicsEnvironment.isHeadless()) return null;
            DisplayMode mode = GraphicsEnvironment.getLocalGraphicsEnvironment().getDefaultScreenDevice().getDisplayMode();
            int width = HostRuntime.displayWidth, height = HostRuntime.displayHeight, dpi = HostRuntime.displayDpi;
            // Do not mix measurements from two different displays or scaled virtual desktops.
            if (mode.getWidth() != width || mode.getHeight() != height || dpi <= 0 || mode.getRefreshRate() <= 0) return null;
            return new Geometry(width, height, dpi, mode.getRefreshRate());
        } catch (RuntimeException | LinkageError | java.awt.AWTError e) { return null; }
    }
    static DisplayInfo describe(Geometry g) {
        if (g == null) return null;
        DisplayInfo d = new DisplayInfo();
        d.displayId = Display.DEFAULT_DISPLAY;
        d.name = "Host desktop display";
        d.uniqueId = "host:default-display"; // local display object key, not hardware identity
        d.type = Display.TYPE_UNKNOWN;
        d.state = d.committedState = Display.STATE_UNKNOWN;
        d.logicalWidth = d.appWidth = g.width();
        d.logicalHeight = d.appHeight = g.height();
        d.logicalDensityDpi = Math.round(g.dpi() * (160f / 96f));
        d.physicalXDpi = d.physicalYDpi = Float.NaN;
        d.rotation = android.view.Surface.ROTATION_0; // desktop coordinate space
        d.modeId = d.defaultModeId = 1;
        d.supportedModes = new Display.Mode[]{new Display.Mode(1,g.width(),g.height(),g.refresh())};
        d.renderFrameRate = g.refresh();
        d.colorMode = Display.COLOR_MODE_DEFAULT;
        d.supportedColorModes = new int[]{Display.COLOR_MODE_DEFAULT};
        return d;
    }
}
