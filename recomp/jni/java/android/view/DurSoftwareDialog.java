package android.view;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Rect;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.inputmethod.EditorInfo;
import java.lang.reflect.Field;
import java.util.IdentityHashMap;

/** A WindowManager host for framework dialog decor rendered to a software bitmap. */
public final class DurSoftwareDialog {
    private static final IdentityHashMap<View, DurSoftwareDialog> windows = new IdentityHashMap<>();
    private static final Field runQueue = runQueueField();

    private static Field runQueueField() {
        try {
            Field field = View.class.getDeclaredField("mRunQueue");
            field.setAccessible(true);
            return field;
        } catch (NoSuchFieldException exception) {
            throw new IllegalStateException("The framework View queue could not be located", exception);
        }
    }
    private final View decor;
    private final Handler handler;
    private final Runnable tick = () -> {
        try {
            frame();
        } catch (RuntimeException | Error failure) {
            android.util.Log.e("dur-host", "Android dialog frame failed", failure);
            throw failure;
        }
    };
    private long handle;
    private long downTime;
    private Bitmap bitmap;
    private int[] pixels;
    private int width, height;
    private boolean tracedLayout;
    private int frames;

    private DurSoftwareDialog(View decor) {
        this.decor = decor;
        handler = new Handler(Looper.myLooper());
    }

    public static WindowMetrics metrics(Context context) {
        var dm = context.getResources().getDisplayMetrics();
        return new WindowMetrics(new Rect(0, 0, dm.widthPixels, dm.heightPixels), WindowInsets.CONSUMED, dm.density);
    }

    public static Display display(Context context) {
        var dm = context.getResources().getDisplayMetrics();
        DisplayInfo info = new DisplayInfo();
        info.name = "Windows display";
        info.appWidth = info.logicalWidth = dm.widthPixels;
        info.appHeight = info.logicalHeight = dm.heightPixels;
        info.logicalDensityDpi = dm.densityDpi;
        info.physicalXDpi = dm.xdpi;
        info.physicalYDpi = dm.ydpi;
        info.state = Display.STATE_ON;
        return new Display(null, Display.DEFAULT_DISPLAY, info, context.getResources());
    }

    public static synchronized void addView(View view, ViewGroup.LayoutParams params) {
        if (windows.containsKey(view))
            throw new IllegalStateException("View already has a native window");
        DurSoftwareDialog window = new DurSoftwareDialog(view);
        try {
            window.open(params);
        } catch (RuntimeException | Error failure) {
            android.util.Log.e("dur-host", "Android dialog window failed to open", failure);
            throw failure;
        }
        windows.put(view, window);
    }

    public static synchronized void updateViewLayout(View view, ViewGroup.LayoutParams params) {
        DurSoftwareDialog window = windows.get(view);
        if (window == null)
            throw new IllegalArgumentException("Unknown view");
        view.setLayoutParams(params);
        view.requestLayout();
    }

    public static synchronized void removeView(View view) {
        DurSoftwareDialog window = windows.remove(view);
        if (window != null)
            window.close();
    }

    private void open(ViewGroup.LayoutParams params) {
        var dm = decor.getResources().getDisplayMetrics();
        int maxWidth = Math.max(1, (int) (dm.widthPixels * 0.9f));
        int maxHeight = Math.max(1, (int) (dm.heightPixels * 0.9f));
        measure(params, maxWidth, maxHeight);
        width = Math.max(1, decor.getMeasuredWidth());
        height = Math.max(1, decor.getMeasuredHeight());
        decor.setLayoutParams(params);
        bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
        pixels = new int[width * height];
        String title = params instanceof WindowManager.LayoutParams lp ? lp.getTitle().toString() : null;
        handle = createWindow(width, height, title);
        if (handle == 0) {
            bitmap.recycle();
            throw new IllegalStateException("Unable to create the Windows dialog");
        }
        handler.post(tick);
    }

