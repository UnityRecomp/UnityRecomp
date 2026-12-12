# UnityRecomp

[Português (Brasil)](README.pt-BR.md)

UnityRecomp recompiles supported Android ARM64 Unity IL2CPP builds for Windows x64. It lifts native game code to C++, compiles a Windows `GameAssembly.dll` and uses the official Windows player for the exact Unity version. Each build needs authorized local inputs.

## v0.3.0

This update adds regression tools for the ARM64 translator and the hybrid native-library runtime, expands Android/JNI and Windows host compatibility, and adds diagnostics for serialized assets, engine layouts and graphics. See the [changelog](CHANGELOG.md) and the [Unity version and compatibility matrix](COMPATIBILITY.md).

## Build and run

Install Python, Visual Studio C++ Build Tools, MSYS2 UCRT64, the Android NDK and the matching Unity components. Follow the [Windows setup guide](docs/SETUP.md), then run these commands in Command Prompt from the checkout.

~~~bat
setup.bat
dur.bat tudo MyGame "C:\path\MyGame.xapk"
run\MyGame\MyGame.exe
~~~

The pipeline accepts APK, XAPK and APKS. The stages are `novo`, `unity`, `localizar`, `all`, `build` and `dados`. Keep the input and generated output local. See the [third-party notices](THIRD_PARTY_NOTICES.md) for SDK requirements.

Run `dur.bat test-tradutor` for the game-independent translator regression. `dur.bat test-hibrido` also requires Unicorn. This is an experimental source release. Encrypted metadata, unsupported relocations or imports, platform-specific shaders, proprietary plugins and online services can block compatibility.
