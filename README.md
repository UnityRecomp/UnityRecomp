# UnityRecomp

**v0.1.0 · Experimental Release**

A static recompilation toolkit for Unity IL2CPP Android applications targeting native Windows x64 execution without an Android emulator.

UnityRecomp reads the ARM64 ELF and IL2CPP metadata, finds managed methods and runtime boundaries, then emits C++ for the guest code. MSVC and Clang compile the native runtime, translated code and ABI bridges into a Windows x64 GameAssembly.dll. The matching official Windows Unity player loads that DLL and locally adapted player data. ELF relocations, TLS, exceptions and native calls are handled by compatibility code. Apps that call Java can use JNI and an in-process OpenJDK JVM with an Android framework compatibility layer.

Static recompilation translates the guest code before launch. The resulting application runs x64 machine code directly, with shims for behavior the translated code expects from Android.

    APK / XAPK
        ↓
    Extraction
        ↓
    ELF and IL2CPP Analysis
        ↓
    ARM64 to C++ Translation
        ↓
    Native Windows x64 Compilation
        ↓
    Unity Windows Runtime + Compatibility Layer
        ↓
    Windows Application

## Requirements and installation

Use Windows x64, Python 3.12, Visual Studio 2022 or Build Tools with the x64 C++ workload and Windows SDK, MSYS2 UCRT64 with Clang and binutils, the Android NDK sysroot, OpenJDK 21, and components from the exact Unity release used by the input. Python packages are listed in [requirements.txt](requirements.txt). See [Setup](docs/SETUP.md) for paths, Java dependencies and Unity acquisition. Use an APK, XAPK or APKS you obtained lawfully and are authorized to use.

Run these commands from the checkout in Command Prompt after configuring the native toolchain:

~~~bat
setup.bat
dur.bat novo MyGame "D:\inputs\my-game.xapk"
dur.bat unity MyGame
dur.bat localizar MyGame
dur.bat all MyGame
dur.bat build MyGame
dur.bat dados MyGame
~~~

For an app that needs Android Java, run `dur.bat java MyGame` to survey dependencies and `dur.bat jvm MyGame` after `dados` to prepare Java. The staged executable is `run\MyGame\MyGame.exe`. `dur.bat tudo MyGame INPUT` sequences extraction through data staging. The [command reference](docs/COMMANDS.md) covers the individual stages, local overrides and follow-up work when automatic analysis is incomplete.

## Compatibility

The code carries adaptations used with Among Us (2020), Heart Potion, Temple Run, UNO and Suspects: Mystery Mansion. UNO uses the independent [UNO variant](variants/uno/README.md). See [Compatibility](COMPATIBILITY.md) for historical results and known issues. This public snapshot has had static review only and awaits end-to-end validation. Support is limited to known Unity/metadata layouts, translated instructions and the Android APIs and plugin ABIs implemented by the host. Encrypted metadata and applications requiring anti-tamper support are outside the supported pipeline.

## Credits and licensing

The translation and runtime approach builds on GoSRecomp. The Android resource bridge includes Robolectric ports. See [Third-party notices](THIRD_PARTY_NOTICES.md) for attribution and applicable licenses. The project owner has yet to designate an overall license for original UnityRecomp code. Bring your own authorized game and Unity inputs. See [release notes](CHANGELOG.md) and [security reporting](SECURITY.md).

[Leia em português](README.pt-BR.md)
