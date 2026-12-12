"""Full analysis of the serialized data of a Unity game (dur.bat experimental, priority 1/6).

    python tools/serialized_analyzer.py scan   DATA_DIR OUT.json
    python tools/serialized_analyzer.py layout DATA_DIR OUT.json [--per-class N] [--version 2018.4.12f1]
    python tools/serialized_analyzer.py compare OUT.json A.json B.json ...

scan    every file is identified by its bytes (SerializedFile with its real format, UnityFS,
        FSB5 audio bank, gzip, json, split parts...); serialized files are parsed completely
        with sf_format (types, type trees, objects, scripts, externals, ref types, type deps).
layout  object CONTENTS against the official class layouts of the given Unity version
        (UnityPy's type-tree database): each sampled object is walked with the official tree
        and classified as exact / short (bytes left over: the fork added data) / over (the
        tree reads past the object: the fork removed or shrank data). MonoBehaviour (114)
        needs the game's script layouts (from metadata) and is only counted.
compare formats and class usage of several scans side by side.
Runs without -I for `layout` (UnityPy lives in the user site).
"""
import collections
import json
import os
import random
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from sf_format import SFError, read_sf  # noqa: E402

CLASS_NAMES = {1: "GameObject", 4: "Transform", 21: "Material", 23: "MeshRenderer", 28: "Texture2D", 33: "MeshFilter",
               43: "Mesh", 48: "Shader", 49: "TextAsset", 74: "AnimationClip", 83: "AudioClip", 89: "Cubemap",
               90: "Avatar", 91: "AnimatorController", 95: "Animator", 108: "Light", 111: "Animation",
               114: "MonoBehaviour", 115: "MonoScript", 128: "Font", 137: "SkinnedMeshRenderer", 142: "AssetBundle",
               150: "PreloadData", 198: "ParticleSystem", 199: "ParticleSystemRenderer", 213: "Sprite",
               222: "CanvasRenderer", 223: "Canvas", 224: "RectTransform", 225: "CanvasGroup", 221: "AnimatorOverrideController",
               147: "ResourceManager", 141: "BuildSettings", 129: "PlayerSettings", 6: "GlobalGameManager?",
               20: "Camera", 25: "Renderer", 29: "OcclusionCullingSettings", 30: "GraphicsSettings", 104: "RenderSettings",
               157: "LightmapSettings", 196: "NavMeshSettings", 64: "MeshCollider", 65: "BoxCollider", 54: "Rigidbody",
               135: "SphereCollider", 136: "CapsuleCollider", 82: "AudioSource", 81: "AudioListener", 120: "LineRenderer",
               96: "TrailRenderer", 212: "SpriteRenderer", 117: "Texture3D", 187: "Texture2DArray", 184: "RenderTexture",
               156: "TerrainData", 218: "Terrain", 1953259897: "SpriteAtlas", 687078895: "SpriteAtlas"}


def cname(c):
    return CLASS_NAMES.get(c, "class%d" % c)


def kind_of(head, name):
    if head[:8] == b"UnityFS\0":
        return "UnityFS"
    if head[:4] == b"FSB5":
        return "FSB5 (FMOD audio bank)"
    if head[:2] == b"\x1f\x8b":
        return "gzip"
    if head[:4] == b"OggS":
        return "ogg"
    if head[:4] == b"\xaf\x1b\xb1\xfa":
        return "il2cpp metadata"
    s = head.lstrip()[:1]
    if s in (b"{", b"["):
        return "json"
    if all(32 <= c < 127 or c in (9, 10, 13) for c in head[:64]) and head:
        return "texto"
    return None


def read_meta(path):
    with open(path, "rb") as f:
        head = f.read(64)
        size = os.fstat(f.fileno()).st_size
        if len(head) < 20:
            return head, size, None, "curto"
        ver = struct.unpack_from(">I", head, 8)[0]
        if not 9 <= ver <= 30:
            return head, size, None, None
        ms = struct.unpack_from(">I", head, 20)[0] + 48 if ver >= 22 else struct.unpack_from(">I", head, 0)[0] + 20
        f.seek(0)
        d = f.read(min(size, ms + 16))
        try:
            return head, size, read_sf(d, size), None
        except SFError as e:
            return head, size, None, str(e)


