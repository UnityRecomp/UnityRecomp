# Compatibility

This matrix summarizes the original development reports. Historical results refer to local inputs and builds from that environment. The public v0.1.0 snapshot received static review only and awaits end-to-end validation for all five applications.

| Application | Unity | Historical result | Adaptations present in this release and outstanding inputs |
|---|---|---|---|
| Among Us (2020) | 2019.4.9f1 | Menus, mouse-as-touch, language selection and movement in The Skeld Freeplay were reported. | Unity 2019 metadata v24 and registration layout, touch and player data handling, older Unity player selection and generated bridges. The original address and symbol maps must be regenerated locally. |
| Heart Potion (Heart Potion Sort) | 2022.3.62f3 | The opening and two successful bottle pours in level 1 were reported. | ARM64 SIMD and math coverage, incremental GC configuration and same-family symbol matching with Temple Run. Uses the local game data and optional bindings from a matching, authorized input. |
| Temple Run | 2022.3.62f2 | The Android-based build reached the main menu and started a run. The historical PC launcher exposed keyboard, window and frame-rate settings. | Java/JNI resources, Android path and service compatibility, resolution and input hooks, launcher source and a reusable PCSettings profile. Firebase or other plugins depend on the package. A standalone PC directory must be assembled locally. |
| UNO | 2022.3.62f2 | The isolated build progressed from the splash screen to login and displayed the privacy dialog through the WebView2 host. Login and a full match remain unverified. | Independent variant with native plugin translation, Java split handling and asset delivery, storage, software dialogs, WebView2 and the MMKV patch. The official xLua build alone lacks proprietary extension and CoreLib exports. The variant needs separately obtained SDKs and locally regenerated plugin code. |
| Suspects: Mystery Mansion | 2021.3.56f2 | The original reports describe the menu and entry into public and private rooms. A complete match was unverified. | Windows keyboard handling, Unity 2021 registration and ABI treatment, Java/JNI services and Wwise adapter generation. The original runtime used separate compatible SDK binaries for audio and platform services. Pitaya, GME and Vuplex compatibility depends on locally available SDKs and matching exports. |

## Known limits

- IL2CPP metadata 24 and 31 have layouts in the source. Unity 2021.3.56f2 has special registration handling. Additional releases, unsupported instructions, unrecognized call boundaries and native ABI differences can stop translation or execution.
- The original game-specific addresses, manual names, LSDA outputs, function maps, glue and translated C++ are omitted. Their regeneration can require manual identification of registration, interop and SDK bindings. The original main game workspace was empty during preparation.
- The Java host implements a subset of Android. SDK features can fail because of missing JNI methods, services or platform code. The APK conversion path retains the original JVM switch that relaxes remote bytecode verification for dex2jar output.
- Asset conversion covers supported Unity data and bundle formats plus JSON Addressables catalogs. Binary Addressables catalogs, some shaders and platform-specific data may require work outside the supplied pipeline. Translated POSIX socket imports and native plugins have incomplete coverage.
- Encrypted metadata and applications requiring anti-tamper support are outside the supported pipeline.
- The UNO test dispatcher references a missing fixture directory in the existing variant. Its source and separate native probes are retained. No tests or benchmarks were run for this release.

See the [Temple Run profile](profiles/temple-run/README.md), [UNO variant](variants/uno/README.md) and [third-party notices](THIRD_PARTY_NOTICES.md) for setup dependencies.
