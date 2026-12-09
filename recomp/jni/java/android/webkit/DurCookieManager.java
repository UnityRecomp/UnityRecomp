package android.webkit;

import android.os.Handler;
import android.os.Looper;
import java.net.HttpCookie;
import java.net.URI;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.WeakHashMap;

/**
 * CookieManager of the host WebView (CookieManager.getInstance()). Cookies the app
 * sets or reads through this API live in a cookie store of this process with
 * RFC 6265 domain/path matching (java.net). Pages loaded in WebView2 keep their
 * cookies in the WebView2 profile of the game (userdata/android/PACKAGE/webview2),
 * which persists between sessions as Android's cookie database does; the two stores
 * are not shared, and the first use logs it.
 */
final class DurCookieManager extends DurCookieManagerBase {
    static final DurCookieManager INSTANCE = new DurCookieManager();
    private final java.net.CookieManager store = new java.net.CookieManager();
    private final Map<WebView, Boolean> thirdParty = new WeakHashMap<>();
    private boolean accept = true;
    private boolean fileScheme;
    private boolean noted;

    private DurCookieManager() {}

    private void note() {
        if (!noted) {
            noted = true;
            android.util.Log.i("dur-host", "CookieManager: cookies of the CookieManager API are kept by the host;"
                    + " pages' cookies stay in the WebView2 profile (the two stores are separate)");
        }
    }

    @SuppressWarnings({"rawtypes", "unchecked"})
    private static void reply(ValueCallback callback, Object value) {
        if (callback == null) return;
        Looper main = Looper.getMainLooper();
        if (main == null || Looper.myLooper() == main) callback.onReceiveValue(value);
        else new Handler(main).post(() -> callback.onReceiveValue(value));
    }

    private static URI uri(String url) {
        try {
            URI u = URI.create(url.contains("://") ? url : "https://" + url);
            return u.getHost() == null ? null : u;
        } catch (IllegalArgumentException e) {
            return null;
        }
    }

    @Override public synchronized void setAcceptCookie(boolean v) { accept = v; }
    @Override public synchronized boolean acceptCookie() { return accept; }
    @Override public synchronized void setAcceptThirdPartyCookies(WebView view, boolean v) { thirdParty.put(view, v); }
    @Override public synchronized boolean acceptThirdPartyCookies(WebView view) { return thirdParty.getOrDefault(view, false); }

    @Override public void setCookie(String url, String value) { setCookie(url, value, null); }

    @SuppressWarnings({"rawtypes", "unchecked"})
    @Override public void setCookie(String url, String value, ValueCallback callback) {
        note();
        boolean stored = false;
        URI u = url == null || value == null ? null : uri(url);
        if (u != null) {
            synchronized (this) {
                if (accept) {
                    try {
                        for (HttpCookie cookie : HttpCookie.parse("Set-Cookie: " + value)) {
                            if (cookie.getDomain() == null) cookie.setDomain(u.getHost());
                            if (cookie.getPath() == null) cookie.setPath("/");
                            // an expired cookie removes the one it names, as in Chromium's store
                            if (cookie.hasExpired()) {
                                for (HttpCookie old : new ArrayList<>(store.getCookieStore().getCookies()))
                                    if (old.getName().equals(cookie.getName()) && HttpCookie.domainMatches(old.getDomain(), u.getHost()))
                                        store.getCookieStore().remove(null, old);
                            } else {
                                store.getCookieStore().add(u, cookie);
                            }
                            stored = true;
                        }
                    } catch (IllegalArgumentException malformed) {
                        stored = false;
                    }
                }
            }
        }
        reply(callback, stored);
    }

    @Override public String getCookie(String url) { return getCookie(url, false); }

    @Override public synchronized String getCookie(String url, boolean privateBrowsing) {
        note();
        URI u = url == null ? null : uri(url);
        if (u == null) return null;
        List<HttpCookie> cookies = store.getCookieStore().get(u);
        StringBuilder s = new StringBuilder();
        for (HttpCookie c : cookies) {
            if (c.hasExpired() || (c.getSecure() && !"https".equalsIgnoreCase(u.getScheme()))) continue;
            if (s.length() > 0) s.append("; ");
            s.append(c.getName()).append('=').append(c.getValue());
        }
        return s.length() == 0 ? null : s.toString();
    }

    private synchronized boolean removeWhere(java.util.function.Predicate<HttpCookie> which) {
        boolean any = false;
        for (HttpCookie c : new ArrayList<>(store.getCookieStore().getCookies()))
            if (which.test(c)) any |= store.getCookieStore().remove(null, c);
        return any;
    }

    @Override public void removeSessionCookie() { removeWhere(c -> c.getMaxAge() < 0); }
    @SuppressWarnings({"rawtypes", "unchecked"})
    @Override public void removeSessionCookies(ValueCallback callback) { reply(callback, removeWhere(c -> c.getMaxAge() < 0)); }
    @Override public void removeAllCookie() { synchronized (this) { store.getCookieStore().removeAll(); } }
    @SuppressWarnings({"rawtypes", "unchecked"})
    @Override public void removeAllCookies(ValueCallback callback) {
        boolean any;
        synchronized (this) { any = store.getCookieStore().removeAll(); }
        reply(callback, any);
    }
    @Override public synchronized boolean hasCookies() { return !store.getCookieStore().getCookies().isEmpty(); }
    @Override public boolean hasCookies(boolean privateBrowsing) { return hasCookies(); }
    @Override public void removeExpiredCookie() { removeWhere(HttpCookie::hasExpired); }
    // the host store is in memory; WebView2 writes its own profile itself
    @Override public void flush() {}
    @Override protected synchronized boolean allowFileSchemeCookiesImpl() { return fileScheme; }
    @Override protected synchronized void setAcceptFileSchemeCookiesImpl(boolean v) { fileScheme = v; }
}