    /**
     * The frame clock of legacy view Animations (View.startAnimation).
     *
     * On a device ViewRootImpl owns the window's AttachInfo, whose mDrawingTime
     * is the time each frame is drawn at; ViewGroup.dispatchDraw hands it to
     * Animation.getTransformation. ViewRootImpl cannot be built here (it creates
     * SurfaceFlinger surfaces), so the decor is not attached and draws at time 0.
     * Advancing time by the real time elapsed between frames is the same as
     * moving every started animation's start time back by it: done here for each
     * animation in the tree (AnimationSet children included), without
     * Animation.setStartTime, which would restart it and its listeners.
     */
    private static final Field animationStart = animationStartField();
    private long lastFrame = -1;

    private static Field animationStartField() {
        try {
            Field field = android.view.animation.Animation.class.getDeclaredField("mStartTime");
            field.setAccessible(true);
            return field;
        } catch (NoSuchFieldException exception) {
            throw new IllegalStateException("The framework Animation start time could not be located", exception);
        }
    }

    private void advanceAnimations(View view, long elapsed) throws IllegalAccessException {
        if (view.getAnimation() != null)
            advance(view.getAnimation(), elapsed);
        if (view instanceof ViewGroup group)
            for (int index = 0; index < group.getChildCount(); index++)
                advanceAnimations(group.getChildAt(index), elapsed);
    }

    private static void advance(android.view.animation.Animation animation, long elapsed) throws IllegalAccessException {
        long start = animationStart.getLong(animation);
        if (start != android.view.animation.Animation.START_ON_FIRST_FRAME)
            animationStart.setLong(animation, start - elapsed);
        if (animation instanceof android.view.animation.AnimationSet set)
            for (var child : set.getAnimations())
                advance(child, elapsed);
    }

    private void close() {
        handler.removeCallbacks(tick);
        if (handle != 0) {
            updateBrowsers(decor, 0, false);
            destroyWindow(handle);
            handle = 0;
            bitmap.recycle();
        }
    }

    private void measure(ViewGroup.LayoutParams params, int maxWidth, int maxHeight) {
        decor.measure(spec(params.width, maxWidth), spec(params.height, maxHeight));
    }

    private static int spec(int requested, int limit) {
        if (requested == ViewGroup.LayoutParams.WRAP_CONTENT)
            return View.MeasureSpec.makeMeasureSpec(limit, View.MeasureSpec.AT_MOST);
        return View.MeasureSpec.makeMeasureSpec(requested > 0 ? Math.min(requested, limit) : limit, View.MeasureSpec.EXACTLY);
    }

