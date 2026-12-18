# UnityRecomp

[Português (Brasil)](README.pt-BR.md)

UnityRecomp recompiles supported Android ARM64 Unity IL2CPP builds for Windows x64. It lifts native game code to C++, compiles a Windows `GameAssembly.dll` and uses the official Windows player for the exact Unity version. Each build needs authorized local inputs.

## v0.3.1

UNO no longer needs a separate pipeline. The variant's MMKV, xLua, WebView2 and Android runtime work is now part of the one pipeline that builds every game, and the pipeline detects what each game needs from its package. No game has yet been built and run end to end with this version, so `variants/uno` stays in the tree for now as a deprecated reference. See the [changelog](CHANGELOG.md) and the [Unity version and compatibility matrix](COMPATIBILITY.md).

## Build and run

Install Python, Visual Studio C++ Build Tools, MSYS2 UCRT64, the Android NDK and the matching Unity components. Follow the [Windows setup guide](docs/SETUP.md), then run these commands in Command Prompt from the checkout.

~~~bat
setup.bat
dur.bat tudo MyGame "C:\path\MyGame.xapk"
run\MyGame\MyGame.exe
~~~

The pipeline accepts APK, XAPK and APKS. The stages are `novo`, `unity`, `localizar`, `all`, `build`, `dados` and `deps`, followed by `jvm` when a detected dependency needs Java. `deps` finds the native libraries the game ships and builds or installs the supported Windows counterparts. The [setup guide](docs/SETUP.md#game-dependencies) lists them. Keep the input and generated output local. See the [third-party notices](THIRD_PARTY_NOTICES.md) for SDK requirements.

Run `dur.bat test-tradutor` for the game-independent translator regression. `dur.bat test-hibrido` also requires Unicorn. This is an experimental source release. Encrypted metadata, unsupported relocations or imports, platform-specific shaders, proprietary plugins and online services can block compatibility.