def scan(data_dir):
    rep = {"dir": data_dir, "arquivos": 0, "bytes": 0, "tipos_de_arquivo": collections.Counter(),
           "formatos": collections.Counter(), "versoes_unity": collections.Counter(), "targets": collections.Counter(),
           "com_type_tree": 0, "ref_types": 0, "type_dependencies": 0, "nodes_com_ref_hash": 0,
           "objetos": 0, "classes": collections.Counter(), "bytes_por_classe": collections.Counter(),
           "externals": collections.Counter(), "scripts_refs": 0, "big_offsets": 0, "erros": [],
           "split_parts": 0}
    for root, _, files in os.walk(data_dir):
        for fn in files:
            p = os.path.join(root, fn)
            rel = os.path.relpath(p, data_dir)
            rep["arquivos"] += 1
            if ".split" in fn and fn.rsplit(".split", 1)[1].isdigit():
                rep["split_parts"] += 1
                if not fn.endswith(".split0"):
                    rep["tipos_de_arquivo"]["parte de split"] += 1
                    continue
            head, size, sf, err = read_meta(p)
            rep["bytes"] += size
            if sf is None:
                if fn.endswith(".split0") and err:
                    rep["tipos_de_arquivo"]["SerializedFile (split)"] += 1
                    ver = struct.unpack_from(">I", head, 8)[0]
                    rep["formatos"][str(ver)] += 1
                    continue
                k = kind_of(head, fn) or ("SerializedFile inválido" if err else "desconhecido")
                rep["tipos_de_arquivo"][k] += 1
                if err:
                    rep["erros"].append((rel, err))
                continue
            rep["tipos_de_arquivo"]["SerializedFile"] += 1
            rep["formatos"][str(sf.version)] += 1
            rep["versoes_unity"][sf.unity_version] += 1
            rep["targets"][str(sf.target)] += 1
            rep["com_type_tree"] += sf.type_tree
            rep["ref_types"] += len(sf.ref_types)
            rep["type_dependencies"] += sum(len(t.deps) for t in sf.types)
            rep["nodes_com_ref_hash"] += sum(1 for t in sf.types for n in t.nodes or [] if n.ref_hash)
            rep["objetos"] += len(sf.objects)
            rep["scripts_refs"] += len(sf.scripts)
            for o in sf.objects:
                rep["classes"][cname(o.class_id)] += 1
                rep["bytes_por_classe"][cname(o.class_id)] += o.size
                rep["big_offsets"] += o.start > 0xFFFFFFFF
            for e in sf.externals:
                rep["externals"]["hash (arquivo de dados)" if len(os.path.basename(e[3])) == 32 else e[3]] += 1
    rep["erros"] = rep["erros"][:200]
    for k in ("classes", "bytes_por_classe", "externals"):
        rep[k] = dict(rep[k].most_common(80))
    return rep


# ---- layout ---------------------------------------------------------------------------------

PRIM = {"SInt8": 1, "UInt8": 1, "char": 1, "bool": 1, "SInt16": 2, "UInt16": 2, "short": 2,
        "unsigned short": 2, "SInt32": 4, "UInt32": 4, "int": 4, "unsigned int": 4, "float": 4,
        "Type*": 4, "SInt64": 8, "UInt64": 8, "long long": 8, "unsigned long long": 8,
        "double": 8, "FileSize": 8}


def walk(n, p, d, end):
    """Position after node n read from d at p (little endian). Like animation_clip_compat.walk,
    plus TypelessData (int32 byte count + bytes), which Texture2D, Mesh, Sprite... use."""
    from animation_clip_compat import Out
    ch = n.m_Children or []
    if n.m_Type == "TypelessData":
        ln = struct.unpack_from("<i", d, p)[0]
        if ln < 0 or p + 4 + ln > end:
            raise Out()
        p += 4 + ln
    elif n.m_Type in PRIM and not ch:
        p += PRIM[n.m_Type]
    elif n.m_Type == "string":
        ln = struct.unpack_from("<i", d, p)[0]
        if ln < 0 or p + 4 + ln > end:
            raise Out()
        p = (p + 4 + ln + 3) & ~3
    elif ch and ch[0].m_Type == "Array":
        arr = ch[0]
        cnt = struct.unpack_from("<i", d, p)[0]
        p += 4
        if cnt < 0 or cnt > end:
            raise Out()
        el = arr.m_Children[1]
        if el.m_Type in PRIM and not el.m_Children:
            p += cnt * PRIM[el.m_Type]
        else:
            for _ in range(cnt):
                p = walk(el, p, d, end)
        if arr.m_MetaFlag & 0x4000:
            p = (p + 3) & ~3
    else:
        for c in ch:
            p = walk(c, p, d, end)
    if p > end:
        raise Out()
    if n.m_MetaFlag & 0x4000:
        p = (p + 3) & ~3
    return p

