package org.robolectric;

/**
 * The one method of Robolectric's RuntimeEnvironment that its native runtime
 * (robolectric-nativeruntime.dll, AOSP graphics and SQLite natives built for the
 * JVM) calls back: the API level of the framework it runs with, which selects the
 * JNI signatures it registers. On the UnityRecomp host that is the API level of
 * the android-all jar on the class path (android.os.Build, from its build.prop).
 */
public final class RuntimeEnvironment {
    private RuntimeEnvironment() {}

    public static int getApiLevel() {
        return android.os.Build.VERSION.SDK_INT;
    }
}
