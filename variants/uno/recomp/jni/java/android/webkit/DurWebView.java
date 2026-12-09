package android.webkit;

import android.os.Handler;
import android.os.Looper;
import android.view.View;
import android.view.ViewGroup;
import dur.android.Unimplemented;
import java.lang.ref.WeakReference;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Proxy;
import java.util.WeakHashMap;

/** Android front end for a Win32 child WebView2, owned by a software dialog. */
public final class DurWebView {
    private static final String ASSET_ORIGIN = "https://android-apk.invalid/";
    private static final String APK_ASSETS = "file:///android_asset/";
    private static final WeakHashMap<WebView, WeakReference<DurWebView>> views = new WeakHashMap<>();
    private final WebView view;
    private final WebView.PrivateAccess access;
    private final Handler handler = new Handler(Looper.myLooper());
    private long peer;
    private String initialUrl;
    private String lastUrl;
    private WebViewClient client;
    private boolean destroyed;
    private boolean readyFailed;

    private DurWebView(WebView view, WebView.PrivateAccess access) {
        this.view = view;
        this.access = access;
    }

    static WebViewFactoryProvider provider() {
        return proxy(WebViewFactoryProvider.class, (p, method, args) -> switch (method.getName()) {
            case "createWebView" -> create((WebView) args[0], (WebView.PrivateAccess) args[1]);
            case "getWebViewClassLoader" -> DurWebView.class.getClassLoader();
            default -> throw Unimplemented.report("WebViewFactoryProvider." + method.getName());
        });
    }

    private static WebViewProvider create(WebView view, WebView.PrivateAccess access) {
        var browser = new DurWebView(view, access);
        synchronized (views) { views.put(view, new WeakReference<>(browser)); }
        return browser.newProvider();
    }

    private WebViewProvider newProvider() {
        var delegate = proxy(WebViewProvider.ViewDelegate.class, this::viewMethod);
        var scrolling = proxy(WebViewProvider.ScrollDelegate.class, (p, method, args) -> switch (method.getName()) {
            // Browser scrolling takes place inside the native child window.
            case "computeHorizontalScrollRange" -> view.getWidth();
            case "computeVerticalScrollRange", "computeVerticalScrollExtent" -> view.getHeight();
            case "computeHorizontalScrollOffset", "computeVerticalScrollOffset" -> 0;
            case "computeScroll" -> null;
            default -> throw Unimplemented.report("WebView scroll." + method.getName());
        });
        return proxy(WebViewProvider.class, (p, method, args) -> switch (method.getName()) {
            case "init" -> {
                if (args[0] instanceof java.util.Map<?, ?> map && !map.isEmpty())
                    throw Unimplemented.report("WebView JavaScript interfaces");
                yield null;
            }
            case "getViewDelegate" -> delegate;
            case "getScrollDelegate" -> scrolling;
            case "setWebViewClient" -> { client = (WebViewClient) args[0]; yield null; }
            case "getWebViewClient" -> client;
            case "loadUrl" -> {
                if (args.length != 1) throw Unimplemented.report("WebView.loadUrl with headers");
                String url = (String) args[0];
                var uri = android.net.Uri.parse(url);
                if (!url.startsWith(APK_ASSETS) && !url.startsWith(ASSET_ORIGIN)
                        && !"https".equalsIgnoreCase(uri.getScheme()) && !"http".equalsIgnoreCase(uri.getScheme()))
                    throw Unimplemented.report("WebView URL scheme");
                initialUrl = url;
                if (peer != 0) navigate(peer, browserUrl(url));
                if (readyFailed) notifyFailure();
                yield null;
            }
            case "getUrl", "getOriginalUrl" -> lastUrl;
            case "destroy" -> {
                destroyed = true;
                detach();
                synchronized (views) { views.remove(view); }
                yield null;
            }
            default -> throw Unimplemented.report("WebView." + method.getName());
        });
    }

