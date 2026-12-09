/*
 * Ported from Robolectric (https://github.com/robolectric/robolectric), ShadowArscApkAssets9.java,
 * Copyright (C) The Robolectric Authors, licensed under the Apache License 2.0.
 * UnityRecomp: the shadow's @Implementation methods become plain static
 * methods that the natives agent (dur.android.agent.NativesAgent) binds to the
 * framework class's native methods of the same name and descriptor.
 */
package dur.android.natives.android.content.res;

import static android.content.res.ApkAssets.PROPERTY_DYNAMIC;
import static android.content.res.ApkAssets.PROPERTY_SYSTEM;
import static android.os.Build.VERSION_CODES.P;
import static android.os.Build.VERSION_CODES.Q;
import static android.os.Build.VERSION_CODES.R;
import static org.robolectric.res.android.Errors.NO_ERROR;
import static org.robolectric.res.android.Util.ATRACE_NAME;

import android.content.res.ApkAssets;
import android.content.res.AssetManager;
import android.content.res.loader.AssetsProvider;
import java.io.FileDescriptor;
import java.io.FileNotFoundException;
import java.io.IOException;
import org.robolectric.res.android.Asset;
import org.robolectric.res.android.CppApkAssets;
import org.robolectric.res.android.Registries;
import org.robolectric.res.android.ResXMLTree;
import org.robolectric.util.PerfStatsCollector;

// transliterated from
// https://android.googlesource.com/platform/frameworks/base/+/android-9.0.0_r12/core/jni/android_content_res_ApkAssets.cpp

/** Shadow for {@link ApkAssets} for Android P+ */
public final class ApkAssetsNatives {
  // #define ATRACE_TAG ATRACE_TAG_RESOURCES
  //
  // #include "android-base/macros.h"
  // #include "android-base/stringprintf.h"
  // #include "android-base/unique_fd.h"
  // #include "androidfw/ApkAssets.h"
  // #include "utils/misc.h"
  // #include "utils/Trace.h"
  //
  // #include "core_jni_helpers.h"
  // #include "jni.h"
  // #include "nativehelper/ScopedUtfChars.h"
  //
  // using ::android::base::unique_fd;
  //
  // namespace android {

  // ApkAssets.PROPERTY_OVERLAY is private, so we redefine it here.
  private static final int PROPERTY_OVERLAY = 1 << 3;

  public static final String FRAMEWORK_APK_PATH =
      dur.android.natives.Addresses.staticString(AssetManager.class, "FRAMEWORK_APK_PATH");

  // static jlong NativeLoad(JNIEnv* env, jclass /*clazz*/, jstring java_path, jboolean system,
  //                         jboolean force_shared_lib, jboolean overlay) {

  public static long nativeLoad(
      String requestedPath, boolean system, boolean forceSharedLib, boolean overlay) throws IOException {
    if (requestedPath == null) {
      return 0;
    }
    // the framework's resources: framework-res.apk on a device, android-all on the host
    final String path = FRAMEWORK_APK_PATH.equals(requestedPath)
        ? dur.android.natives.Addresses.frameworkJar() : requestedPath;

    return PerfStatsCollector.getInstance()
        .measure(
            "load binary " + (system ? "framework" : "app") + " resources",
            () -> {
              ATRACE_NAME(String.format("LoadApkAssets(%s)", path));

              CppApkAssets apk_assets;
              try {
                if (overlay) {
                  apk_assets = CppApkAssets.LoadOverlay(path, system);
                } else if (forceSharedLib) {
                  apk_assets = CppApkAssets.LoadAsSharedLibrary(path, system);
                } else {
                  apk_assets = CppApkAssets.Load(path, system);
                }
              } catch (OutOfMemoryError e) {
                OutOfMemoryError outOfMemoryError = new OutOfMemoryError("Failed to load " + path);
                outOfMemoryError.initCause(e);
                throw outOfMemoryError;
              }

              if (apk_assets == null) {
                String error_msg = String.format("Failed to load asset path %s", path);
                throw new IOException(error_msg);
              }
              return Registries.NATIVE_APK_ASSETS_REGISTRY.register(apk_assets);
            });
  }

  public static long nativeLoad(
      int format,
      String javaPath,
      int flags,
      AssetsProvider assetsProvider)
      throws IOException {
    if (assetsProvider != null || (format != 0 && !(format == 1 && (flags & PROPERTY_OVERLAY) != 0))) {
      throw new IOException("Unsupported resource container format: " + format);
    }
    boolean system = (flags & PROPERTY_SYSTEM) == PROPERTY_SYSTEM;
    boolean overlay = (flags & PROPERTY_OVERLAY) == PROPERTY_OVERLAY;
    boolean forceSharedLib = (flags & PROPERTY_DYNAMIC) == PROPERTY_DYNAMIC;
    return nativeLoad(javaPath, system, forceSharedLib, overlay);
  }

