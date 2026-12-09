package android.webkit;

import java.util.HashMap;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;

/**
 * WebSettings of a host WebView (DurWebView). Values start at Android's defaults
 * and keep what the app sets. The WebView2 browser applies JavaScript and the user
 * agent when it is created; any other setting the app changes is recorded and logged
 * once, since the WebView2 host does not apply it. Settings not listed here come from
 * DurWebSettingsBase (generated) and report themselves as not implemented.
 */
final class DurWebSettings extends DurWebSettingsBase {
    private static final Set<String> logged = ConcurrentHashMap.newKeySet();
    private final Map<String, Object> values = new HashMap<>();

    private synchronized void set(String name, Object value, Object androidDefault, boolean applied) {
        values.put(name, value);
        if (!applied && !value.equals(androidDefault) && logged.add(name))
            android.util.Log.w("dur-host", "WebSettings." + name + "=" + value
                    + " recorded; the WebView2 host applies only JavaScript and the user agent");
    }

    @SuppressWarnings("unchecked")
    private synchronized <T> T get(String name, T androidDefault) {
        Object v = values.get(name);
        return v == null ? androidDefault : (T) v;
    }

    // ---- applied by the WebView2 browser (android_webview.cpp)
    @Override public void setJavaScriptEnabled(boolean v) { set("JavaScriptEnabled", v, false, true); }
    @Override public boolean getJavaScriptEnabled() { return get("JavaScriptEnabled", false); }
    @Override public void setUserAgentString(String v) { if (v == null) synchronized (this) { values.remove("UserAgentString"); } else set("UserAgentString", v, "", true); }
    /** The user agent the app set, or null: WebView2 then keeps its own. */
    synchronized String userAgentOverride() { return (String) values.get("UserAgentString"); }