    private Object viewMethod(Object proxy, java.lang.reflect.Method method, Object[] args) {
        return switch (method.getName()) {
            case "setFrame" -> access.super_setFrame((int) args[0], (int) args[1], (int) args[2], (int) args[3]);
            case "setLayoutParams" -> { access.super_setLayoutParams((ViewGroup.LayoutParams) args[0]); yield null; }
            case "requestFocus" -> access.super_requestFocus((int) args[0], (android.graphics.Rect) args[1]);
            case "dispatchKeyEvent" -> access.super_dispatchKeyEvent((android.view.KeyEvent) args[0]);
            case "performLongClick" -> access.super_performLongClick();
            case "getHandler", "findFocus", "onApplyWindowInsets" -> args[0];
            case "shouldDelayChildPressedState", "onCheckIsTextEditor", "onTouchEvent", "onHoverEvent",
                    "onGenericMotionEvent", "onTrackballEvent", "performAccessibilityAction" -> false;
            // The browser's HWND handles input, painting and accessibility. Android lays out the viewport.
            case "onMeasure", "onDraw", "preDispatchDraw", "onWindowFocusChanged", "onFocusChanged",
                    "onSizeChanged", "onVisibilityChanged", "onWindowVisibilityChanged", "setOverScrollMode",
                    "setScrollBarStyle", "onScrollChanged", "onOverScrolled", "onConfigurationChanged",
                    "onInitializeAccessibilityNodeInfo", "onInitializeAccessibilityEvent",
                    "getAccessibilityNodeProvider", "onCreateInputConnection", "setBackgroundColor",
                    "setLayerType", "onAttachedToWindow" -> null;
            case "onDetachedFromWindow" -> { detach(); yield null; }
            default -> throw Unimplemented.report("WebView view." + method.getName());
        };
    }

    private static <T> T proxy(Class<T> api, InvocationHandler handler) {
        return api.cast(Proxy.newProxyInstance(api.getClassLoader(), new Class<?>[] {api}, handler));
    }

    public static void update(WebView view, View root, long window, boolean visible) {
        DurWebView browser;
        synchronized (views) {
            var entry = views.get(view);
            browser = entry == null ? null : entry.get();
        }
        if (browser == null || browser.destroyed) return;
        if (window == 0) {
            browser.detach();
            return;
        }
        if (browser.peer == 0 && !browser.readyFailed && visible && view.getWidth() > 0 && view.getHeight() > 0) {
            browser.peer = browser.open(window);
            if (browser.peer == 0) browser.notifyFailure();
            else if (browser.initialUrl != null) browser.navigate(browser.peer, browserUrl(browser.initialUrl));
        }
        if (browser.peer == 0) return;
        int x = 0, y = 0;
        for (View entry = view; entry != root && entry.getParent() instanceof View parent; entry = parent) {
            x += entry.getLeft() - parent.getScrollX();
            y += entry.getTop() - parent.getScrollY();
        }
        browser.layout(browser.peer, x, y, view.getWidth(), view.getHeight(), visible);
    }

    private void detach() {
        if (peer != 0) {
            close(peer);
            peer = 0;
        }
    }

    private boolean navigationRequested(String url) {
        return client != null && client.shouldOverrideUrlLoading(view, androidUrl(url));
    }

    private void notifyFailure() { navigationComplete(null, false); }

    private void navigationComplete(String url, boolean success) {
        if (url == null && !success) readyFailed = true;
        handler.post(() -> {
            if (destroyed || client == null) return;
            if (success) {
                lastUrl = androidUrl(url);
                client.onPageFinished(view, lastUrl);
            } else {
                client.onReceivedError(view, WebViewClient.ERROR_UNKNOWN,
                        "WebView2 could not load the page", url == null ? initialUrl : androidUrl(url));
            }
        });
    }

    private static String browserUrl(String url) {
        return url.startsWith(APK_ASSETS) ? ASSET_ORIGIN + url.substring(APK_ASSETS.length()) : url;
    }

    private static String androidUrl(String url) {
        return url != null && url.startsWith(ASSET_ORIGIN) ? APK_ASSETS + url.substring(ASSET_ORIGIN.length()) : url;
    }

    private byte[] readPackagedAsset(String url) {
        if (!url.startsWith(ASSET_ORIGIN)) return null;
        String path = android.net.Uri.parse(url).getPath();
        if (path == null || path.length() < 2 || path.indexOf('\\') >= 0 || path.indexOf(0) >= 0) return null;
        String name = path.substring(1);
        for (String part : name.split("/", -1))
            if (part.isEmpty() || part.equals("..") || part.equals(".")) return null;
        try (var input = view.getContext().getAssets().open(name)) {
            byte[] bytes = input.readNBytes(16 * 1024 * 1024 + 1);
            return bytes.length <= 16 * 1024 * 1024 ? bytes : null;
        } catch (java.io.IOException error) {
            return null;
        }
    }

    private native long open(long dialog);
    private native void close(long handle);
    private native void layout(long handle, int x, int y, int width, int height, boolean visible);
    private native void navigate(long handle, String url);
}
