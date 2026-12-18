# Windows setup

Use Windows x64 and a current, supported Python 3.12 installation. Run the examples in Command Prompt. Use a short checkout path to reduce friction with the legacy build scripts.

| Requirement | How the source uses it |
|---|---|
| Python 3.12 | Orchestrates extraction, analysis and builds. The Python packages are listed in [requirements.txt](../requirements.txt). UnityPy, Pillow and texture2ddecoder are used by the standalone asset helper. |
| Visual Studio 2022 or Build Tools | Install Desktop development with C++, the x64 MSVC tools, MASM and a Windows 10/11 SDK with C++/WinRT headers. The scripts discover Visual Studio via vswhere and call vcvars64. The Windows link uses link.exe. LLD is unnecessary for the shipped entry points. [Visual Studio Build Tools](https://visualstudio.microsoft.com/downloads/) |
| MSYS2 UCRT64 | Install `mingw-w64-ucrt-x86_64-clang` and `mingw-w64-ucrt-x86_64-binutils` in MSYS2 UCRT64. The translator's compilation uses clang-cl. The ARM64 reference build uses clang/clang++, name matching uses c++filt, and the native plugin tooling uses objdump. [MSYS2 environments](https://www.msys2.org/docs/environments/) |
| Android NDK | Use the official Windows NDK, historically r27c. Its sysroot is used for local Android ARM64 reference compilation. Set `ANDROID_NDK_HOME` to the extracted NDK directory. [NDK downloads](https://developer.android.com/ndk/downloads) |
| OpenJDK 21 x64 | JNI headers, javac, jar and jlink are used by the build and Java stages. If you install it manually, prefer `DUR_JDK` pointing at the JDK root. `JAVA_HOME` is also recognized. [Microsoft Build of OpenJDK](https://learn.microsoft.com/java/openjdk/download) |
| Git and CMake | `dur.bat deps` fetches the public MMKV and xLua sources with Git, and CMake builds xLua. Only games that ship those libraries need them. The CMake included with Visual Studio works. |
| Unity | Supply the exact editor sources and Windows x64 IL2CPP player module for the APK. See below. |
| Wwise/Firebase and other plugins | The app determines which SDKs are required. Use authorized Windows builds with matching exports and ABI. [Third-party notices](../THIRD_PARTY_NOTICES.md) lists the external providers and gaps. |

~~~bat
set "UNITYRECOMP_MSYS2_BIN=D:\msys64\ucrt64\bin"
set "ANDROID_NDK_HOME=D:\Android\ndk\27.2.12479018"
setup.bat
~~~

`setup.bat` creates `.venv`, installs the Python packages, finds a JDK or retrieves the Microsoft JDK 21 ZIP into `downloads/` and `ext/`, and obtains the Java support JARs below and Microsoft's WebView2 SDK package (checked by SHA-256). One environment serves every game. Install MSVC, MSYS2, the NDK and Unity separately. The core Unity bundle handling implements LZ4 block decoding in Python.

`UNITYRECOMP_MSYS2_BIN` is optional when MSYS2 is in `C:\msys64` or the binaries already resolve on `PATH`. To select tools individually, use `UNITYRECOMP_CLANG` as the path to clang without `.exe` and use `UNITYRECOMP_CLANG_CL`, `UNITYRECOMP_CXXFILT` and `UNITYRECOMP_OBJDUMP` as executable names or full paths. `ANDROID_NDK_ROOT` is a fallback for `ANDROID_NDK_HOME`. The reference builder accepts `--ndk` and `--clang` on direct invocation. It tries the Windows sysroot first and accepts a locally supplied Linux NDK sysroot for the same reference build.

## Java dependencies

| Local file or artifact | Acquisition |
|---|---|
| `resources-4.18.1.jar`, `utils-4.18.1.jar`, `pluginapi-4.18.1.jar` | Maven Central, `org.robolectric`, version `4.18.1`. Setup places them in the selected root's `downloads/` directory. |
| `guava-33.7.2-jre.jar`, `asm-9.11.1.jar` | Maven Central, `com.google.guava:guava:33.7.2-jre` and `org.ow2.asm:asm:9.11.1`. Setup places them in `downloads/`. |
| `android-all-14-robolectric-10818077.jar` | `dur.bat jvm` downloads `org.robolectric:android-all:14-robolectric-10818077` as needed. |
| dex-tools v2.4 | `jvm` downloads and expands the official dex2jar release for APK bytecode conversion. [dex2jar v2.4](https://github.com/pxb1988/dex2jar/releases/tag/v2.4) |
| `nativeruntime-dist-compat-1.0.17.jar` | The `jvm` stage obtains this Robolectric artifact and extracts its Windows x64 native runtime, Android system files and ICU data. |

You can put the original artifacts at these paths in advance for a local cache. Keep their upstream license and notice files with any separately distributed dependencies.

## Unity components

Run `dur.bat novo GAME INPUT` to populate `jogos/GAME/verificacao.json`. This records the Unity version and changeset if the Android ELF exposes them. `dur.bat unity GAME` fetches the editor and Windows IL2CPP support installer from Unity's official CDN and extracts the necessary files. It can reuse the directories below. If version detection or installer extraction fails, obtain the exact editor and Windows Build Support (IL2CPP) modules from [Unity's official download archive](https://unity.com/releases/editor/archive) and lay out the components locally under the selected root.

| Destination | Copy or extract from the matching installation |
|---|---|
| `unity/<version>/editor_data/il2cpp/libil2cpp/` | `Editor/Data/il2cpp/libil2cpp/`, including source, headers and `libil2cpp.icalls`. |
| `unity/<version>/editor_data/il2cpp/external/` | `Editor/Data/il2cpp/external/`, including the corresponding GC, xxHash, zlib, Mono/Google headers and baselib headers when present. |
| `unity/<version>/windowsstandalonesupport/Variations/` | The x64 non-development IL2CPP variation from the Windows support module, usually under `Editor/Data/PlaybackEngines/WindowsStandaloneSupport/Variations/`. Preserve the variation's relative layout, including `WindowsPlayer.exe`, `UnityPlayer.dll`, `Data/`, baselib and the baselib import library if supplied. |

In the original workspace, 2019.4.9f1 and 2019.4.30f1 had IL2CPP sources and `win64_nondevelopment_il2cpp`. For 2021.3.56f2, 2022.3.62f2, 2022.3.62f3 and 2022.3.68f1, the local sources were paired with `win64_player_nondevelopment_il2cpp`. The local 2022.3.76f1 folder held the Windows player module only. Local module presence does not establish compatibility. Each application requires its own exact Unity version.

## Game dependencies

`dur.bat deps GAME` reads the game's package and provides the Windows side of the libraries it finds. `tudo` runs it automatically. Detection uses the ARM64 libraries, the P/Invoke names in `libil2cpp.so` and the DEX files, never the game's name.

| Found in the package | Windows side |
|---|---|
| `libmmkv.so` | Tencent MMKV of the same version, built from the public sources with [the Windows JNI patch](../patches/mmkv-v1.3.14-windows-jni.patch). Version 1.3.14 is supported. |
| `libxlua.so` on LuaJIT 2.1.0-beta3 | Tencent xLua built for x64. Entry points that only the game's library has are translated from the local file. |
| `libtrace-anr-canary.so` | A counterpart built from `recomp/android_libs`. |
| `libFirebaseCppApp-*.so` | Google's Windows build of the same version, installed by `dados`. |
| Wwise (`libAk*SoundEngine.so`) | An authorized offline Audiokinetic integration already on the computer. |
| `android.webkit.WebView` | WebView2. The computer needs the Edge WebView2 Runtime, which Windows 11 includes. |

Everything else is listed as having no Windows side. Protection libraries are reported and left alone. The result is written to `jogos/GAME/dependencias.json`. To skip an item, add `"deps_ignorar": ["mmkv"]` to the game's `pipeline.json`.

## Independent regressions

Run `dur.bat test-tradutor` with MSVC, clang-cl, the Python packages and the Android NDK. Run `dur.bat test-hibrido` after the translator regression. Obtain the Windows x64 Unicorn 2.1.4 DLL from its upstream distribution and place it at `recomp/thirdparty/unicorn/lib/unicorn.dll`. The same DLL is required by `test-hibrido-android`, whose documented loader limitation is in the compatibility matrix. [Unicorn 2.1.4](https://github.com/unicorn-engine/unicorn/releases/tag/2.1.4)

`dur.bat test-jni` uses the JDK and the Android framework test JAR from the Java dependency section. `python tools/sf_convert.py --selftest` runs the standalone SerializedFile check.
