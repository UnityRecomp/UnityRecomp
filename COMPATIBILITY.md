# Compatibility

UnityRecomp targets Android ARM64 Unity IL2CPP builds and Windows x64. An engine profile, an official Unity module download, a metadata parser check and an interactive game test each provide different evidence.

| Unity version | Evidence | Scope |
| --- | --- | --- |
| 2018.4.11f1 | The local Barbosa build loaded the OBB and reached the start screen. The SDK delivered a login callback and the UI reported a network error. | Boot and UI only. Lobby and matches remain unverified. |
| 2018.4.12f1 | Local profile, source and layout checks, with a blocked item. | Component validation. |
| 2019.4.9f1 | Historical Among Us test reached menus and The Skeld Freeplay with movement. | Local build and input. |
| 2019.4.30f1 | Metadata v24 layout derived from the editor sources. The manual fallback differed. | Component validation. |
| 2021.3.56f2 | Historical Suspects test reached the menu and entered public and private rooms. | Local build, with proprietary SDK dependencies. |
| 2022.3.11f1 | Local component and metadata checks. | Component validation. |
| 2022.3.62f2 / 2022.3.62f3 | Historical tests reached a Temple Run run, the UNO privacy dialog, and early Heart Potion gameplay. | Local tests with app-specific input and plugin requirements. |
| 2022.3.68f1 / 2022.3.76f1 | Local component checks, with build/runtime checks pending. | Component validation. |
| 2020.3, 2023.1/2023.2, Unity 6000.0 through 6000.4 | These families have profiles and selected version catalog checks. | Additional source, module and runtime verification depends on the exact patch. |
| 6000.5.11f1 / 6000.6.4f1 | Local editor and Windows player module integrity and source layout checks. Metadata v107/v108 was inspected against the corresponding sources. | Metadata and component validation. Android-to-Windows game execution remains unverified. |

Older Unity releases have separate compatibility profiles. Mono uses a separate player path. Unity 3.x, 4.x, 5.x and 2017 entries describe analysis and catalog coverage. Verify the exact Unity patch, changeset, backend and architecture with `dur.bat unity detect`.

## UNO

| Version | Evidence | Scope |
| --- | --- | --- |
| 1.18.8765 | Built with the v0.3.0 UNO variant plus local fixes that v0.3.1 includes. It reached the main menu, played a tutorial match, downloaded content and completed a Mattel login. | Local test of the variant, not of v0.3.1. Full online matches, audio and controls remain unverified. Google login does not work. |
| 1.18.8765 with v0.3.1 | Analysis, translation (217,045 functions) and runtime bindings completed without any file written for the game. `deps` detected MMKV, xLua, WebView and the ANR canary library. | The compilation was stopped before it finished. Building, running and the plugin builds are untested. |
| 1.18.7042 | Historical test of the variant reached the privacy dialog. | Not retested with v0.3.1. |

## Regression evidence

- v0.3.1 passed the translator regression (35 cases, 14,595 executions), 96 JNI checks with 193/193 internal-call coverage, the Android host tests, the hybrid runtime in its four functional modes and the SerializedFile self-test.
- The runtime function signatures added in v0.3.1 identified the same five functions in UNO 1.18.8765 and Racing Fever (2022.3.11f1). Racing Fever was not built with this version.

- The public source candidate's independent ARM64 translator passed 35 cases and 14,595 executions against native Windows results. The SerializedFile 22 → 17 round-trip self-test passed. The hybrid runtime passed 35 cases and 16 benchmark outputs in each of the four functional modes. The control with dynamic fallback disabled failed as expected.
- The candidate passed 96 JNI checks, reported 193/193 internal-call coverage and passed the framework-host smoke test. Local WebView2 and socket loopback probes exercised certificate validation and preservation of HTTP 503. The historical results used the original local development workspace.
- The local Android hybrid regression built successfully and was then blocked in all 27 cases by the legacy loader's rejection of `R_AARCH64_TLSDESC`. A separate mapping probe accepted the relocation with a validated plan and did not execute the ARM64 code.
- The standalone Play Games on PC probe reached `GooglePlayInitialize` and received `kSdkRuntimeNotInstalled`. App and service integration require a separate authorized setup.

Compatibility depends on the input. Encrypted metadata and anti-tamper support are outside the full pipeline. Some shaders, binary Addressables catalogs, Android services and Windows-native plugin equivalents require app-specific work. See the [setup guide](docs/SETUP.md) and the [third-party notices](THIRD_PARTY_NOTICES.md).
