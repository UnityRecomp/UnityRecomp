package dur.android;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;

/**
 * Java side of the Android native runtime on the host (recomp/jni/android_graphics.cpp):
 * Robolectric's build of the AOSP graphics, text and SQLite JNI code for Windows
 * (robolectric-nativeruntime.dll). The library registers its functions on mirror classes
 * (org.robolectric.nativeruntime.BitmapNatives, ...) whose methods have the framework's
 * names and JNI descriptors; the host binds each function to the framework class's own
 * native method instead (android.graphics.Bitmap.nativeCreate, ...), so the framework
 * runs unmodified.
 */
public final class NativeRuntime {
    private NativeRuntime() {}

    private static Map<String, List<String>> byKey;

    /** The Android native runtime (graphics, text, SQLite) is loaded: real framework windows can be built. */
    public static volatile boolean ready;

    /** System properties the library reads (ICU data, default locale, system font folder). */
    public static String prepare(String dir) {
        File icu = new File(dir, "icudt68l.dat");
        if (!icu.isFile())
            return "missing " + icu;
        System.setProperty("icu.data.path", icu.getAbsolutePath());
        System.setProperty("icu.locale.default", Locale.getDefault().toLanguageTag());
        String fonts = AndroidPaths.systemPath("/system/fonts/");
        System.setProperty("robolectric.nativeruntime.fontdir", fonts.replace('/', File.separatorChar));
        ready = true;
        return "ok";
    }

    public static int loadFonts() {
        var config = android.graphics.fonts.SystemFonts.getSystemPreinstalledFontConfig();
        int families = config.getFontFamilies().size() + config.getNamedFamilyLists().size();
        if (families == 0)
            throw new IllegalStateException("No families in the bundled Android font configuration");
        android.graphics.Typeface.loadPreinstalledSystemFontMap();
        return families;
    }

    /** A class by JNI name, loaded but not initialized (JNI FindClass would run its static initializer). */
    public static Class<?> findClass(String jniName) {
        try {
            return Class.forName(jniName.replace('/', '.'), false, NativeRuntime.class.getClassLoader());
        } catch (ClassNotFoundException | LinkageError e) {
            return null;
        }
    }

    /**
     * Framework classes a mirror class stands for: "BitmapNatives" -> android.graphics.Bitmap,
     * "FontBuilderNatives" -> android.graphics.fonts.Font$Builder, "FontsFontFamilyNatives" ->
     * android.graphics.fonts.FontFamily (the package's last name disambiguates). Several when
     * the name is ambiguous; the host binds each function to the one declaring it.
     */
    public static synchronized Class<?>[] frameworkClassesFor(String mirror) throws IOException {
        String simple = mirror.substring(mirror.lastIndexOf('/') + 1);
        if (simple.endsWith("Natives"))
            simple = simple.substring(0, simple.length() - "Natives".length());
        if (byKey == null)
            byKey = index();
        List<Class<?>> out = new ArrayList<>();
        for (String name : byKey.getOrDefault(simple, List.of())) {
            Class<?> c = findClass(name);
            if (c != null)
                out.add(c);
        }
        return out.toArray(new Class<?>[0]);
    }

    private static Map<String, List<String>> index() throws IOException {
        Map<String, List<String>> map = new HashMap<>();
        File jar;
        try {
            jar = new File(findClass("android/graphics/Bitmap").getProtectionDomain().getCodeSource().getLocation().toURI());
        } catch (java.net.URISyntaxException e) {
            throw new IOException("Invalid Android framework JAR location", e);
        }
        try (JarFile f = new JarFile(jar)) {
            for (Enumeration<JarEntry> e = f.entries(); e.hasMoreElements(); ) {
                String n = e.nextElement().getName();
                if (!n.endsWith(".class") || !(n.startsWith("android/") || n.startsWith("com/android/internal/")
                        || n.startsWith("libcore/")))
                    continue;
                String name = n.substring(0, n.length() - ".class".length());
                int slash = name.lastIndexOf('/');
                String simple = name.substring(slash + 1);
                if (simple.matches(".*\\$\\d.*"))
                    continue; // anonymous classes
                String key = simple.replace("$", "");
                String pkg = name.substring(name.lastIndexOf('/', slash - 1) + 1, slash);
                map.computeIfAbsent(key, k -> new ArrayList<>()).add(name);
                map.computeIfAbsent(Character.toUpperCase(pkg.charAt(0)) + pkg.substring(1) + key, k -> new ArrayList<>()).add(name);
            }
        }
        return map;
    }
}
