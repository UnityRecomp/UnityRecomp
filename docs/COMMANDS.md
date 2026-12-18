# Command reference

Run from the checkout. `GAME` is a locally chosen folder name. The scripts create working directories under the selected root. Prefer simple game folder names and supply an absolute, quoted path to the input package.

| Command | Behavior |
|---|---|
| `dur.bat novo GAME INPUT` | Extracts ARM64 libraries, manifest and assets from APK/XAPK/APKS and runs verification. The principal pipeline also accepts an already extracted directory for native analysis. Keep the original archive available to Java stages that read DEX and splits. |
| `dur.bat verificar GAME` | Rechecks IL2CPP section, Unity version and metadata and writes `verificacao.json`. |
| `dur.bat unity GAME` | Obtains the matching Unity sources and x64 Windows IL2CPP player components. |
| `dur.bat localizar GAME` | Locates functions, exception data and registration structures and writes `pipeline.json` and `game_config.cpp`. |
| `dur.bat analyze GAME` | Generates ELF and IL2CPP analysis, names, reference objects and the runtime frontier. |
| `dur.bat translate GAME` | Generates translated C++ and a list of runtime import targets. |
| `dur.bat glue GAME` | Generates bridges and native runtime bindings. |
| `dur.bat all GAME` | Runs `analyze`, `translate` and `glue`. |
| `dur.bat build GAME` | Builds `build/GAME/GameAssembly.dll`, including typed P/Invoke bridges and any configured supplemental translation. |
| `dur.bat dados GAME` | Stages the Windows player, local game data, plugins and launcher scripts under `run/GAME/`. |
| `dur.bat deps GAME [--listar]` | Detects the native libraries and Android services the game uses, builds or installs the Windows side of the supported ones (MMKV, xLua, WebView2, Firebase, Wwise) and writes `jogos/GAME/dependencias.json`. `--listar` only detects. See [Game dependencies](SETUP.md#game-dependencies). |
| `dur.bat tudo GAME INPUT` | Runs `novo`, `unity`, `localizar`, `all`, `build`, `dados` and `deps`, then `jvm` when a detected dependency needs Java. |
| `dur.bat java GAME` | Reports Java calls and whether their classes are in the Android framework, the original APK or absent. Run after analysis. |
| `dur.bat jvm GAME [--no-framework] [--no-apk]` | Prepares an in-process Java runtime and writes `run/GAME/unityrecomp_java.cfg`. The switches omit the Android framework or APK DEX processing respectively. Run after `dados`. |
| `dur.bat test-jni` | Runs the JNI, internal-call coverage and Android host tests. |
| `build.bat GAME [EXTRA_ARGS]` | Low-level GameAssembly builder. Available extra flags include `--recomp DIR`, `--extra FILE`, `--jobs N`, `--recomp-jobs N`, `--extra-function-table` and `--clang-cl PATH`. Use `dur.bat build` to supply the generated translation and glue automatically. |
| `dur.bat native GAME LIB [--install DIR] [--jobs N]` | Builds a compatible Windows x64 DLL from a local ARM64 plugin using `jogos/GAME/native/<lib>/native.json`. `deps` calls it for xLua. |

## Manual work and known failure modes

- Read `jogos/GAME/verificacao.json` after extraction. If the Unity release couldn't be inferred, determine the exact version and changeset from authorized materials before using `unity`, and supply the matching components and local version configuration.
- If the registration heuristic fails, determine the code and metadata registration addresses, codegen options and exception type information for that particular ELF. Use the schema in `tools/dur_setup.py` to prepare `pipeline.json` and `game_config.cpp`. Generate other analysis inputs from the version of the game you are processing.
- For unresolved calls, `python -I tools\who.py jogos\GAME ADDRESS [LR]` helps trace a local address. Compare the call and ABI against the matching Unity IL2CPP sources. Existing analysis reads `manual_names.json` when present and can share symbol matches across locally analyzed games in the same family. `imports_excluded.txt` controls bindings that should be translated, and `supplemental_functions.json` can feed additional functions to the build. These files are specific to the local inputs. Re-run analysis through build after any frontier change.
- Read the Java report and `dependencias.json` independently. `dados` tries compatible Windows Firebase binaries where applicable. For Wwise, use `python tools\wwise_plugin.py GAME` with authorized offline packages. Other native plugins may need a compatible Windows equivalent or an app-specific bridge.
- Regenerate local configuration after moving a prepared checkout. The repository is portable, and generated `origem.txt` and `pipeline.json` record paths to local inputs. The batch and SDK tools also have their own Windows path constraints.
- For local debugging, `iterate.ps1 -Game GAME` regenerates bindings, compiles, stages and briefly launches the application. It stops only the copy of the game in the selected run folder. `tools/play_test.ps1`, `tools/run_test.py` and the source under `tests/` are preserved development tools. Runtime log names are `unityrecomp.log` and `unityrecomp_stderr.log`.

See the [compatibility notes](../COMPATIBILITY.md) for game-specific steps and limitations.
