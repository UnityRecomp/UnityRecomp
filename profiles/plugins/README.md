# Plugin profiles

Templates used by `dur.bat deps` for native libraries that several games ship. A template describes the library, never a game: `GAME`-specific files stay in the local `jogos/GAME/` folder, and an existing `jogos/GAME/native/<lib>/native.json` always wins over the template.

| Template | Library | Windows side |
| --- | --- | --- |
| `libxlua/native.json` | xLua on LuaJIT 2.1.0-beta3 (GC64) | Tencent's xLua built for x64. The entry points that only the game's own `libxlua.so` has are translated from that local file. |

`tools/native_build.py` documents the fields.
