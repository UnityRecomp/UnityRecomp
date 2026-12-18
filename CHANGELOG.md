# Changelog

## v0.3.1

- Merged the UNO variant into the main tree. One checkout, one `dur.bat` and one version serve every game. `setup.bat uno` no longer exists; run `setup.bat`.
- Deprecated `variants/uno`. Nothing in the main tree uses it. It will be removed once a game built with the unified pipeline has been tested.
- Not tested yet: a complete build and run of any game with this version. See [Compatibility](COMPATIBILITY.md) for what was checked.
- Added `dur.bat deps`. It detects MMKV, xLua, WebView, Firebase, Wwise and the ANR canary library from the game's package and builds or installs their Windows side. Libraries without a Windows side are listed. `dur.bat tudo` runs it, and runs `jvm` when a detected dependency needs Java.
- MMKV 1.3.14 and xLua on LuaJIT 2.1.0-beta3 are built from public sources at fixed revisions. Entry points that only a game's own xLua has are translated from the local library.
- The analysis now names five runtime functions by their behavior and translates generated helpers that no table lists. Both previously needed hand-written files for each game.
- Extended the Android host: activity launch and results, intent filter matching, package queries, notifications, input and content services, software-drawn dialogs, and configuration contexts.
- `setup.bat` downloads the WebView2 SDK and checks its SHA-256. MSYS2, the NDK and the JDK are found through environment variables or their usual folders.
- Renamed the runtime log from `unityrecomp_recomp.log` to `unityrecomp.log`. `iterate.ps1` accepts a run folder, takes timed screenshots and stops only the game in that folder.

## v0.3.0

- Added standalone translator, hybrid native runtime, JNI and diagnostics regressions. The hybrid runtime can use Unicorn for functions outside static coverage, with checks for the module layout and relocations.
- Improved ARM64 instruction and SIMD handling, IL2CPP registration and build glue, and Windows x64 internal-call ABI forwarding.
- Expanded native Android API forwarding and libc compatibility, including EGL/GLES, input, file and socket handling. Added local Parcel, Android activity and display probes, WebView2 lifecycle improvements and HTTP/route diagnostics.
- Updated the GLES shader probe with additional draw and readback handling and revised ETC/EAC decode paths. Added tooling to compare SerializedFile layouts and an experimental 22-to-17 conversion path with a round-trip self-test.
- Added metadata-independent diagnostics for inputs outside the normal IL2CPP path. Added a separate Google Play Games on PC initialization probe for use with the official SDK.
- See [Compatibility](COMPATIBILITY.md) for the version evidence and scope of the test results.

## v0.2.0

First published tag and repository snapshot. The changelog inside that tag used the earlier heading v0.1.0. The snapshot provided ELF and IL2CPP analysis, static ARM64 lifting, Windows build and JNI bridges, the UNO variant and a Temple Run configuration profile. [Original release](https://github.com/UnityRecomp/UnityRecomp/releases/tag/v0.2.0)
