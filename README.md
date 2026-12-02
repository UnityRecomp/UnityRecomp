# UnityRecomp

Experimental static recompiler for Android ARM64 Unity IL2CPP games targeting Windows x64.

The project translates eligible game code into C++ and builds it against the matching native Unity IL2CPP runtime. It is not an Android emulator.

**Repository status:** initial documentation. The source tree still needs to be uploaded. Compatibility reports below refer to earlier local development tests, not a verified build of this repository.

## Compatibility

| Game | Local development status |
| --- | --- |
| Among Us (2020) | Menus and Freeplay gameplay tested |
| Heart Potion | Reported working in local tests |
| Temple Run 2 | Partial startup; not fully playable |
| Among Us (current) | Experimental build in progress |
| UNO | Experimental; not verified |
| Traffic Rider | Unsupported Unity/metadata layout in current pipeline |
| Free Fire | Unsupported metadata format |

## Intended build environment

- Windows x64
- Visual Studio 2022 Build Tools with C++ support
- MSYS2 and Clang
- Android NDK
- Python 3 with `capstone` and `pyelftools`
- Matching Unity runtime and tooling, obtained separately
- JDK 21 for the experimental Java compatibility layer

Once the source tree and necessary dependencies are available, the intended entry point is `dur.bat tudo GAME PATH_TO_APK_OR_XAPK`.

## Scope and attribution

This repository is intended to contain recompilation tooling, not game APKs, proprietary Unity binaries, or redistributed game assets. Use only software and assets you are authorized to use. Protected or unsupported metadata formats are not supported.

The project builds on techniques and code from GoSRecomp and uses components derived from Robolectric. Preserve upstream copyright notices and applicable license terms. Dependency and licensing review is pending before the full source release.

UnityRecomp is an independent experimental project and is not affiliated with Unity or the game developers.
