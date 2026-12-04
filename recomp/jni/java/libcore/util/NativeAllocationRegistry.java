package libcore.util;

import dur.android.natives.Addresses;
import java.lang.ref.Cleaner;
import java.lang.ref.Reference;
import java.util.Objects;

/** Ties framework native allocations to their owners on a desktop JVM. */
public class NativeAllocationRegistry {
    private static final Cleaner CLEANER = Cleaner.create();
    private final ClassLoader classLoader;
    private final long freeFunction;

    public NativeAllocationRegistry(ClassLoader classLoader, long freeFunction, long size) {
        if (size < 0)
            throw new IllegalArgumentException("Negative allocation size");
        this.classLoader = classLoader;
        this.freeFunction = freeFunction;
    }

    public static NativeAllocationRegistry createNonmalloced(ClassLoader loader, long freeFunction, long size) {
        return new NativeAllocationRegistry(loader, freeFunction, size);
    }

    public static NativeAllocationRegistry createMalloced(ClassLoader loader, long freeFunction, long size) {
        return new NativeAllocationRegistry(loader, freeFunction, size);
    }

    public static NativeAllocationRegistry createMalloced(ClassLoader loader, long freeFunction) {
        return new NativeAllocationRegistry(loader, freeFunction, 0);
    }

    public Runnable registerNativeAllocation(Object referent, long nativePtr) {
        Objects.requireNonNull(referent, "referent");
        if (nativePtr == 0)
            throw new IllegalArgumentException("nativePtr is null");
        Cleaner.Cleanable allocation;
        try {
            allocation = CLEANER.register(referent, () -> {
                try {
                    applyFreeFunction(freeFunction, nativePtr);
                } finally {
                    Reference.reachabilityFence(classLoader);
                }
            });
        } catch (Error e) {
            applyFreeFunction(freeFunction, nativePtr);
            throw e;
        }
        return allocation::clean;
    }

    public static void applyFreeFunction(long freeFunction, long nativePtr) {
        if (!Addresses.applyJavaFree(freeFunction, nativePtr))
            applyNativeFreeFunction(freeFunction, nativePtr);
    }

    private static native void applyNativeFreeFunction(long freeFunction, long nativePtr);
}
