# Changelog

## v0.3.0

- Added standalone translator, hybrid native runtime, JNI and diagnostics regressions. The hybrid runtime can use Unicorn for functions outside static coverage, with checks for the module layout and relocations.
- Improved ARM64 instruction and SIMD handling, IL2CPP registration and build glue, and Windows x64 internal-call ABI forwarding.
- Expanded native Android API forwarding and libc compatibility, including EGL/GLES, input, file and socket handling. Added local Parcel, Android activity and display probes, WebView2 lifecycle improvements and HTTP/route diagnostics.
- Updated the GLES shader probe with additional draw and readback handling and revised ETC/EAC decode paths. Added tooling to compare SerializedFile layouts and an experimental 22-to-17 conversion path with a round-trip self-test.
- Added metadata-independent diagnostics for inputs outside the normal IL2CPP path. Added a separate Google Play Games on PC initialization probe for use with the official SDK.
- See [Compatibility](COMPATIBILITY.md) for the version evidence and scope of the test results.

## v0.2.0

First published tag and repository snapshot. The changelog inside that tag used the earlier heading v0.1.0. The snapshot provided ELF and IL2CPP analysis, static ARM64 lifting, Windows build and JNI bridges, the UNO variant and a Temple Run configuration profile. [Original release](https://github.com/UnityRecomp/UnityRecomp/releases/tag/v0.2.0)