def layout(data_dir, version, per_class=400, seed=1):
    import UnityPy  # noqa: F401
    from UnityPy.helpers import Tpk
    from animation_clip_compat import Out
    try:
        from UnityPy.helpers.UnityVersion import UnityVersion
        uv = UnityVersion.from_str(version)
    except Exception:  # older UnityPy
        uv = tuple(int(x) for x in version.replace("f", ".").split(".")[:4])
    files = []
    for root, _, fs in os.walk(data_dir):
        files += [os.path.join(root, f) for f in fs]
    named = [f for f in files if len(os.path.basename(f)) != 32]
    hashed = [f for f in files if len(os.path.basename(f)) == 32]
    random.Random(seed).shuffle(hashed)
    nodes, res = {}, {}
    checked_files = 0
    for p in named + hashed:
        if all(v["amostras"] >= per_class for v in res.values()) and checked_files > len(named) + 3000:
            break
        try:
            d = open(p, "rb").read()
            sf = read_sf(d)
        except (SFError, OSError):
            continue
        if sf.little is False or sf.type_tree:
            continue
        checked_files += 1
        for o in sf.objects:
            c = o.class_id
            r = res.setdefault(c, {"classe": cname(c), "amostras": 0, "exato": 0, "sobra": 0, "excede": 0,
                                   "sem_layout": 0, "exemplos": []})
            if r["amostras"] >= per_class:
                continue
            r["amostras"] += 1
            if c == 114:
                r["sem_layout"] += 1
                continue
            if c not in nodes:
                try:
                    nodes[c] = Tpk.get_typetree_node(c, uv)
                except Exception:
                    nodes[c] = None
            n = nodes[c]
            if n is None:
                r["sem_layout"] += 1
                continue
            raw = d[sf.data_offset + o.start:sf.data_offset + o.start + o.size]
            try:
                end = walk(n, 0, raw, len(raw))
                if end == len(raw):
                    r["exato"] += 1
                    continue
                r["sobra"] += 1
                why = "sobram %d bytes" % (len(raw) - end)
            except (Out, struct.error):
                r["excede"] += 1
                why = "árvore oficial passa do fim"
            if len(r["exemplos"]) < 3:
                r["exemplos"].append({"arquivo": os.path.relpath(p, data_dir), "path_id": o.path_id,
                                      "tamanho": o.size, "motivo": why})
    out = sorted(res.values(), key=lambda v: -v["amostras"])
    return {"dir": data_dir, "versao_oficial": version, "arquivos_lidos": checked_files, "classes": out}


def compare(scans):
    keys = set()
    for s in scans:
        keys |= set(s["classes"])
    rows = []
    for k in sorted(keys, key=lambda k: -sum(s["classes"].get(k, 0) for s in scans)):
        rows.append([k] + [s["classes"].get(k, 0) for s in scans])
    return {"jogos": [s["dir"] for s in scans],
            "formatos": [s["formatos"] for s in scans], "versoes": [s["versoes_unity"] for s in scans],
            "objetos": [s["objetos"] for s in scans], "classes": rows[:60]}


def main():
    a = sys.argv[1:]
    if not a:
        print(__doc__)
        sys.exit(2)
    if a[0] == "scan":
        rep = scan(a[1])
    elif a[0] == "layout":
        per = int(a[a.index("--per-class") + 1]) if "--per-class" in a else 400
        ver = a[a.index("--version") + 1] if "--version" in a else "2018.4.12f1"
        rep = layout(a[1], ver, per)
    elif a[0] == "compare":
        rep = compare([json.load(open(x, encoding="utf-8")) for x in a[2:]])
    else:
        sys.exit("comando desconhecido")
    with open(a[2], "w", encoding="utf-8") as w:
        json.dump(rep, w, indent=1, ensure_ascii=False, default=dict)
    if a[0] == "layout":
        for r in rep["classes"][:40]:
            print("  %-26s amostras %5d  exato %5d  sobra %5d  excede %5d  sem_layout %5d" %
                  (r["classe"], r["amostras"], r["exato"], r["sobra"], r["excede"], r["sem_layout"]))
    elif a[0] == "scan":
        print(json.dumps({k: rep[k] for k in ("arquivos", "bytes", "tipos_de_arquivo", "formatos", "versoes_unity",
                                                 "targets", "com_type_tree", "ref_types", "type_dependencies",
                                                 "objetos")}, default=dict, ensure_ascii=False))


if __name__ == "__main__":
    main()