  // static jlong NativeLoadFromFd(JNIEnv* env, jclass /*clazz*/, jobject file_descriptor,
  //                               jstring friendly_name, jboolean system, jboolean
  // force_shared_lib) {
  public static long nativeLoadFromFd(
      FileDescriptor file_descriptor,
      String friendly_name,
      boolean system,
      boolean force_shared_lib) {
    String friendly_name_utf8 = friendly_name;
    if (friendly_name_utf8 == null) {
      return 0;
    }

    throw new UnsupportedOperationException();
    // ATRACE_NAME(String.format("LoadApkAssetsFd(%s)", friendly_name_utf8));
    //
    // int fd = jniGetFDFromFileDescriptor(env, file_descriptor);
    // if (fd < 0) {
    //   throw new IllegalArgumentException("Bad FileDescriptor");
    // }
    //
    // unique_fd dup_fd(.dup(fd));
    // if (dup_fd < 0) {
    //   throw new IOException(errno);
    //   return 0;
    // }
    //
    // ApkAssets apk_assets = ApkAssets.LoadFromFd(std.move(dup_fd),
    //                                                                     friendly_name_utf8,
    //                                                                     system,
    // force_shared_lib);
    // if (apk_assets == null) {
    //   String error_msg = String.format("Failed to load asset path %s from fd %d",
    //                                              friendly_name_utf8, dup_fd.get());
    //   throw new IOException(error_msg);
    //   return 0;
    // }
    // return ShadowArscAssetManager9.NATIVE_APK_ASSETS_REGISTRY.getNativeObjectId(apk_assets);
  }

  // static jlong NativeLoadFromFd(JNIEnv* env, jclass /*clazz*/, const format_type_t format,
  //                             jobject file_descriptor, jstring friendly_name,
  //                             const jint property_flags, jobject assets_provider)
  public static long nativeLoadFd(
      int format,
      FileDescriptor fileDescriptor,
      String friendlyName,
      int propertyFlags,
      Object assetsProvider)
      throws IOException {
    CppApkAssets apkAssets = CppApkAssets.loadArscFromFd(fileDescriptor);
    if (apkAssets == null) {
      String errorMessage =
          String.format("Failed to load from the file descriptor %s", fileDescriptor);
      throw new IOException(errorMessage);
    }
    return Registries.NATIVE_APK_ASSETS_REGISTRY.register(apkAssets);
  }

  // static jstring NativeGetAssetPath(JNIEnv* env, jclass /*clazz*/, jlong ptr) {
  public static String nativeGetAssetPath(long ptr) {
    CppApkAssets apk_assets = Registries.NATIVE_APK_ASSETS_REGISTRY.getNativeObject(ptr);
    return apk_assets.GetPath();
  }

  public static String nativeGetDebugName(long ptr) {
    return nativeGetAssetPath(ptr);
  }

  public static void nativeDestroy(long ptr) {
    Registries.NATIVE_APK_ASSETS_REGISTRY.unregister(ptr);
  }

  // static jlong NativeGetStringBlock(JNIEnv* /*env*/, jclass /*clazz*/, jlong ptr) {
  public static long nativeGetStringBlock(long ptr) {
    CppApkAssets apk_assets = Registries.NATIVE_APK_ASSETS_REGISTRY.getNativeObject(ptr);
    return apk_assets.GetLoadedArsc().GetStringPool().getNativePtr();
  }

  protected boolean isUpToDate() {
    return true;
  }

  // static jlong NativeOpenXml(JNIEnv* env, jclass /*clazz*/, jlong ptr, jstring file_name) {
  public static long nativeOpenXml(long ptr, String file_name) throws FileNotFoundException {
    String path_utf8 = file_name;
    if (path_utf8 == null) {
      return 0;
    }

    CppApkAssets apk_assets = Registries.NATIVE_APK_ASSETS_REGISTRY.getNativeObject(ptr);
    Asset asset = apk_assets.Open(path_utf8, Asset.AccessMode.ACCESS_RANDOM);
    if (asset == null) {
      throw new FileNotFoundException(path_utf8);
    }

    // DynamicRefTable is only needed when looking up resource references. Opening an XML file
    // directly from an ApkAssets has no notion of proper resource references.
    ResXMLTree xml_tree =
        new ResXMLTree(null); // util.make_unique<ResXMLTree>(nullptr /*dynamicRefTable*/);
    int err = xml_tree.setTo(asset.getBuffer(true), (int) asset.getLength(), true);
    // asset.reset();

    if (err != NO_ERROR) {
      throw new FileNotFoundException("Corrupt XML binary file");
    }
    return Registries.NATIVE_RES_XML_TREES.register(
        xml_tree); // reinterpret_cast<jlong>(xml_tree.release());
  }

  // // JNI registration.
  // static const JNINativeMethod gApkAssetsMethods[] = {
  //     {"nativeLoad", "(Ljava/lang/String;ZZZ)J", (void*)NativeLoad},
  //     {"nativeLoadFromFd", "(Ljava/io/FileDescriptor;Ljava/lang/String;ZZ)J",
  //         (void*)NativeLoadFromFd},
  //     {"nativeDestroy", "(J)V", (void*)NativeDestroy},
  //     {"nativeGetAssetPath", "(J)Ljava/lang/String;", (void*)NativeGetAssetPath},
  //     {"nativeGetStringBlock", "(J)J", (void*)NativeGetStringBlock},
  //     {"nativeIsUpToDate", "(J)Z", (void*)NativeIsUpToDate},
  //     {"nativeOpenXml", "(JLjava/lang/String;)J", (void*)NativeOpenXml},
  // };
  //
  // int register_android_content_res_ApkAssets(JNIEnv* env) {
  //   return RegisterMethodsOrDie(env, "android/content/res/ApkAssets", gApkAssetsMethods,
  //                               arraysize(gApkAssetsMethods));
  // }
  //
  // }  // namespace android
}
