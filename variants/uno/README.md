# UNO variant (deprecated)

> The main pipeline covers everything in this directory since v0.3.1. Build UNO from the repository root like any other game: `setup.bat`, then `dur.bat tudo UNO "C:\path\UNO.xapk"`. This copy stays only until a game built with the unified pipeline has been tested. `setup.bat uno` was removed, so use the v0.3.0 release if you need to set up this variant.

This directory is the isolated UNO pipeline from the original development tree. It carries its own translator, runtime, JNI host, build scripts and native plugin pipeline. Paths in this guide are relative to `variants/uno` unless stated otherwise.

1. From the repository root run `setup.bat uno`, then `cd variants\uno` in the same Command Prompt. Configure MSVC, MSYS2 and the NDK as in the [setup guide](../../docs/SETUP.md).
2. Obtain the exact Unity 2022.3.62f2 IL2CPP components and your authorized UNO package. The historical input was UNO 1.18.7042. Keep its base APK, ARM64 and asset splits together when using that layout.
3. Obtain [WebView2 SDK 1.0.3856.49](https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.3856.49). Copy the package's `build/native/include/` to `downloads/webview2-1.0.3856.49/include/`. For the runtime use the x64 loader from that package beside `run/UNO/UNO.exe` and install [Microsoft Edge WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/).
4. Follow the stages in the [command reference](../../docs/COMMANDS.md), using `UNO` as the game folder if you follow the examples here. Run `dur.bat jvm UNO` after `dados` to prepare Java 21, converted DEX/JARs, Robolectric Android 14 and its native runtime. The variant also prepares split metadata and assets expected by the Android host.

## Native plugin and storage setup

**xLua and LuaJIT.** Install CMake with Visual Studio (or on PATH). Fetch the original [Tencent xLua sources](https://github.com/Tencent/xLua) into `ext/xlua-upstream`, then check out commit `59bf42685dbe36fe0e1678a6ba8597f859ef7ca3`. `build-xlua.cmd` builds LuaJIT 2.1.0-beta3 with GC64 and builds the x64 xLua DLL under `build/xlua-win64/Release/`.

To use the existing native bridge, copy [native.json](profiles/uno/native/libxlua/native.json) to `jogos/UNO/native/libxlua/native.json` after extraction. It uses the locally built xLua DLL and the APK's own `libxlua.so`. Generate the game's `methods.json` before using the `pinvoke` root discovery. The command assembles and stages the translated DLL, original ELF and host DLL locally:

~~~bat
dur.bat native UNO libxlua.so --install run\UNO
~~~

The official xLua library supplies standard Lua APIs. Proprietary CoreLib/file-pack functions and additional exports depend on the authorized Android library and compatible local bindings. Other plugins need their own `native.json`, or compatible Windows binaries where applicable. The original app's export tables, generated source and DLLs are excluded.

**MMKV.** Bring the [Tencent MMKV v1.3.14 source](https://github.com/Tencent/MMKV/tree/v1.3.14) into `ext/mmkv-upstream`. The included patch preserves the original Windows JNI changes in the bridge and MMKV core. Apply it to that checkout, then build it with the JDK root as the argument.

~~~bat
git -C ext\mmkv-upstream apply "..\..\patches\mmkv-v1.3.14-windows-jni.patch"
build-mmkv.cmd "%DUR_JDK%"
copy build\mmkv-win64\Release\mmkv.dll run\UNO\mmkv.dll
~~~

The surviving native test fixtures live under `tests/native/`. The inherited `test-jni` branch refers to a different fixture set, which is absent from the original UNO variant. See [Compatibility](../../COMPATIBILITY.md) for the historical result and outstanding limitations.
