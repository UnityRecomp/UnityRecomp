# Third-party notices

Third-party terms apply to the identified material. The project owner has yet to designate a license for the original UnityRecomp code. A license for a dependency covers the upstream material or the identified adaptation under its own terms.

## Material included in the source snapshot

| Component | Material and attribution | License |
|---|---|---|
| GoSRecomp | The UnityRecomp translator, ABI/runtime and exception handling adapt the work of the GoSRecomp authors. The original MIT copyright and permission notice are preserved. [Upstream](https://github.com/BLSNCVS/Castlevania-Grimoire-of-Souls-Recomp) | [MIT](licenses/GoSRecomp-MIT.txt) |
| Robolectric | The Android resource classes ApkAssetsNatives, AssetManagerNatives, StringBlockNatives and XmlBlockNatives are modified ports of Robolectric shadow implementations. Copyright (C) The Robolectric Authors. Their notices remain in each source file. [Upstream](https://github.com/robolectric/robolectric) | [Apache 2.0](licenses/Apache-2.0.txt) |
| MMKV | `patches/mmkv-v1.3.14-windows-jni.patch` modifies Tencent's native bridge and Core files from v1.3.14 for Windows JNI and storage handling. Copyright (C) 2018 THL A29 Limited, a Tencent company. [Upstream](https://github.com/Tencent/MMKV/tree/v1.3.14) | [MMKV BSD 3-Clause and third-party terms](licenses/MMKV-LICENSE.txt) |
| xLua | `dur.bat deps` fetches Tencent xLua, which includes LuaJIT, and builds it locally. The sources are not in this repository. The upstream notice is provided for reference. [Upstream](https://github.com/Tencent/xLua) | [xLua MIT and third-party terms](licenses/xLua-LICENSE.txt) |

## External dependencies

| Component | Role and terms |
|---|---|
| Capstone | Disassembly, BSD 3-Clause and upstream notices. [Upstream](https://github.com/capstone-engine/capstone) |
| PyELFTools | ELF/DWARF parsing, public-domain dedication where applicable, with upstream terms and notices. [Upstream](https://github.com/eliben/pyelftools) |
| UnityPy, Pillow and texture2ddecoder | Asset helper libraries under MIT, HPND and MIT respectively, with upstream third-party terms where applicable. [UnityPy](https://github.com/K0lb3/UnityPy) · [Pillow](https://github.com/python-pillow/Pillow) · [texture2ddecoder](https://github.com/K0lb3/texture2ddecoder) |
| Android Open Source Project and Robolectric | `android-all` carries AOSP framework material. The optional native runtime bundle supplies native Android components, fonts and ICU. The terms and notices distributed with each artifact govern its contents. [AOSP licensing](https://source.android.com/docs/setup/contribute/licenses) · [Robolectric](https://github.com/robolectric/robolectric) |
| dex2jar, Guava and ASM | DEX conversion and host Java dependencies. Dex2jar and Guava use Apache 2.0. ASM has its own BSD-style terms. [dex2jar](https://github.com/pxb1988/dex2jar) · [Guava](https://github.com/google/guava) · [ASM](https://asm.ow2.io/license.html) |
| Python, OpenJDK, LLVM/Clang and binutils | Build and host tools distributed under their upstream licenses. OpenJDK uses GPLv2 with the Classpath Exception, LLVM uses Apache 2.0 with LLVM exceptions, and GNU binutils uses GNU GPL terms for its executables. [Python](https://docs.python.org/3/license.html) · [OpenJDK](https://openjdk.org/legal/gplv2+ce.html) · [LLVM](https://llvm.org/LICENSE.txt) · [GNU binutils](https://www.gnu.org/software/binutils/) |
| Microsoft build and browser tools | Visual Studio, Windows SDK and WebView2 components are obtained separately under Microsoft's applicable terms. [WebView2 SDK](https://www.nuget.org/packages/Microsoft.Web.WebView2/1.0.3856.49) |
| Unity development files, player and runtime | The IL2CPP sources and binaries and matching Windows player come from an authorized Unity installation or Unity download. Unity's terms and bundled notices apply. [Unity download archive](https://unity.com/releases/editor/archive) |
| Wwise and Firebase | The Wwise generator uses an authorized offline integration from Audiokinetic. The data stage can obtain compatible Firebase Windows SDK files as identified in the APK. Use each SDK under its applicable terms. [Audiokinetic](https://www.audiokinetic.com/) · [Firebase for Unity](https://firebase.google.com/docs/unity/setup) |

Game binaries, extracted data, translated game code and generated bridge outputs are excluded because distribution rights for those files were not established. The historical use of proprietary Pitaya, GME, Vuplex, Wwise, Agora, CoreLib and game-specific SDK files does not establish redistribution rights. Obtain suitable components through their rights holders and verify license terms and ABI for local use. Without compatible copies, functionality such as native audio, startup, networking, login or in-app browser integration can be unavailable. Game and SDK names identify the inputs and integrations discussed in the documentation.

## Hybrid runtime dependency

The public tree contains the Unicorn 2.1.4 API headers. The optional hybrid runtime uses the Windows x64 Unicorn DLL obtained separately. [Upstream](https://github.com/unicorn-engine/unicorn/tree/2.1.4) · [GPL v2 text](licenses/Unicorn-GPL-2.0.txt).
