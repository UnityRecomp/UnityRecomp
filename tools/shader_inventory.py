"""Inventory of the Shader objects of a converted game's data (any Unity version UnityPy knows).

    python tools/shader_inventory.py GAME_DATA_DIR OUT.json [--files LIST.json]

Reads every Shader (class 48) with UnityPy's type templates, decompresses the per-platform
program blobs (LZ4) and classifies each program by its actual bytes (GLSL text and its
#version, SPIR-V, SMOL-V, DXBC, Metal); nothing is assumed from the platform id alone.
Runs without -I (UnityPy lives in the user site), like texture_compat.py.
"""
import argparse
import collections
import hashlib
import json
import os
import re
import struct
import sys

import UnityPy
from UnityPy.helpers import CompressionHelper

# ShaderCompilerPlatform (serialized `platforms`)
PLATFORMS = {0: "OpenGL(legacy)", 1: "D3D9", 2: "Xbox360", 3: "PS3", 4: "D3D11", 5: "GLES20", 6: "NaCl",
             7: "Flash", 8: "D3D11_9x", 9: "GLES3Plus", 10: "PSP2", 11: "PS4", 12: "XboxOne", 13: "PSM",
             14: "Metal", 15: "OpenGLCore", 16: "N3DS", 17: "WiiU", 18: "Vulkan", 19: "Switch",
             20: "XboxOneD3D12"}
# ShaderGpuProgramType (2018)
PROGRAM_TYPES = {0: "Unknown", 1: "GLLegacy", 2: "GLES31AEP", 3: "GLES31", 4: "GLES3", 5: "GLES", 6: "GLCore32",
                 7: "GLCore41", 8: "GLCore43", 9: "DX9VertexSM20", 10: "DX9VertexSM30", 11: "DX9PixelSM20",
                 12: "DX9PixelSM30", 13: "DX10Level9Vertex", 14: "DX10Level9Pixel", 15: "DX11VertexSM40",
                 16: "DX11VertexSM50", 17: "DX11PixelSM40", 18: "DX11PixelSM50", 19: "DX11GeometrySM40",
                 20: "DX11GeometrySM50", 21: "DX11HullSM50", 22: "DX11DomainSM50", 23: "MetalVS", 24: "MetalFS",
                 25: "SPIRV", 26: "ConsoleVS", 27: "ConsoleFS", 28: "ConsoleHS", 29: "ConsoleDS",
                 30: "ConsoleGS"}
DUMP = None  # --dump DIR: unique GLSL program texts, named by sha1 of the blob entry
STAGES = ("progVertex", "progFragment", "progGeometry", "progHull", "progDomain")


def blob_entries(blob):
    """(offset, length) table at the start of a decompressed platform blob."""
    n = struct.unpack_from("<I", blob, 0)[0]
    if not 0 < n < 1 << 20 or 4 + 8 * n > len(blob):
        raise ValueError("bad blob entry count %d" % n)
    out = []
    for i in range(n):
        off, ln = struct.unpack_from("<II", blob, 4 + 8 * i)
        if off + ln > len(blob):
            raise ValueError("blob entry %d out of range" % i)
        out.append(blob[off:off + ln])
    return out


def program_record(entry):
    """Unity 2018 program record: u32 version, u32 gpu program type, 4 x u32 statistics,
    u32 keyword count + padded strings, u32 code size + code. None if it does not fit."""
    try:
        version, ptype = struct.unpack_from("<II", entry, 0)
        p = 24
        n = struct.unpack_from("<I", entry, p)[0]
        p += 4
        if n > 512:
            return None
        keywords = []
        for _ in range(n):
            ln = struct.unpack_from("<I", entry, p)[0]
            keywords.append(entry[p + 4:p + 4 + ln].decode("ascii"))
            p += 4 + ((ln + 3) & ~3)
        size = struct.unpack_from("<I", entry, p)[0]
        if p + 4 + size > len(entry):
            return None
        return {"version": version, "type": ptype, "keywords": keywords, "code": entry[p + 4:p + 4 + size],
                "tail": entry[p + 4 + size:]}
    except (struct.error, UnicodeDecodeError):
        return None


def classify(entry):
    """What the program bytes actually are."""
    rec = program_record(entry)
    if rec is not None and not rec["code"]:
        return "empty (code size 0)", None
    if b"DXBC" in entry[:256]:
        return "DXBC", None
    if b"LOMS" in entry[:256]:
        return "SMOL-V", None
    if b"\x03\x02\x23\x07" in entry[:512]:
        return "SPIR-V", None
    m = re.search(rb"#version\s+(\d+)(\s+es)?", entry)
    if m:
        es = m.group(2) or m.group(1) == b"100"  # "#version 100" is GLSL ES 1.00 by definition
        return ("GLSL ES" if es else "GLSL"), int(m.group(1))
    if b"#ifdef VERTEX" in entry or b"gl_Position" in entry:
        return "GLSL ES", 100  # GLES2 text without #version is #version 100
    if b"metal_stdlib" in entry:
        return "Metal", None
    return "unknown", None


def classify_name(name):
    n = name.lower()
    for key, words in (("ui", ("ui", "gui", "font", "sprite", "text", "logo", "splash", "loading")),
                       ("particles", ("particle", "vfx", "fx/", "effect")),
                       ("characters", ("avatar", "character", "skin", "hair", "cloth", "body", "face")),
                       ("scenery", ("terrain", "scene", "env", "building", "water", "sky", "tree", "grass",
                                    "lightmap", "standard"))):
        if any(w in n for w in words):
            return key
    return "other"


