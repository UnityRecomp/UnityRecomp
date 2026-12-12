/** JNI callback target for the standalone WebView2 test. */
public final class WebViewLoopbackProbe {
    public int completed;
    public int inputMask;
    public int lastStatus;

    private void navigationComplete(String url, boolean success, int status) {
        completed++;
        lastStatus = status;
    }

    private boolean navigationStarting(String url, boolean byApp, boolean post) {
        return false;
    }

    private byte[] readPackagedAsset(String url) {
        return null;
    }

    private void queueInput(int type, int a, int b) {
        if (type == 0 && a == 11 && b == 22) inputMask |= 1;
        if (type == 2 && a == 15 && b == 28) inputMask |= 2;
        if (type == 1 && a == 15 && b == 28) inputMask |= 4;
        if (type == 4 && a == 'Q') inputMask |= 8;
        if (type == 3 && a == 'q') inputMask |= 16;
        if (type == 5 && a == 'Q') inputMask |= 32;
    }
}