    // ---- recorded (Android defaults, frameworks/base WebSettings and Chromium AwSettings)
    @Override public void setSupportZoom(boolean v) { set("SupportZoom", v, true, false); }
    @Override public boolean supportZoom() { return get("SupportZoom", true); }
    @Override public void setMediaPlaybackRequiresUserGesture(boolean v) { set("MediaPlaybackRequiresUserGesture", v, true, false); }
    @Override public boolean getMediaPlaybackRequiresUserGesture() { return get("MediaPlaybackRequiresUserGesture", true); }
    @Override public void setBuiltInZoomControls(boolean v) { set("BuiltInZoomControls", v, false, false); }
    @Override public boolean getBuiltInZoomControls() { return get("BuiltInZoomControls", false); }
    @Override public void setDisplayZoomControls(boolean v) { set("DisplayZoomControls", v, true, false); }
    @Override public boolean getDisplayZoomControls() { return get("DisplayZoomControls", true); }
    @Override public void setAllowFileAccess(boolean v) { set("AllowFileAccess", v, false, false); }
    @Override public boolean getAllowFileAccess() { return get("AllowFileAccess", false); }
    @Override public void setAllowContentAccess(boolean v) { set("AllowContentAccess", v, true, false); }
    @Override public boolean getAllowContentAccess() { return get("AllowContentAccess", true); }
    @Override public void setLoadWithOverviewMode(boolean v) { set("LoadWithOverviewMode", v, false, false); }
    @Override public boolean getLoadWithOverviewMode() { return get("LoadWithOverviewMode", false); }
    // form data and passwords are not saved by the WebView2 host either way (Android: no-ops since API 26)
    @Override public void setSaveFormData(boolean v) { set("SaveFormData", v, v, false); }
    @Override public boolean getSaveFormData() { return get("SaveFormData", true); }
    @Override public void setSavePassword(boolean v) { set("SavePassword", v, v, false); }
    @Override public boolean getSavePassword() { return get("SavePassword", false); }
    @Override public void setTextZoom(int v) { set("TextZoom", v, 100, false); }
    @Override public int getTextZoom() { return get("TextZoom", 100); }
    @Override public void setUseWideViewPort(boolean v) { set("UseWideViewPort", v, false, false); }
    @Override public boolean getUseWideViewPort() { return get("UseWideViewPort", false); }
    @Override public void setSupportMultipleWindows(boolean v) { set("SupportMultipleWindows", v, false, false); }
    @Override public boolean supportMultipleWindows() { return get("SupportMultipleWindows", false); }
    @Override public void setLayoutAlgorithm(LayoutAlgorithm v) { set("LayoutAlgorithm", v, LayoutAlgorithm.NARROW_COLUMNS, false); }
    @Override public LayoutAlgorithm getLayoutAlgorithm() { return get("LayoutAlgorithm", LayoutAlgorithm.NARROW_COLUMNS); }
    @Override public void setLoadsImagesAutomatically(boolean v) { set("LoadsImagesAutomatically", v, true, false); }
    @Override public boolean getLoadsImagesAutomatically() { return get("LoadsImagesAutomatically", true); }
    @Override public void setBlockNetworkImage(boolean v) { set("BlockNetworkImage", v, false, false); }
    @Override public boolean getBlockNetworkImage() { return get("BlockNetworkImage", false); }
    @Override public void setBlockNetworkLoads(boolean v) { set("BlockNetworkLoads", v, false, false); }
    @Override public boolean getBlockNetworkLoads() { return get("BlockNetworkLoads", false); }
    @Override public void setAllowUniversalAccessFromFileURLs(boolean v) { set("AllowUniversalAccessFromFileURLs", v, false, false); }
    @Override public boolean getAllowUniversalAccessFromFileURLs() { return get("AllowUniversalAccessFromFileURLs", false); }
    @Override public void setAllowFileAccessFromFileURLs(boolean v) { set("AllowFileAccessFromFileURLs", v, false, false); }
    @Override public boolean getAllowFileAccessFromFileURLs() { return get("AllowFileAccessFromFileURLs", false); }
    // WebView2 always has DOM storage and IndexedDB/Web SQL storage
    @Override public void setDatabaseEnabled(boolean v) { set("DatabaseEnabled", v, true, false); }
    @Override public boolean getDatabaseEnabled() { return get("DatabaseEnabled", false); }
    @Override public void setDomStorageEnabled(boolean v) { set("DomStorageEnabled", v, true, false); }
    @Override public boolean getDomStorageEnabled() { return get("DomStorageEnabled", false); }
    @Override public void setGeolocationEnabled(boolean v) { set("GeolocationEnabled", v, true, false); }
    @Override public void setJavaScriptCanOpenWindowsAutomatically(boolean v) { set("JavaScriptCanOpenWindowsAutomatically", v, false, false); }
    @Override public boolean getJavaScriptCanOpenWindowsAutomatically() { return get("JavaScriptCanOpenWindowsAutomatically", false); }
    @Override public void setDefaultTextEncodingName(String v) { set("DefaultTextEncodingName", v, "UTF-8", false); }
    @Override public String getDefaultTextEncodingName() { return get("DefaultTextEncodingName", "UTF-8"); }
    @Override public void setNeedInitialFocus(boolean v) { set("NeedInitialFocus", v, true, false); }
    @Override public void setRenderPriority(RenderPriority v) { set("RenderPriority", v, v, false); }  // no-op on Android since API 18
    @Override public void setCacheMode(int v) { set("CacheMode", v, LOAD_DEFAULT, false); }
    @Override public int getCacheMode() { return get("CacheMode", LOAD_DEFAULT); }
    @Override public void setMixedContentMode(int v) { set("MixedContentMode", v, MIXED_CONTENT_NEVER_ALLOW, false); }
    @Override public int getMixedContentMode() { return get("MixedContentMode", MIXED_CONTENT_NEVER_ALLOW); }
    @Override public void setOffscreenPreRaster(boolean v) { set("OffscreenPreRaster", v, false, false); }
    @Override public boolean getOffscreenPreRaster() { return get("OffscreenPreRaster", false); }
    @Override public void setSafeBrowsingEnabled(boolean v) { set("SafeBrowsingEnabled", v, true, false); }
    @Override public boolean getSafeBrowsingEnabled() { return get("SafeBrowsingEnabled", true); }
    @Override public void setMinimumFontSize(int v) { set("MinimumFontSize", v, 8, false); }
    @Override public int getMinimumFontSize() { return get("MinimumFontSize", 8); }
    @Override public void setDefaultFontSize(int v) { set("DefaultFontSize", v, 16, false); }
    @Override public int getDefaultFontSize() { return get("DefaultFontSize", 16); }
    @Override public void setDefaultFixedFontSize(int v) { set("DefaultFixedFontSize", v, 13, false); }
    @Override public int getDefaultFixedFontSize() { return get("DefaultFixedFontSize", 13); }
}