def inventory(root, files):
    shaders, programs = [], {}
    for rel in files:
        path = os.path.join(root, rel)
        try:
            env = UnityPy.load(path)
        except Exception as e:  # noqa: BLE001 -- reported, not hidden
            shaders.append({"file": rel, "error": "load: %s" % e})
            continue
        for obj in env.objects:
            if obj.type.name != "Shader":
                continue
            rec = {"file": rel, "path_id": obj.path_id}
            try:
                t = obj.read_typetree()
            except Exception as e:  # noqa: BLE001
                rec["error"] = "typetree: %s" % e
                shaders.append(rec)
                continue
            pf = t["m_ParsedForm"]
            rec["name"] = pf["m_Name"]
            rec["category"] = classify_name(pf["m_Name"])
            rec["platforms"] = [PLATFORMS.get(p, str(p)) for p in t["platforms"]]
            passes = [p for s in pf["m_SubShaders"] for p in s["m_Passes"]]
            rec["subshaders"], rec["passes"] = len(pf["m_SubShaders"]), len(passes)
            variants = collections.Counter()
            for p in passes:
                for st in STAGES:
                    for sp in p[st]["m_SubPrograms"]:
                        variants[(st, PROGRAM_TYPES.get(sp["m_GpuProgramType"], str(sp["m_GpuProgramType"])))] += 1
            rec["subprograms"] = {"%s/%s" % k: v for k, v in sorted(variants.items())}
            blob = bytes(t["compressedBlob"])
            rec["formats"] = {}
            for i, plat in enumerate(t["platforms"]):
                pname = PLATFORMS.get(plat, str(plat))
                off, cl, dl = t["offsets"][i], t["compressedLengths"][i], t["decompressedLengths"][i]
                try:
                    raw = CompressionHelper.decompress_lz4(blob[off:off + cl], dl)
                    entries = blob_entries(raw)
                except Exception as e:  # noqa: BLE001
                    rec.setdefault("errors", []).append("%s blob: %s" % (pname, e))
                    continue
                fmt = collections.Counter()
                for e in entries:
                    kind, ver = classify(e)
                    label = kind + (" %d" % ver if ver else "")
                    fmt[label] += 1
                    h = hashlib.sha1(e).hexdigest()
                    if h not in programs:
                        programs[h] = {"platform": pname, "format": label, "size": len(e), "users": 0,
                                       "shader": pf["m_Name"], "category": rec["category"]}
                        if DUMP and kind.startswith("GLSL"):
                            r = program_record(e)
                            code = r["code"] if r else e
                            with open(os.path.join(DUMP, h + ".glsl"), "wb") as f:
                                f.write(code)
                            programs[h]["keywords"] = r["keywords"] if r else []
                    programs[h]["users"] += 1
                rec["formats"][pname] = {"entries": len(entries), "kinds": dict(fmt)}
            shaders.append(rec)
    return shaders, programs


def summary(shaders, programs):
    ok = [s for s in shaders if "name" in s]
    names = collections.Counter(s["name"] for s in ok)
    plat = collections.Counter(p for s in ok for p in s["platforms"])
    fmt = collections.Counter(p["format"] for p in programs.values())
    fmt_plat = collections.Counter("%s: %s" % (p["platform"], p["format"]) for p in programs.values())
    stages = collections.Counter()
    for s in ok:
        for k, v in s["subprograms"].items():
            stages[k] += v
    return {
        "shader_objects": len(ok), "unique_shader_names": len(names), "errors": len(shaders) - len(ok),
        "platforms_per_shader": dict(plat), "unique_programs": len(programs),
        "unique_programs_by_format": dict(fmt), "unique_programs_by_platform_format": dict(fmt_plat),
        "subprograms_by_stage_type": dict(stages),
        "by_category": dict(collections.Counter(s["category"] for s in ok)),
        "only_gles2": sorted({s["name"] for s in ok if s["platforms"] == ["GLES20"]}),
        "has_gles3": sorted({s["name"] for s in ok if "GLES3Plus" in s["platforms"]}),
        "has_desktop": sorted({s["name"] for s in ok if set(s["platforms"]) & {"OpenGLCore", "D3D11", "Vulkan"}}),
    }


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    ap = argparse.ArgumentParser()
    ap.add_argument("data")
    ap.add_argument("out")
    ap.add_argument("--dump", help="write unique GLSL programs here (+ programs.json)")
    ap.add_argument("--files", help="JSON list/dict of files (relative to data) that hold shaders")
    a = ap.parse_args()
    if a.files:
        files = list(json.load(open(a.files)))
    else:
        files = [os.path.relpath(os.path.join(d, f), a.data) for d, _, fs in os.walk(a.data) for f in fs]
    global DUMP
    if a.dump:
        os.makedirs(a.dump, exist_ok=True)
        DUMP = a.dump
    shaders, programs = inventory(a.data, files)
    if a.dump:
        json.dump(programs, open(os.path.join(a.dump, "programs.json"), "w", encoding="utf-8"), indent=1,
                  ensure_ascii=False)
    s = summary(shaders, programs)
    json.dump({"summary": s, "shaders": shaders}, open(a.out, "w", encoding="utf-8"), indent=1, ensure_ascii=False)
    for k, v in s.items():
        if isinstance(v, list):
            print("%s: %d" % (k, len(v)))
        else:
            print("%s: %s" % (k, v))


if __name__ == "__main__":
    main()
