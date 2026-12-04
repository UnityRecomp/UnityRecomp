import android.database.sqlite.SQLiteConnection;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.fonts.SystemFonts;
import java.nio.file.Files;
import java.nio.file.Path;

public final class AndroidRuntimeProbe {
    public static void run(String mode) throws Exception {
        System.out.println("Android API " + android.os.Build.VERSION.SDK_INT + " / " + mode);
        switch (mode) {
            case "bitmap" -> {
                Bitmap bitmap = Bitmap.createBitmap(160, 80, Bitmap.Config.ARGB_8888);
                Canvas canvas = new Canvas(bitmap);
                canvas.drawColor(Color.BLUE);
                if (bitmap.getPixel(80, 40) != Color.BLUE)
                    throw new AssertionError("Canvas pixel was not written");
                bitmap.recycle();
            }
            case "fonts" -> {
                var config = SystemFonts.getSystemPreinstalledFontConfig();
                int count = config.getFontFamilies().size() + config.getNamedFamilyLists().size();
                if (count == 0)
                    throw new AssertionError("No Android fonts");
                System.out.println("Configured Android font families: " + count);
            }
            case "text" -> {
                Bitmap bitmap = Bitmap.createBitmap(240, 90, Bitmap.Config.ARGB_8888);
                Canvas canvas = new Canvas(bitmap);
                canvas.drawColor(Color.WHITE);
                Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
                paint.setColor(Color.BLACK);
                paint.setTextSize(32);
                canvas.drawText("Texto Android", 8, 55, paint);
                int ink = 0;
                for (int y = 0; y < bitmap.getHeight(); y++)
                    for (int x = 0; x < bitmap.getWidth(); x++)
                        if (bitmap.getPixel(x, y) != Color.WHITE)
                            ink++;
                if (ink < 100)
                    throw new AssertionError("Text was not rasterized");
                System.out.println("Text pixels: " + ink);
            }
            case "velocity" -> {
                var tracker = android.view.VelocityTracker.obtain();
                int down = android.view.MotionEvent.ACTION_DOWN;
                int move = android.view.MotionEvent.ACTION_MOVE;
                for (int step = 0; step < 4; step++) {
                    var event = android.view.MotionEvent.obtain(100, 100 + step * 10, step == 0 ? down : move,
                            20 + step * 5, 30 - step * 2, 0);
                    tracker.addMovement(event);
                    event.recycle();
                }
                tracker.computeCurrentVelocity(1000);
                if (Math.abs(tracker.getXVelocity() - 500) > 0.01 || Math.abs(tracker.getYVelocity() + 200) > 0.01)
                    throw new AssertionError("Unexpected pointer velocity");
                tracker.recycle();
            }
            case "asset-image" -> {
                var resources = android.content.res.Resources.getSystem();
                var drawable = resources.getDrawable(android.R.drawable.ic_menu_camera, null);
                if (drawable == null || drawable.getIntrinsicWidth() < 1)
                    throw new AssertionError("System APK drawable did not decode");
            }
            case "private-db" -> {
                Path dir = Path.of(System.getenv("ANDROID_DATA"));
                Path file = Files.createTempFile(dir, "private-probe-", ".db");
                if (android.os.FileUtils.setPermissions(file.toString(), 0660, -1, -1) != 0)
                    throw new AssertionError("chmod failed for app-private database");
                var acl = Files.getFileAttributeView(file, java.nio.file.attribute.AclFileAttributeView.class);
                var entries = acl.getAcl();
                if (entries.size() != 1 || !entries.getFirst().principal().equals(acl.getOwner()))
                    throw new AssertionError("Database permissions were not restricted to its owner");
                try (var db = android.database.sqlite.SQLiteDatabase.openDatabase(file.toString(), null, 0)) {
                    db.execSQL("CREATE TABLE probe(id INTEGER)");
                }
            }
            case "sqlite" -> {
                var open = SQLiteConnection.class.getDeclaredMethod("nativeOpen", String.class,
                        int.class, String.class, boolean.class, boolean.class, int.class, int.class);
                var close = SQLiteConnection.class.getDeclaredMethod("nativeClose", long.class);
                open.setAccessible(true);
                close.setAccessible(true);
                Path file = Files.createTempDirectory("dur-sqlite-").resolve("probe.db");
                long handle = (long) open.invoke(null, file.toString(), 0x10000000, "probe", false, false, 0, 0);
                if (handle == 0 || !Files.isRegularFile(file))
                    throw new AssertionError("SQLite did not open the database");
                close.invoke(null, handle);
            }
            case "webview", "webview-asset" -> {
                android.os.Looper.prepareMainLooper();
                dur.android.HostRuntime.setDisplayConfiguration(1024, 768, 96);
                var context = new dur.android.HostContext(Path.of("probe-data").toAbsolutePath().toString(),
                        "com.matteljv.uno");
                dur.android.HostApplication.attach(new android.app.Application(), context);
                var theme = new android.view.ContextThemeWrapper(context, android.R.style.Theme_Material_Light_Dialog_Alert);
                var web = new android.webkit.WebView(theme);
                String source = mode.equals("webview-asset")
                        ? "file:///android_asset/web/ESRP/agreement_esrp.html"
                        : "http://127.0.0.1:" + Files.readString(Path.of("fixture-http-port.txt")).strip() + "/";
                web.setWebViewClient(new android.webkit.WebViewClient() {
                    @Override public void onPageFinished(android.webkit.WebView view, String url) {
                        if (!source.equals(url)) throw new AssertionError("Unexpected WebView URL");
                        System.out.println("PASS WebView2 navigation through Android WebViewClient");
                        System.out.flush();
                        new android.os.Handler(android.os.Looper.myLooper()).postDelayed(() -> System.exit(0), 4000);
                    }
                    @Override public void onReceivedError(android.webkit.WebView view, int error,
                            String errorText, String failingUrl) {
                        throw new AssertionError(errorText + " (" + error + ")");
                    }
                });
                web.loadUrl(source);
                var dialog = new android.app.Dialog(theme);
                dialog.setContentView(web, new android.view.ViewGroup.LayoutParams(540, 320));
                dialog.show();
                new android.os.Handler(android.os.Looper.myLooper()).postDelayed(() -> System.exit(4), 20000);
                android.os.Looper.loop();
            }
            case "dialog", "dialog-text" -> {
                android.os.Looper.prepareMainLooper();
                dur.android.HostRuntime.setDisplayConfiguration(1024, 768, 96);
                var context = new dur.android.HostContext(Path.of("probe-data").toAbsolutePath().toString(),
                        "com.matteljv.uno");
                dur.android.HostApplication.attach(new android.app.Application(), context);
                var activity = new android.view.ContextThemeWrapper(context, android.R.style.Theme_Material_Light_Dialog_Alert);
                var editor = new android.widget.EditText(activity);
                var builder = new android.app.AlertDialog.Builder(activity)
                        .setTitle("Android software window")
                        .setMessage("Fixture: text, Android views and mouse input")
                        .setPositiveButton("Confirm", (dialog, which) -> {
                            System.out.println("PASS original dialog OnClickListener");
                            System.out.flush();
                            if (mode.equals("dialog-text") && !"DUR-test".contentEquals(editor.getText()))
                                throw new AssertionError("Win32 text did not reach the Android editor");
                            new android.os.Handler(android.os.Looper.myLooper()).post(() -> System.exit(0));
                        });
                if (mode.equals("dialog-text")) builder.setView(editor);
                builder.show();
                if (mode.equals("dialog-text")) editor.requestFocus();
                System.out.println("Dialog.show returned");
                new android.os.Handler(android.os.Looper.myLooper()).postDelayed(() -> System.exit(4), 30000);
                android.os.Looper.loop();
            }
            default -> throw new IllegalArgumentException(mode);
        }
        System.out.println("PASS " + mode);
    }
}