    private void frame() {
        if (handle == 0)
            return;
        pumpWindow(handle);
        // input and posted actions run app code, which may dismiss this dialog (close():
        // window destroyed, bitmap recycled): the frame then ends here
        if (handle == 0)
            return;
        drainPostedActions(decor);
        if (handle == 0)
            return;
        if (decor.isLayoutRequested())
            decor.measure(View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
                          View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.EXACTLY));
        decor.layout(0, 0, width, height);
        if (!tracedLayout && frames >= 59 && android.os.SystemProperties.getBoolean("dur.window.layout_trace", false)) {
            tracedLayout = true;
            traceLayout(decor, 0);
        }
        bitmap.eraseColor(Color.WHITE);
        long now = SystemClock.uptimeMillis();
        if (lastFrame >= 0) {
            try {
                advanceAnimations(decor, now - lastFrame);
            } catch (IllegalAccessException e) {
                throw new IllegalStateException(e);
            }
        }
        lastFrame = now;
        decor.draw(new Canvas(bitmap));
        if (handle == 0)
            return;
        // Diagnostics: dur.window.frame_dump=DIR saves the 60th frame Android drew
        // (before it reaches Win32) as DIR/dialog-<window>.png
        if (++frames == 60) {
            String dump = android.os.SystemProperties.get("dur.window.frame_dump", "");
            if (!dump.isEmpty()) {
                try (var out = new java.io.FileOutputStream(new java.io.File(dump, "dialog-" + Long.toHexString(handle) + ".png"))) {
                    bitmap.compress(Bitmap.CompressFormat.PNG, 100, out);
                    android.util.Log.i("dur-host", "Android dialog frame saved to " + dump);
                } catch (java.io.IOException e) {
                    android.util.Log.w("dur-host", "Android dialog frame dump failed: " + e);
                }
            }
        }
        bitmap.getPixels(pixels, 0, width, 0, 0, width, height);
        presentWindow(handle, pixels);
        updateBrowsers(decor, handle, true);
        if (handle != 0)
            handler.postDelayed(tick, 33);
    }

    private void traceLayout(View view, int depth) {
        String name = view.getClass().getSimpleName();
        if (view.getId() != View.NO_ID) {
            try { name += "/" + view.getResources().getResourceEntryName(view.getId()); }
            catch (android.content.res.Resources.NotFoundException ignored) {}
        }
        android.util.Log.i("dur-host", "Android layout " + " ".repeat(depth) + name
                + " bounds=" + view.getLeft() + "," + view.getTop() + "-" + view.getRight() + "," + view.getBottom()
                + " visible=" + view.getVisibility() + " alpha=" + view.getAlpha()
                + " translation=" + view.getTranslationX() + "," + view.getTranslationY()
                + " scale=" + view.getScaleX() + "," + view.getScaleY()
                + " bg=" + (view.getBackground() == null ? "-" : view.getBackground().getClass().getSimpleName())
                + " fg=" + (view.getForeground() == null ? "-" : view.getForeground().getClass().getSimpleName())
                + " willNotDraw=" + view.willNotDraw() + " layer=" + view.getLayerType()
                + " anim=" + (view.getAnimation() == null ? "-" : view.getAnimation().getClass().getSimpleName()
                        + "(start=" + view.getAnimation().getStartTime() + " ended=" + view.getAnimation().hasEnded() + ")")
                + " drawingTime=" + view.getDrawingTime() + " now=" + android.view.animation.AnimationUtils.currentAnimationTimeMillis()
                + (view.getBackground() instanceof android.graphics.drawable.ColorDrawable c ? " color=" + Integer.toHexString(c.getColor()) : "")
                + (view instanceof android.widget.TextView t ? " text=" + t.getText().length() + "ch textColor=" + Integer.toHexString(t.getCurrentTextColor()) : ""));
        if (view instanceof ViewGroup group)
            for (int i = 0; i < group.getChildCount(); i++)
                traceLayout(group.getChildAt(i), depth + 1);
    }

    private void updateBrowsers(View view, long owner, boolean visible) {
        visible &= view.getVisibility() == View.VISIBLE;
        if (view instanceof android.webkit.WebView browser)
            android.webkit.DurWebView.update(browser, decor, owner, visible);
        if (view instanceof ViewGroup parent)
            for (int index = 0; index < parent.getChildCount(); index++)
                updateBrowsers(parent.getChildAt(index), owner, visible);
    }

    private void drainPostedActions(View view) {
        try {
            var actions = (HandlerActionQueue) runQueue.get(view);
            if (actions != null)
                actions.executeActions(handler);
        } catch (IllegalAccessException exception) {
            throw new IllegalStateException(exception);
        }
        if (view instanceof ViewGroup parent)
            for (int index = 0; index < parent.getChildCount(); index++)
                drainPostedActions(parent.getChildAt(index));
    }

    // Invoked by the Win32 message pump. Dispatch on the owning Android Looper
    // after the native call returns, since view callbacks can destroy the window.
    private void queueInput(int type, int a, int b) {
        handler.post(() -> {
            if (handle != 0)
                dispatchInput(type, a, b);
        });
    }

    private void dispatchInput(int type, int a, int b) {
        if (type <= MotionEvent.ACTION_MOVE) {
            long now = SystemClock.uptimeMillis();
            if (type == MotionEvent.ACTION_DOWN)
                downTime = now;
            MotionEvent event = MotionEvent.obtain(downTime, now, type, a, b, 0);
            event.setSource(InputDevice.SOURCE_TOUCHSCREEN);
            try { decor.dispatchTouchEvent(event); }
            finally { event.recycle(); }
        } else if (type == 3) {
            View focused = decor.findFocus();
            if (focused != null) {
                // Win32 enters text directly. There is no remote Android IME that needs EditorInfo.
                var connection = focused instanceof android.widget.TextView text && text.onCheckIsTextEditor()
                        ? new com.android.internal.inputmethod.EditableInputConnection(text)
                        : focused.onCreateInputConnection(new EditorInfo());
                if (connection != null)
                    connection.commitText(String.valueOf((char) a), 1);
            }
        } else if (type == 6) {
            decor.dispatchWindowFocusChanged(a != 0);
        } else if (type == 7) {
            android.util.Log.i("dur-host", "dialog window closed from Windows (WM_CLOSE) -> Android BACK key");
            decor.dispatchKeyEvent(new KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_BACK));
            decor.dispatchKeyEvent(new KeyEvent(KeyEvent.ACTION_UP, KeyEvent.KEYCODE_BACK));
        } else {
            int code = switch (a) {
                case 8 -> KeyEvent.KEYCODE_DEL;
                case 9 -> KeyEvent.KEYCODE_TAB;
                case 13 -> KeyEvent.KEYCODE_ENTER;
                case 27 -> KeyEvent.KEYCODE_BACK;
                case 37 -> KeyEvent.KEYCODE_DPAD_LEFT;
                case 38 -> KeyEvent.KEYCODE_DPAD_UP;
                case 39 -> KeyEvent.KEYCODE_DPAD_RIGHT;
                case 40 -> KeyEvent.KEYCODE_DPAD_DOWN;
                case 46 -> KeyEvent.KEYCODE_FORWARD_DEL;
                default -> KeyEvent.KEYCODE_UNKNOWN;
            };
            if (code == KeyEvent.KEYCODE_BACK && type == 4)
                android.util.Log.i("dur-host", "dialog window: Escape -> Android BACK key");
            if (code != KeyEvent.KEYCODE_UNKNOWN)
                decor.dispatchKeyEvent(new KeyEvent(type == 4 ? KeyEvent.ACTION_DOWN : KeyEvent.ACTION_UP, code));
        }
    }

    private native long createWindow(int width, int height, String title);
    private native void presentWindow(long handle, int[] pixels);
    private native void pumpWindow(long handle);
    private native void destroyWindow(long handle);
    public static native float systemAnimationScale();
    public static native void setTaskLabel(String label);
    public static native boolean openExternalUri(String url);
    private static final class SoftwareFrameClock {
        static final long interval = (long) (1_000_000_000d / systemRefreshRate());
    }

    static void setSoftwareFrameTimeline(DisplayEventReceiver.VsyncEventData frame) {
        long now = System.nanoTime();
        frame.frameInterval = SoftwareFrameClock.interval;
        frame.frameTimelinesLength = 1;
        var timeline = frame.frameTimelines[0];
        timeline.deadline = now + frame.frameInterval;
        timeline.expectedPresentationTime = timeline.deadline;
    }

    public static native float systemRefreshRate();

    /**
     * ViewRootImpl.requestInvalidateRootRenderNode() from DecorView (WindowBindings):
     * the hardware renderer redraws the window's root RenderNode. A window the host draws has
     * no ViewRootImpl and no RenderNode: frame() draws its whole view tree into the bitmap
     * on every tick, so the request is already met there.
     */
    public static void requestInvalidateRootRenderNode(ViewRootImpl root) {
        if (root != null)
            root.requestInvalidateRootRenderNode();
    }
}
