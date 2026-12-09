# Changelog

## v0.1.0 — Experimental Release

- First public source snapshot of UnityRecomp for Android ARM64 to Windows x64.
- Includes ELF and IL2CPP analysis, ARM64-to-C++ translation, native x64 build tools, runtime and ABI bridges, Android/JNI compatibility, and standalone asset and plugin helpers.
- Includes the original UNO variant's native plugin pipeline and Windows/JNI integration for MMKV, plus a Temple Run desktop configuration profile.
- Public packaging uses configurable dependency paths and keeps local inputs and generated files outside the Git index.
- This snapshot underwent static inspection. Compatibility entries are historical and the public pipeline awaits end-to-end validation.
