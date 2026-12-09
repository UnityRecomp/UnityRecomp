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
    private static final int COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED = 14;  // WebView2.h
    private static final WeakHashMap<WebView, WeakReference<DurWebView>> views = new WeakHashMap<>();
    private final WebView view;
    private final WebView.PrivateAccess access;
    private final Handler handler = new Handler(Looper.myLooper());
    private final DurWebSettings settings = new DurWebSettings();
    private long peer;
    private String initialUrl;
    private String lastUrl;
    private WebViewClient client;
    private boolean destroyed;
    private boolean readyFailed;
    private boolean clearDiskCacheOnOpen;

    private DurWebView(WebView view, WebView.PrivateAccess access) {
        this.view = view;
        this.access = access;
    }

    static WebViewFactoryProvider provider() {
        return proxy(WebViewFactoryProvider.class, (p, method, args) -> switch (method.getName()) {
            case "createWebView" -> create((WebView) args[0], (WebView.PrivateAccess) args[1]);
            case "getWebViewClassLoader" -> DurWebView.class.getClassLoader();
            case "getCookieManager" -> DurCookieManager.INSTANCE;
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
            case "getSettings" -> settings;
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
            case "stopLoading" -> { if (peer != 0) stop(peer); yield null; }
            case "canGoBack" -> peer != 0 && canGoBack(peer);
            case "goBack" -> { if (peer != 0) goBack(peer); yield null; }
            case "clearCache" -> {
                // Android: the RAM cache, and with includeDiskFiles the disk cache too. The WebView2
                // memory cache goes with the browser; the disk cache is cleared (once it exists)
                if ((boolean) args[0]) {
                    if (peer != 0) clearCache(peer);
                    else clearDiskCacheOnOpen = true;
                }
                yield null;
            }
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
        // Android loads a WebView while it is INVISIBLE (apps show it from onPageFinished):
        // the browser opens once laid out, and layout() hides it until the view is visible
        if (browser.peer == 0 && !browser.readyFailed && view.getWidth() > 0 && view.getHeight() > 0) {
            browser.peer = browser.open(window, browser.settings.getJavaScriptEnabled(), browser.settings.userAgentOverride());
            if (browser.peer == 0) browser.notifyFailure();
            else {
                android.util.Log.i("dur-host", "WebView2 browser created (JavaScript "
                        + (browser.settings.getJavaScriptEnabled() ? "on" : "off") + ") for " + shortUrl(browser.initialUrl));
                if (browser.clearDiskCacheOnOpen) {
                    browser.clearDiskCacheOnOpen = false;
                    browser.clearCache(browser.peer);  // native: deferred until the browser is ready
                }
                if (browser.initialUrl != null) browser.navigate(browser.peer, browserUrl(browser.initialUrl));
            }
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

    /**
     * Every main-frame navigation of the browser (native NavigationStarting). As on
     * Android, the app's WebViewClient decides on those it did not start with loadUrl
     * (links, scripts and server redirects, e.g. an OAuth redirect to the app's own
     * scheme): shouldOverrideUrlLoading true cancels it. Form submissions (POST) are
     * not offered, as Android's WebView does not offer them. A navigation that goes on
     * is reported through onPageStarted.
     */
    private boolean navigationStarting(String url, boolean byApp, boolean post) {
        if (destroyed) return true;
        if (!byApp && !post && url != null && url.regionMatches(true, 0, "intent:", 0, 7))
            return intentLink(url);
        String androidUrl = androidUrl(url);
        boolean overridden = !byApp && !post && client != null && client.shouldOverrideUrlLoading(view, androidUrl);
        android.util.Log.i("dur-host", "WebView navigation (" + (byApp ? "loadUrl" : post ? "form POST" : "page") + "): "
                + shortUrl(androidUrl) + (overridden ? " -> taken by the app's WebViewClient" : ""));
        if (overridden) return true;
        handler.post(() -> {
            if (!destroyed && client != null) client.onPageStarted(view, androidUrl, null);
        });
        return false;
    }

    /**
     * An intent: link (intent://HOST/PATH#Intent;scheme=...;end), as Chrome on Android
     * handles it. A WebView itself does not: Android apps reach these links through a
     * Custom Tab, which the host does not have, so the host does what Chrome does.
     *  1. Intent.parseUri (URI_INTENT_SCHEME), made browsable like Chrome makes it: no
     *     explicit component or selector. A link for another package is not followed.
     *  2. Its data URL (e.g. fbconnect://success#access_token=...) goes to the app's
     *     WebViewClient.shouldOverrideUrlLoading, the redirect the app's dialog waits for.
     *  3. Not taken: the Intent is started; when nothing handles it, Chrome's
     *     S.browser_fallback_url, if the link has one, is loaded instead.
     * The browser never loads the intent: URL itself (WebView2 cannot), so it is canceled.
     */
    private boolean intentLink(String url) {
        android.content.Intent intent;
        try {
            intent = android.content.Intent.parseUri(url, android.content.Intent.URI_INTENT_SCHEME);
        } catch (java.net.URISyntaxException malformed) {
            android.util.Log.w("dur-host", "WebView intent: link not parsed, ignored: " + shortUrl(url));
            return true;
        }
        String own = view.getContext().getPackageName();
        String target = intent.getDataString();
        if (intent.getPackage() != null && !intent.getPackage().equals(own)) {
            android.util.Log.w("dur-host", "WebView intent: link for package " + intent.getPackage() + " ignored");
            return true;
        }
        intent.addCategory(android.content.Intent.CATEGORY_BROWSABLE);
        intent.setComponent(null);
        intent.setSelector(null);
        android.util.Log.i("dur-host", "WebView intent: link (handled as Chrome does) -> " + shortUrl(target));
        if (target != null && client != null && client.shouldOverrideUrlLoading(view, target)) {
            android.util.Log.i("dur-host", "  taken by the app's WebViewClient");
            return true;
        }
        String fallback = intent.getStringExtra("browser_fallback_url");
        handler.post(() -> {
            if (destroyed) return;
            try {
                view.getContext().startActivity(intent);
                android.util.Log.i("dur-host", "  started as an Intent");
            } catch (android.content.ActivityNotFoundException none) {
                if (fallback != null && peer != 0 && (fallback.startsWith("https://") || fallback.startsWith("http://"))) {
                    android.util.Log.i("dur-host", "  no activity for it; loading its browser_fallback_url " + shortUrl(fallback));
                    navigate(peer, fallback);
                } else {
                    android.util.Log.w("dur-host", "  no activity handles it and it has no fallback URL");
                }
            }
        });
        return true;
    }

    private void notifyFailure() { navigationComplete(null, false, 0); }

    /** status: WebView2's COREWEBVIEW2_WEB_ERROR_STATUS of the navigation, or the HRESULT of a failed browser setup. */
    private void navigationComplete(String url, boolean success, int status) {
        // a navigation the app took over (shouldOverrideUrlLoading) or stopped (stopLoading)
        // ends as canceled; Android reports neither to onReceivedError
        if (url != null && !success && status == COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED) {
            android.util.Log.i("dur-host", "WebView navigation canceled: " + shortUrl(androidUrl(url)));
            return;
        }
        if (url == null && !success) readyFailed = true;
        if (success)
            android.util.Log.i("dur-host", "WebView page finished: " + shortUrl(androidUrl(url)));
        else
            android.util.Log.e("dur-host", url == null
                    ? "WebView2 browser not created (" + (status == 0 ? "no window/runtime" : String.format("HRESULT 0x%08x", status)) + ") for " + initialUrl
                    : "WebView2 navigation failed: " + shortUrl(androidUrl(url)) + " (COREWEBVIEW2_WEB_ERROR_STATUS " + status + ")");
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

    /** The URL with every parameter value hidden (query strings and fragments carry tokens); keys stay. */
    private static String shortUrl(String url) {
        if (url == null) return null;
        int start = url.length();
        for (char c : new char[] {'?', '#'}) {
            int i = url.indexOf(c);
            if (i >= 0 && i < start) start = i;
        }
        int intent = url.indexOf("#Intent;");
        String params = intent < 0 ? url.substring(start) : url.substring(start, intent);
        String tail = intent < 0 ? "" : url.substring(intent).replaceAll("((?:^|;)[SBbilfsd]\\.[^=;]*)=[^;]*", "$1=…");
        return url.substring(0, start) + params.replaceAll("=[^&#;]*", "=…") + tail;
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

    private native long open(long dialog, boolean javaScript, String userAgent);
    private native void close(long handle);
    private native void layout(long handle, int x, int y, int width, int height, boolean visible);
    private native void navigate(long handle, String url);
    private native void stop(long handle);
    private native void clearCache(long handle);
    private native boolean canGoBack(long handle);
    private native void goBack(long handle);
}
