"""Compares a game's libunity.so with the official Android player of the same Unity
version (dur.bat parcial, stage "engine"). Passive: reads both ELF files, runs
nothing and changes nothing.

  python -I engine_diff.py GAME_libunity.so OFFICIAL_ANDROIDPLAYER_DIR out.json

Measured: version and changeset strings, sections, exported symbols, function
count (FDE), and the strings only one side has, with the engine's type names
(classes the serializer knows) compared apart.
"""
import collections
import json
import os
import re
import sys

from elftools.elf.elffile import ELFFile

TYPE_HINT = re.compile(rb"^[A-Z][A-Za-z0-9]{3,40}$")


def find_official(d):
    """Release IL2CPP arm64 libunity.so of the official player."""
    cands = []
    for root, _, files in os.walk(d):
        if "libunity.so" in files and "arm64" in root.lower():
            p = os.path.join(root, "libunity.so")
            score = ("il2cpp" in root.lower()) * 4 + ("release" in root.lower()) * 2 + ("development" not in root.lower())
            cands.append((score, p))
    return sorted(cands)[-1][1] if cands else None


def info(path):
    with open(path, "rb") as f:
        data = f.read()
    with open(path, "rb") as f:
        e = ELFFile(f)
        secs = {s.name: s["sh_size"] for s in e.iter_sections() if s.name}
        dyn = e.get_section_by_name(".dynsym")
        exports = {s.name for s in dyn.iter_symbols() if s["st_shndx"] != "SHN_UNDEF" and s["st_value"]} if dyn else set()
        imports = {s.name for s in dyn.iter_symbols() if s["st_shndx"] == "SHN_UNDEF" and s.name} if dyn else set()
        ro = e.get_section_by_name(".rodata")
        rodata = ro.data() if ro else b""
        eh = e.get_section_by_name(".eh_frame")
        # FDE count: entries with a non-zero CIE pointer
        fde = 0
        if eh:
            b, i = eh.data(), 0
            while i + 8 <= len(b):
                ln = int.from_bytes(b[i:i + 4], "little")
                if ln == 0:
                    break
                if int.from_bytes(b[i + 4:i + 8], "little"):
                    fde += 1
                i += 4 + ln
    strings = set(re.findall(rb"[\x20-\x7e]{6,120}", rodata))
    versions = sorted({m.decode() for m in re.findall(rb"20\d\d\.\d+\.\d+[abfp]\d+", data)})
    changesets = sorted({m.decode() for m in re.findall(rb"\(([0-9a-f]{12}|0)\)", data)})[:10]
    return {"size": len(data), "sections": secs, "exports": exports, "imports": imports, "strings": strings,
            "versions": versions, "changesets": changesets, "fde": fde}


def main():
    game_so, official_dir, out = sys.argv[1:4]
    off_so = find_official(official_dir) if os.path.isdir(official_dir) else official_dir
    if not off_so:
        raise SystemExit("libunity.so arm64 oficial não encontrada em %s" % official_dir)
    a, b = info(game_so), info(off_so)
    only_game = sorted(s.decode("ascii", "replace") for s in a["strings"] - b["strings"])
    only_off = sorted(s.decode("ascii", "replace") for s in b["strings"] - a["strings"])
    types_a = {s for s in a["strings"] if TYPE_HINT.match(s)}
    types_b = {s for s in b["strings"] if TYPE_HINT.match(s)}
    sec_diff = {k: [a["sections"].get(k), b["sections"].get(k)] for k in sorted(set(a["sections"]) | set(b["sections"]))
                if a["sections"].get(k) != b["sections"].get(k)}
    interesting = [s for s in only_game if re.search(r"(?i)garena|\bff|freefire|dts|custom|encrypt|decrypt|crypt|xor|"
                                                         r"denseclip|16bit|serializ|bundle|astc|etc2", s)]
    res = {
        "libunity_jogo": game_so, "libunity_oficial": off_so,
        "tamanho": [a["size"], b["size"]],
        "fde": [a["fde"], b["fde"]],
        "versoes": [a["versions"], b["versions"]],
        "changesets": [a["changesets"], b["changesets"]],
        "secoes_diferentes": sec_diff,
        "exportacoes": {"jogo": len(a["exports"]), "oficial": len(b["exports"]),
                        "so_no_jogo": sorted(a["exports"] - b["exports"])[:200],
                        "so_no_oficial": sorted(b["exports"] - a["exports"])[:200]},
        "importacoes_so_no_jogo": sorted(a["imports"] - b["imports"])[:200],
        "strings": {"jogo": len(a["strings"]), "oficial": len(b["strings"]), "so_no_jogo": len(only_game),
                    "so_no_oficial": len(only_off), "so_no_jogo_relevantes": interesting[:300]},
        "nomes_de_tipo": {"so_no_jogo": sorted(t.decode() for t in types_a - types_b)[:300],
                          "so_no_oficial": sorted(t.decode() for t in types_b - types_a)[:300]},
    }
    res["resumo"] = [
        "jogo %.1f MB x oficial %.1f MB; funções (FDE) %d x %d" % (a["size"] / 1e6, b["size"] / 1e6, a["fde"], b["fde"]),
        "versões gravadas: %s x %s; changeset: %s x %s" % (a["versions"][:3], b["versions"][:3], a["changesets"][:3], b["changesets"][:3]),
        "exportações: %d x %d (%d só no jogo, %d só no oficial); importações só no jogo: %d"
        % (len(a["exports"]), len(b["exports"]), len(a["exports"] - b["exports"]), len(b["exports"] - a["exports"]),
           len(a["imports"] - b["imports"])),
        "strings de .rodata: %d só no jogo, %d só no oficial; nomes de tipo só no jogo: %d, só no oficial: %d"
        % (len(only_game), len(only_off), len(types_a - types_b), len(types_b - types_a)),
        "seções com tamanho diferente: %s" % ", ".join("%s %s->%s" % (k, v[1], v[0]) for k, v in list(sec_diff.items())[:8]),
    ]
    json.dump(res, open(out, "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    print("\n".join(res["resumo"]))


if __name__ == "__main__":
    main()
